// SPDX-License-Identifier: GPL-3.0-or-later
// Feature plugins (docs/specs/plugins.md): loading, the API check, commands and settings through
// the host, and the sample plugin.
#include "commandregistry.h"
#include "pluginmanager.h"
#include "settings.h"

#include <QPointer>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

using namespace Qt::StringLiterals;
using owl::ObjectPath;
using owl::app::CommandRegistry;
using owl::app::PluginManager;
using owl::app::Settings;

class TestPlugins : public QObject
{
    Q_OBJECT

private slots:
    void loadsAndChecks()
    {
        QTemporaryDir dir;
        CommandRegistry registry(CommandRegistry::builtinCommands(), nullptr);
        Settings settings(dir.filePath(u"settings.json"_s), nullptr);
        PluginManager plugins(&registry, &settings, nullptr, nullptr, nullptr);
        plugins.load({QStringLiteral(OWL_TEST_PLUGIN_DIR)});

        // Only the good one loads; the other two are named in the problems.
        const QVariantList loaded = plugins.plugins();
        QCOMPARE(loaded.size(), 1);
        QCOMPARE(loaded.first().toMap().value(u"id"_s), u"fake"_s);
        QCOMPARE(loaded.first().toMap().value(u"version"_s), u"2.0"_s);
        const QString problems = plugins.problems().join(u'\n');
        QCOMPARE(plugins.problems().size(), 2);
        QVERIFY2(problems.contains(u"plugin API 999"_s), qPrintable(problems));
        QVERIFY2(problems.contains(u"no license"_s), qPrintable(problems));
        // Help → Plugins: every plugin found, with what its metadata says and why it didn't load.
        const QVariantList installed = plugins.installed();
        QCOMPARE(installed.size(), 3);
        QVariantMap good;
        QVariantMap old;
        for (const QVariant &entry : installed) {
            const QVariantMap map = entry.toMap();
            if (map.value(u"id"_s) == u"fake"_s)
                good = map;
            else if (map.value(u"id"_s) == u"fake-old"_s)
                old = map;
        }
        QVERIFY(good.value(u"loaded"_s).toBool());
        QCOMPARE(good.value(u"version"_s), u"2.0"_s);
        QVERIFY(good.value(u"description"_s).toString().startsWith(u"Commands, settings"_s));
        QVERIFY(good.value(u"problem"_s).toString().isEmpty());
        QVERIFY(!old.value(u"loaded"_s).toBool());
        QCOMPARE(old.value(u"name"_s), u"Fake (old API)"_s);
        QVERIFY(old.value(u"problem"_s).toString().contains(u"plugin API 999"_s));
        QCOMPARE(plugins.directories(), QStringList{QStringLiteral(OWL_TEST_PLUGIN_DIR)});
        // --list-plugins: the loaded ones, then the problems.
        const QStringList listing = plugins.listing();
        QCOMPARE(listing.size(), 3);
        QVERIFY2(listing.at(0).startsWith(u"Plugin: fake 2.0 (Fake feature) "_s),
                 qPrintable(listing.at(0)));
        QVERIFY(listing.at(1).startsWith(u"Problem: "_s));
        // A plugin that fails leaves no commands behind.
        QVERIFY(!registry.contains(u"fake-fail.never"_s));

        // Commands: in the registry with their shortcut, listed for the window, run on trigger.
        QCOMPARE(plugins.commands().mid(0, 3),
                 QStringList({u"fake.bump"_s, u"fake.say"_s, u"fake.run"_s}));
        QVERIFY(plugins.commands().contains(u"fake.open"_s));
        QCOMPARE(registry.title(u"fake.bump"_s), u"Fake: Bump"_s);
        QCOMPARE(registry.shortcut(u"fake.bump"_s), u"Ctrl+Alt+F"_s);
        QVERIFY(!registry.contains(u"other.cmd"_s));

        // Settings: under the plugin's prefix, on the Plugins page, saved like any other.
        QCOMPARE(settings.value(u"fake.count"_s), QVariant(0));
        registry.trigger(u"fake.bump"_s);
        registry.trigger(u"fake.bump"_s);
        QCOMPARE(settings.value(u"fake.count"_s), QVariant(2));
        const QVariantList keys = settings.keys();
        const auto key = std::ranges::find_if(
            keys, [](const QVariant &k) { return k.toMap().value(u"name"_s) == u"fake.count"_s; });
        QVERIFY(key != keys.end());
        QCOMPARE(key->toMap().value(u"section"_s), u"plugins"_s);
        QCOMPARE(key->toMap().value(u"label"_s), u"Count"_s);

        QSignalSpy messages(&plugins, &PluginManager::messageRequested);
        registry.trigger(u"fake.say"_s);
        QCOMPARE(messages.size(), 1);
        QCOMPARE(messages.first().at(0), u"Fake"_s);

        // A statement with no query tab to run on: the error comes from the event loop.
        QVERIFY(settings.setValue(u"fake.sql"_s, u"SELECT 1"_s));
        registry.trigger(u"fake.run"_s);
        QCOMPARE(settings.value(u"fake.outcome"_s), QVariant(QString()));
        QTRY_COMPARE(settings.value(u"fake.outcome"_s).toString(),
                     u"error:Error:No such query tab"_s);

        // Without sessions: none listed, none to connect to.
        registry.trigger(u"fake.sessions"_s);
        QCOMPARE(settings.value(u"fake.outcome"_s), QVariant(QString()));
        QVERIFY(settings.setValue(u"fake.session"_s, u"nowhere"_s));
        registry.trigger(u"fake.open"_s);
        QTRY_COMPARE(settings.value(u"fake.outcome"_s).toString(),
                     u"error:Error:No such session"_s);
        registry.trigger(u"fake.tables"_s);
        QTRY_COMPARE(settings.value(u"fake.outcome"_s).toString(),
                     u"error:Connection:No such connection"_s);

        // Workspace tabs: one the plugin opens, one made again from its saved state, one of a
        // kind no plugin has (a placeholder).
        QSignalSpy opened(&plugins, &PluginManager::workspaceTabOpened);
        QVERIFY(settings.setValue(u"fake.sql"_s, u"state-1"_s));
        registry.trigger(u"fake.openTab"_s);
        QCOMPARE(settings.value(u"fake.outcome"_s), QVariant(u"tab"_s));
        QCOMPARE(opened.size(), 1);
        const QString uid = opened.first().at(0).toString();
        QCOMPARE(opened.first().at(1), u"fake.tab"_s);
        QCOMPARE(opened.first().at(3), QString()); // no key
        QCOMPARE(opened.first().at(4), u"Fake tab"_s);
        const QVariantMap tab = plugins.workspaceTab(uid);
        QVERIFY(tab.value(u"ok"_s).toBool());
        QCOMPARE(tab.value(u"qml"_s).toUrl(), QUrl(u"qrc:/fake/Tab.qml"_s));
        QPointer<QObject> model = tab.value(u"model"_s).value<QObject *>();
        QVERIFY(model);
        QCOMPARE(plugins.workspaceTabState(uid), u"state-1"_s);
        model->setObjectName(u"state-2"_s);
        QCOMPARE(plugins.workspaceTabState(uid), u"state-2"_s);
        plugins.releaseWorkspaceTab(uid);
        QTRY_VERIFY(!model);
        QVERIFY(!plugins.workspaceTab(uid).value(u"ok"_s).toBool());
        const QVariantMap restored = plugins.createWorkspaceTab(u"fake.tab"_s, u"state-2"_s);
        QVERIFY(restored.value(u"ok"_s).toBool());
        QCOMPARE(plugins.workspaceTabState(restored.value(u"uid"_s).toString()), u"state-2"_s);
        const QVariantMap missing = plugins.createWorkspaceTab(u"gone.tab"_s, u"x"_s);
        QVERIFY(!missing.value(u"ok"_s).toBool());
        QCOMPARE(missing.value(u"plugin"_s), u"gone"_s);

        // A key: one tab per key. Asked again, the open tab is shown; its key holds after a
        // restart (a tab made again with it) and frees when it closes.
        QSignalSpy shown(&plugins, &PluginManager::workspaceTabShown);
        QVERIFY(settings.setValue(u"fake.key"_s, u"k1"_s));
        registry.trigger(u"fake.openTab"_s);
        QCOMPARE(opened.size(), 2);
        const QString keyed = opened.at(1).at(0).toString();
        QCOMPARE(opened.at(1).at(3), u"k1"_s);
        registry.trigger(u"fake.openTab"_s);
        QCOMPARE(settings.value(u"fake.outcome"_s), QVariant(u"tab"_s));
        QCOMPARE(opened.size(), 2);
        QCOMPARE(shown.size(), 1);
        QCOMPARE(shown.first().at(0).toString(), keyed);
        plugins.releaseWorkspaceTab(keyed);
        const QVariantMap again = plugins.createWorkspaceTab(u"fake.tab"_s, u"state-3"_s, u"k1"_s);
        registry.trigger(u"fake.openTab"_s);
        QCOMPARE(opened.size(), 2);
        QCOMPARE(shown.size(), 2);
        QCOMPARE(shown.at(1).at(0).toString(), again.value(u"uid"_s).toString());
        plugins.releaseWorkspaceTab(again.value(u"uid"_s).toString());
        registry.trigger(u"fake.openTab"_s);
        QCOMPARE(opened.size(), 3);

        // A query tab needs a session (none here).
        QSignalSpy queryTab(&plugins, &PluginManager::queryTabRequested);
        registry.trigger(u"fake.openQuery"_s);
        QCOMPARE(settings.value(u"fake.outcome"_s), QVariant(u"no query tab"_s));
        QCOMPARE(queryTab.size(), 0);

        // Sidebar entries.
        const QVariantList actions = plugins.objectActions();
        QCOMPARE(actions.size(), 2);
        QCOMPARE(actions.first().toMap().value(u"id"_s), u"fake.where"_s);
        QCOMPARE(actions.first().toMap().value(u"kinds"_s).toStringList(),
                 QStringList({u"session"_s, u"table"_s}));
        QVERIFY(actions.first().toMap().value(u"drivers"_s).toStringList().isEmpty());
        QCOMPARE(actions.at(1).toMap().value(u"drivers"_s).toStringList(),
                 QStringList{u"postgres"_s});
        plugins.runObjectAction(
            u"fake.where"_s, u"s1"_s,
            ObjectPath{{{.kind = u"table"_s, .name = u"t"_s, .oid = {}}}}.toVariant());
        QCOMPARE(settings.value(u"fake.outcome"_s).toString(), u"where:s1:table:t"_s);

        qunsetenv("OWL_FAKE_FEATURE_SHUTDOWN");
        plugins.shutdown();
        QCOMPARE(qgetenv("OWL_FAKE_FEATURE_SHUTDOWN"), "1");
        QVERIFY(!plugins.createWorkspaceTab(u"fake.tab"_s, {}).value(u"ok"_s).toBool());
        registry.trigger(u"fake.bump"_s); // after shutdown: nothing runs
        QCOMPARE(settings.value(u"fake.count"_s), QVariant(2));
    }

