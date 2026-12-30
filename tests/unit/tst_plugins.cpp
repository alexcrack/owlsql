// SPDX-License-Identifier: GPL-3.0-or-later
// Feature plugins (docs/specs/plugins.md): loading, the API check, commands and settings through
// the host, and the sample plugin.
#include "commandregistry.h"
#include "pluginmanager.h"
#include "settings.h"

#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

using namespace Qt::StringLiterals;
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

        qunsetenv("OWL_FAKE_FEATURE_SHUTDOWN");
        plugins.shutdown();
        QCOMPARE(qgetenv("OWL_FAKE_FEATURE_SHUTDOWN"), "1");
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
    }
};

QTEST_MAIN(TestPlugins)
#include "tst_plugins.moc"
