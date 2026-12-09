// SPDX-License-Identifier: GPL-3.0-or-later
// settings.json and keybindings.json.
#include "commandregistry.h"
#include "keybindings.h"
#include "settings.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

using namespace Qt::StringLiterals;
using owl::app::CommandRegistry;
using owl::app::Keybindings;
using owl::app::Settings;

namespace {

void writeFile(const QString &path, const QByteArray &contents)
{
    QFile file(path);
    QVERIFY(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write(contents);
}

QJsonObject readJson(const QString &path)
{
    QFile file(path);
    return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).object()
                                          : QJsonObject();
}

} // namespace

class TestSettings : public QObject
{
    Q_OBJECT

    QTemporaryDir m_dir;
    QString settingsPath() const { return m_dir.filePath(u"settings.json"_s); }
    QString keysPath() const { return m_dir.filePath(u"keybindings.json"_s); }

private slots:
    void init()
    {
        QFile::remove(settingsPath());
        QFile::remove(keysPath());
    }

    void defaultsWithoutFile()
    {
        Settings settings(settingsPath(), nullptr);
        QCOMPARE(settings.value(u"theme.mode"_s).toString(), u"system"_s);
        QCOMPARE(settings.value(u"ui.reduceMotion"_s).toBool(), false);
        QVERIFY(settings.problems().isEmpty());
    }

    void writesOnlyNonDefaults()
    {
        Settings settings(settingsPath(), nullptr);
        QSignalSpy spy(&settings, &Settings::valueChanged);
        QVERIFY(settings.setValue(u"theme.mode"_s, u"dark"_s));
        QCOMPARE(spy.count(), 1);
        QCOMPARE(readJson(settingsPath()).value(u"theme.mode"_s).toString(), u"dark"_s);

        QVERIFY(settings.setValue(u"theme.mode"_s, u"system"_s)); // back to default
        QVERIFY(!readJson(settingsPath()).contains(u"theme.mode"_s));
    }