    // A value in settings.json for a plugin's key is read when the plugin adds it.
    void readsSavedSettings()
    {
        QTemporaryDir dir;
        QFile file(dir.filePath(u"settings.json"_s));
        QVERIFY(file.open(QIODevice::WriteOnly));
        file.write(R"({ "fake.count": 7 })");
        file.close();
        CommandRegistry registry(CommandRegistry::builtinCommands(), nullptr);
        Settings settings(file.fileName(), nullptr);
        QCOMPARE(settings.problems().size(), 1); // unknown until the plugin loads
        PluginManager plugins(&registry, &settings, nullptr, nullptr, nullptr);
        plugins.load({QStringLiteral(OWL_TEST_PLUGIN_DIR)});
        QCOMPARE(settings.value(u"fake.count"_s), QVariant(7));
        QVERIFY(settings.problems().isEmpty());
    }

    // The sample plugin builds against the Plugin Interface alone and works.
    void samplePlugin()
    {
        QTemporaryDir dir;
        CommandRegistry registry(CommandRegistry::builtinCommands(), nullptr);
        Settings settings(dir.filePath(u"settings.json"_s), nullptr);
        PluginManager plugins(&registry, &settings, nullptr, nullptr, nullptr);
        plugins.load({QStringLiteral(OWL_SAMPLE_PLUGIN_DIR)});
        QVERIFY2(plugins.problems().isEmpty(), qPrintable(plugins.problems().join(u'\n')));
        QCOMPARE(plugins.commands(), QStringList({u"sample.greet"_s, u"sample.describe"_s}));
        QVERIFY(settings.setValue(u"sample.greeting"_s, u"Hi"_s));
        QSignalSpy messages(&plugins, &PluginManager::messageRequested);
        registry.trigger(u"sample.greet"_s);
        QCOMPARE(messages.size(), 1);
        QVERIFY(messages.first().at(1).toString().startsWith(u"Hi (OwlSql "_s));
        // A saved List Tables tab comes back, and saves the same state.
        const QString state = uR"({"path":[{"kind":"database","name":"main"}],"sessionId":"s1"})"_s;
        const QVariantMap tab = plugins.createWorkspaceTab(u"sample.tables"_s, state);
        QVERIFY(tab.value(u"ok"_s).toBool());
        QCOMPARE(tab.value(u"title"_s), u"Tables: main"_s);
        QCOMPARE(plugins.workspaceTabState(tab.value(u"uid"_s).toString()), state);
    }
};

QTEST_MAIN(TestPlugins)
#include "tst_plugins.moc"