    void rejectsInvalidValuesAndUnknownKeys()
    {
        Settings settings(settingsPath(), nullptr);
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"Invalid value"_s));
        QVERIFY(!settings.setValue(u"theme.mode"_s, u"purple"_s));
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"Invalid value"_s));
        QVERIFY(!settings.setValue(u"ui.reduceMotion"_s, u"yes"_s));
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"Unknown setting"_s));
        QVERIFY(!settings.setValue(u"no.such.key"_s, 1));
        QCOMPARE(settings.value(u"theme.mode"_s).toString(), u"system"_s);
    }

    void gridColorMaps()
    {
        Settings settings(settingsPath(), nullptr);
        QCOMPARE(settings.value(u"grid.colors.dark"_s).toMap(), QVariantMap());
        const QVariantMap colors{{u"text"_s, u"#00ff00"_s}, {u"real"_s, u"navy"_s}};
        QVERIFY(settings.setValue(u"grid.colors.dark"_s, colors));
        QCOMPARE(settings.value(u"grid.colors.dark"_s).toMap(), colors);
        QCOMPARE(readJson(settingsPath()).value(u"grid.colors.dark"_s).toObject().value(u"text"_s),
                 u"#00ff00"_s);
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"Invalid value"_s));
        QVERIFY(
            !settings.setValue(u"grid.colors.light"_s, QVariantMap{{u"text"_s, u"not a color"_s}}));
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"Invalid value"_s));
        QVERIFY(!settings.setValue(u"grid.colors.light"_s, QVariantMap{{u"strings"_s, u"#000"_s}}));
        QVERIFY(settings.setValue(u"grid.colors.dark"_s, QVariantMap())); // back to default
        QVERIFY(!readJson(settingsPath()).contains(u"grid.colors.dark"_s));

        writeFile(settingsPath(), R"({ "grid.colors.light": { "binary": 5 } })");
        QTest::ignoreMessage(
            QtWarningMsg,
            QRegularExpression(u"grid.colors.light: invalid value.*default \\{\\}"_s));
        settings.reload();
        QCOMPARE(settings.value(u"grid.colors.light"_s).toMap(), QVariantMap());
    }

    void reportsProblemsAndKeepsUnknownKeys()
    {
        writeFile(settingsPath(), R"({ "theme.mode": "purple", "future.option": 3 })");
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"theme.mode: invalid value"_s));
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"future.option: unknown"_s));
        Settings settings(settingsPath(), nullptr);
        QCOMPARE(settings.value(u"theme.mode"_s).toString(), u"system"_s); // fell back
        QCOMPARE(settings.problems().size(), 2);

        QVERIFY(settings.setValue(u"ui.reduceMotion"_s, true));
        const QJsonObject saved = readJson(settingsPath());
        QCOMPARE(saved.value(u"future.option"_s).toInt(), 3); // unknown key preserved
        QVERIFY(saved.value(u"ui.reduceMotion"_s).toBool());
    }

    void malformedFileFallsBackToDefaults()
    {
        writeFile(settingsPath(), "{ not json");
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"not a valid JSON object"_s));
        Settings settings(settingsPath(), nullptr);
        QCOMPARE(settings.value(u"theme.mode"_s).toString(), u"system"_s);
        QCOMPARE(settings.problems().size(), 1);
    }

    void appliesOutsideEditsLive()
    {
        Settings settings(settingsPath(), nullptr);
        QVERIFY(settings.setValue(u"ui.reduceMotion"_s, true)); // creates the file
        QSignalSpy spy(&settings, &Settings::valueChanged);

        writeFile(settingsPath(), R"({ "theme.mode": "light" })");
        QTRY_COMPARE_WITH_TIMEOUT(settings.value(u"theme.mode"_s).toString(), u"light"_s, 5000);
        QCOMPARE(settings.value(u"ui.reduceMotion"_s).toBool(), false); // removed from file
        QVERIFY(spy.count() >= 2);
    }

    // Windows: another process holding settings.json open (antivirus, indexer...) makes the atomic
    // replace fail with "Access is denied" for a moment; saving must retry instead of losing the
    // value. Reproduced in CI as an intermittent failure of reportsProblemsAndKeepsUnknownKeys.
    void saveRetriesWhileFileIsLocked()
    {
#ifndef Q_OS_WIN
        QSKIP("Exclusive file locks that block replacing a file are Windows-specific");
#else
        writeFile(settingsPath(), "{}");
        Settings settings(settingsPath(), nullptr);

        // Hold the file open without any sharing, like a scanner would, then release it.
        const std::wstring path = settingsPath().toStdWString();
        HANDLE handle = CreateFileW(path.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
        QVERIFY(handle != INVALID_HANDLE_VALUE);
        QThread *releaser = QThread::create([handle] {
            QThread::msleep(150);
            CloseHandle(handle);
        });
        releaser->start();

        QVERIFY(settings.setValue(u"theme.mode"_s, u"dark"_s));
        releaser->wait();
        delete releaser;
        QCOMPARE(readJson(settingsPath()).value(u"theme.mode"_s).toString(), u"dark"_s);
#endif
    }

    void keybindingOverrides()
    {
        writeFile(keysPath(), R"([
            { "command": "view.toggleBottomPanel", "key": "Ctrl+Alt+J" },
            { "command": "view.toggleTheme", "key": "" },
            { "command": "no.such.command", "key": "Ctrl+1" },
            { "command": "view.toggleSidebar", "key": "NotAKey++" }
        ])");
        CommandRegistry registry(CommandRegistry::builtinCommands(), nullptr);
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"no.such.command: unknown"_s));
        QTest::ignoreMessage(QtWarningMsg,
                             QRegularExpression(u"view.toggleSidebar: invalid key"_s));
        Keybindings keybindings(keysPath(), &registry, nullptr);

        QCOMPARE(registry.shortcut(u"view.toggleBottomPanel"_s), u"Ctrl+Alt+J"_s);
        QVERIFY(registry.shortcut(u"view.toggleTheme"_s).isEmpty());
        QCOMPARE(registry.shortcut(u"view.toggleSidebar"_s), u"Ctrl+B"_s); // invalid -> default
        QCOMPARE(keybindings.problems().size(), 2);

        // Removing the file's entries restores defaults on reload.
        writeFile(keysPath(), "[]");
        QTRY_COMPARE_WITH_TIMEOUT(registry.shortcut(u"view.toggleBottomPanel"_s), u"Ctrl+J"_s,
                                  5000);
        QCOMPARE(registry.shortcut(u"view.toggleTheme"_s), u"Ctrl+Shift+T"_s);
    }

    // The Settings dialog's view of the schema (decision 223).
    void dialogSchema()
    {
        Settings settings(settingsPath(), nullptr);
        const QStringList sections{u"appearance"_s, u"editor"_s, u"grid"_s, u"history"_s};
        const QVariantList keys = settings.keys();
        QCOMPARE(keys.size(), Settings::schema().size());
        for (const QVariant &k : keys) {
            const QVariantMap key = k.toMap();
            const QString name = key.value(u"name"_s).toString();
            QVERIFY2(!key.value(u"label"_s).toString().isEmpty(), qPrintable(name));
            QVERIFY2(!key.value(u"description"_s).toString().isEmpty(), qPrintable(name));
            QVERIFY2(sections.contains(key.value(u"section"_s).toString()), qPrintable(name));
            QVERIFY2(!key.value(u"type"_s).toString().isEmpty(), qPrintable(name));
        }
        const auto find = [&](const QString &name) {
            for (const QVariant &k : keys) {
                if (k.toMap().value(u"name"_s).toString() == name)
                    return k.toMap();
            }
            return QVariantMap();
        };
        const QVariantMap theme = find(u"theme.mode"_s);
        QCOMPARE(theme.value(u"type"_s).toString(), u"choice"_s);
        const QVariantList choices = theme.value(u"choices"_s).toList();
        QCOMPARE(choices.size(), 3);
        QCOMPARE(choices.at(1).toMap().value(u"value"_s).toString(), u"light"_s);
        QCOMPARE(choices.at(1).toMap().value(u"label"_s).toString(), u"Light"_s);
        QCOMPARE(find(u"ui.zoom"_s).value(u"maximum"_s).toInt(), 200);
        QCOMPARE(find(u"grid.colors.dark"_s).value(u"type"_s).toString(), u"colors"_s);
        QCOMPARE(find(u"editor.stopOnError"_s).value(u"type"_s).toString(), u"bool"_s);
    }

    void numberRangesAndDefaults()
    {
        Settings settings(settingsPath(), nullptr);
        QVERIFY(settings.isDefault(u"ui.zoom"_s));
        QVERIFY(settings.setValue(u"ui.zoom"_s, 150));
        QVERIFY(!settings.isDefault(u"ui.zoom"_s));
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"Invalid value"_s));
        QVERIFY(!settings.setValue(u"ui.zoom"_s, 300));
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"Invalid value"_s));
        QVERIFY(!settings.setValue(u"grid.pageSize"_s, 0));
        QVERIFY(settings.setValue(u"history.retentionDays"_s, 0)); // 0 = forever
        QCOMPARE(settings.value(u"ui.zoom"_s).toInt(), 150);

        // Out of range in the file: the default, with a problem.
        writeFile(settingsPath(), R"({ "ui.zoom": 20 })");
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"ui.zoom: invalid value"_s));
        settings.reload();
        QCOMPARE(settings.value(u"ui.zoom"_s).toInt(), 100);
        QCOMPARE(settings.problems().size(), 1);
    }

    void fileUrlCreatesTheFile()
    {
        Settings settings(settingsPath(), nullptr);
        QVERIFY(!QFile::exists(settingsPath()));
        QCOMPARE(settings.fileUrl().toLocalFile(), settingsPath());
        QVERIFY(QFile::exists(settingsPath()));
        QVERIFY(settings.problems().isEmpty());
    }

    // The Settings dialog edits keybindings.json, keeping what else is there.
    void keybindingEdits()
    {
        writeFile(keysPath(), R"([
            { "command": "view.toggleTheme", "key": "" },
            { "command": "view.toggleSidebar", "key": "Ctrl+Alt+B" }
        ])");
        CommandRegistry registry(CommandRegistry::builtinCommands(), nullptr);
        Keybindings keybindings(keysPath(), &registry, nullptr);
        const auto entries = [&] {
            QFile file(keysPath());
            return file.open(QIODevice::ReadOnly) ? QJsonDocument::fromJson(file.readAll()).array()
                                                  : QJsonArray();
        };

        QVERIFY(keybindings.setShortcut(u"view.toggleBottomPanel"_s, u"Ctrl+Shift+J"_s));
        QCOMPARE(registry.shortcut(u"view.toggleBottomPanel"_s), u"Ctrl+Shift+J"_s);
        QCOMPARE(entries().size(), 3);
        QVERIFY(registry.shortcut(u"view.toggleTheme"_s).isEmpty()); // others kept

        // The default shortcut, or reset, removes the entry.
        QVERIFY(keybindings.setShortcut(u"view.toggleSidebar"_s, u"Ctrl+B"_s));
        QCOMPARE(entries().size(), 2);
        QVERIFY(keybindings.reset(u"view.toggleTheme"_s));
        QCOMPARE(registry.shortcut(u"view.toggleTheme"_s), u"Ctrl+Shift+T"_s);
        QCOMPARE(entries().size(), 1);

        // No shortcut at all.
        QVERIFY(keybindings.setShortcut(u"view.toggleSidebar"_s, QString()));
        QVERIFY(registry.shortcut(u"view.toggleSidebar"_s).isEmpty());

        QVERIFY(!keybindings.setShortcut(u"no.such.command"_s, u"Ctrl+1"_s));
        QVERIFY(!keybindings.setShortcut(u"view.toggleSidebar"_s, u"NotAKey++"_s));

        // Commands, clashes.
        QCOMPARE(keybindings.commandUsing(u"Ctrl+Shift+J"_s, QString()),
                 u"view.toggleBottomPanel"_s);
        QVERIFY(keybindings.commandUsing(u"Ctrl+Shift+J"_s, u"view.toggleBottomPanel"_s).isEmpty());
        bool found = false;
        for (const QVariant &c : keybindings.commands()) {
            const QVariantMap command = c.toMap();
            if (command.value(u"id"_s).toString() != u"view.toggleBottomPanel")
                continue;
            found = true;
            QVERIFY(command.value(u"custom"_s).toBool());
            QCOMPARE(command.value(u"shortcut"_s).toString(), u"Ctrl+Shift+J"_s);
        }
        QVERIFY(found);

        // A file that isn't a list is left alone.
        writeFile(keysPath(), "{ broken");
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"must be a JSON array"_s));
        keybindings.reload();
        QTest::ignoreMessage(QtWarningMsg, QRegularExpression(u"not a JSON array"_s));
        QVERIFY(!keybindings.setShortcut(u"view.toggleSidebar"_s, u"Ctrl+B"_s));
        QFile file(keysPath());
        QVERIFY(file.open(QIODevice::ReadOnly));
        QCOMPARE(file.readAll(), QByteArray("{ broken"));
    }

    void keyTexts()
    {
        QCOMPARE(Keybindings::keyText(Qt::Key_K, Qt::ControlModifier | Qt::ShiftModifier),
                 u"Ctrl+Shift+K"_s);
        QCOMPARE(Keybindings::keyText(Qt::Key_F5, Qt::NoModifier), u"F5"_s);
        QCOMPARE(Keybindings::keyText(Qt::Key_Backtab, Qt::ShiftModifier), u"Shift+Tab"_s);
        QVERIFY(Keybindings::keyText(Qt::Key_Control, Qt::ControlModifier).isEmpty());
        QVERIFY(Keybindings::keyText(Qt::Key_Shift, Qt::ShiftModifier).isEmpty());
    }
};

// GUI application: standard key sequences (CommandRegistry) come from the platform theme.
QTEST_MAIN(TestSettings)
#include "tst_settings.moc"
