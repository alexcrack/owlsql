// SPDX-License-Identifier: GPL-3.0-or-later
// Fake feature plugins for tst_plugins (docs/specs/plugins.md): one source, built three ways.
//   FAKE_FEATURE_FAIL: initialize() fails after adding a command (none must be left behind).
//   otherwise: a setting "fake.count", commands "fake.bump" (increments it) and "fake.say"
//   (shows a message); a command outside the prefix and a duplicate are refused. "fake.run"
//   runs the setting "fake.sql" on the current query tab (2 rows at most) and writes what came
//   of it to "fake.outcome": "rows:<n> truncated:<0|1> columns:<a,b>" or "error:<category>:<msg>".
//   Own connections: "fake.open" opens one on the session named in "fake.session" ("opened",
//   later "closed"), "fake.runOwn" runs "fake.sql" on it, "fake.tables" reads the tables of the
//   database named in "fake.container" ("tables:<a,b>"), "fake.close" closes it, and
//   "fake.sessions" lists the sessions ("<name>:<level>:<0|1 connected>;…").
//   Plugin API 5: with "fake.history" on, "fake.run" / "fake.runOwn" go to the query history;
//   "fake.openTab" opens its tab with "fake.key" as the key; "fake.openQuery" opens a query tab
//   on the session named in "fake.session" with "fake.sql" ("query tab" / "no query tab"); the
//   sidebar entry "fake.pg" is offered on PostgreSQL sessions only.

#include "owl/plugin/featureplugin.h"

#include <QObject>

using owl::plugin::IFeaturePlugin;
using owl::plugin::IPluginHost;

class FakeFeaturePlugin
    : public QObject
    , public IFeaturePlugin
{
    Q_OBJECT
#if defined(FAKE_FEATURE_FAIL)
    Q_PLUGIN_METADATA(IID OWL_FEATURE_PLUGIN_IID FILE "fakefeature_fail.json")
#elif defined(FAKE_FEATURE_BADAPI)
    Q_PLUGIN_METADATA(IID OWL_FEATURE_PLUGIN_IID FILE "fakefeature_badapi.json")
#else
    Q_PLUGIN_METADATA(IID OWL_FEATURE_PLUGIN_IID FILE "fakefeature.json")
#endif
    Q_INTERFACES(owl::plugin::IFeaturePlugin)

public:
    bool initialize(IPluginHost *host, QString *error) override
    {
        m_host = host;
#if defined(FAKE_FEATURE_FAIL)
        host->addCommand({.id = host->pluginId() + QStringLiteral(".never"),
                          .title = QStringLiteral("Never"),
                          .category = QStringLiteral("Fake"),
                          .defaultShortcut = {},
                          .run = [] { }});
        *error = QStringLiteral("no license");
        return false;
#else
        Q_UNUSED(error)
        const bool ok
            = host->addSetting({.key = QStringLiteral("count"),
                                .defaultValue = 0,
                                .label = QStringLiteral("Count"),
                                .description = {}})
            && host->addCommand({.id = QStringLiteral("fake.bump"),
                                 .title = QStringLiteral("Fake: Bump"),
                                 .category = QStringLiteral("Fake"),
                                 .defaultShortcut = QStringLiteral("Ctrl+Alt+F"),
                                 .run =
                                     [this] {
                                         const int count
                                             = m_host->setting(QStringLiteral("count")).toInt();
                                         m_host->setSetting(QStringLiteral("count"), count + 1);
                                     }})
            && host->addCommand(
                {.id = QStringLiteral("fake.say"),
                 .title = QStringLiteral("Fake: Say"),
                 .category = QStringLiteral("Fake"),
                 .defaultShortcut = {},
                 .run
                 = [this] { m_host->showMessage(QStringLiteral("Fake"), m_host->appVersion()); }})
            && host->addSetting({.key = QStringLiteral("sql"),
                                 .defaultValue = QString(),
                                 .label = QStringLiteral("SQL"),
                                 .description = {}})
            && host->addSetting({.key = QStringLiteral("outcome"),
                                 .defaultValue = QString(),
                                 .label = QStringLiteral("Outcome"),
                                 .description = {}})
            && host->addCommand({.id = QStringLiteral("fake.run"),
                                 .title = QStringLiteral("Fake: Run"),
                                 .category = QStringLiteral("Fake"),
                                 .defaultShortcut = {},
                                 .run = [this] { run(); }})
            && host->addSetting({.key = QStringLiteral("session"),
                                 .defaultValue = QString(),
                                 .label = QStringLiteral("Session"),
                                 .description = {}})
            && host->addSetting({.key = QStringLiteral("history"),
                                 .defaultValue = false,
                                 .label = QStringLiteral("History"),
                                 .description = {}})
            && host->addSetting({.key = QStringLiteral("key"),
                                 .defaultValue = QString(),
                                 .label = QStringLiteral("Key"),
                                 .description = {}})
            && command(
                  QStringLiteral("fake.openQuery"),
                  [this] {
                      setOutcome(
                          m_host->openQueryTab(
                              sessionNamed(m_host->setting(QStringLiteral("session")).toString()),
                              {}, m_host->setting(QStringLiteral("sql")).toString())
                              ? QStringLiteral("query tab")
                              : QStringLiteral("no query tab"));
                  })
            && host->addSetting({.key = QStringLiteral("container"),
                                 .defaultValue = QString(),
                                 .label = QStringLiteral("Container"),
                                 .description = {}})
            && command(QStringLiteral("fake.open"), [this] { open(); })
            && command(QStringLiteral("fake.runOwn"), [this] { runOwn(); })
            && command(QStringLiteral("fake.tables"), [this] { tables(); })
            && command(QStringLiteral("fake.close"),
                       [this] {
                           m_host->closeConnection(m_connection);
                           m_connection = 0;
                       })
            && command(QStringLiteral("fake.sessions"), [this] { listSessions(); })
            // A tab kind whose model's objectName is its state; "fake.openTab" opens one with the
            // "sql" setting as its state.
            && host->addTabKind({.id = QStringLiteral("fake.tab"),
                                 .create =
                                     [](const QString &state) {
                                         auto *model = new QObject;
                                         model->setObjectName(state);
                                         return owl::plugin::WorkspaceTab{
                                             .title = QStringLiteral("Fake tab"),
                                             .icon = {},
                                             .qml = QUrl(QStringLiteral("qrc:/fake/Tab.qml")),
                                             .model = model};
                                     },
                                 .save = [](QObject *model) { return model->objectName(); }})
            && command(QStringLiteral("fake.openTab"),
                       [this] {
                           setOutcome(
                               m_host->openTab(QStringLiteral("fake.tab"),
                                               m_host->setting(QStringLiteral("sql")).toString(),
                                               m_host->setting(QStringLiteral("key")).toString())
                                   ? QStringLiteral("tab")
                                   : QStringLiteral("no tab"));
                       })
            && host->addObjectAction(
                {.id = QStringLiteral("fake.where"),
                 .title = QStringLiteral("Fake: Where"),
                 .kinds = {QStringLiteral("session"), QStringLiteral("table")},
                 .run =
                     [this](const QString &sessionId, const owl::ObjectPath &path) {
                         setOutcome(QStringLiteral("where:%1:%2").arg(sessionId, path.toString()));
                     },
                 .drivers = {}})
            && host->addObjectAction(
                {.id = QStringLiteral("fake.pg"),
                 .title = QStringLiteral("Fake: PostgreSQL Only"),
                 .kinds = {QStringLiteral("session")},
                 .run =
                     [this](const QString &sessionId, const owl::ObjectPath &) {
                         setOutcome(QStringLiteral("pg:%1").arg(sessionId));
                     },
                 .drivers
                 = { QStringLiteral("postgres") }})
            // Refused: outside the prefix, a duplicate, without create / run; another plugin's
            // kind.
            && !host->addTabKind(
                {.id = QStringLiteral("other.tab"),
                 .create = [](const QString &) { return owl::plugin::WorkspaceTab{}; },
                 .save = {}})
            && !host->addTabKind(
                {.id = QStringLiteral("fake.tab"),
                 .create = [](const QString &) { return owl::plugin::WorkspaceTab{}; },
                 .save = {}})
            && !host->addTabKind({.id = QStringLiteral("fake.nothing"), .create = {}, .save = {}})
            && !host->addObjectAction({.id = QStringLiteral("other.where"),
                                       .title = {},
                                       .kinds = {},
                                       .run = [](const QString &, const owl::ObjectPath &){},
                                       .drivers = {}})
            && !host->addObjectAction({.id = QStringLiteral("fake.where"),
                                       .title = {},
                                       .kinds = {},
                                       .run = [](const QString &, const owl::ObjectPath &){},
                                       .drivers = {}})
            && !host->addObjectAction({.id = QStringLiteral("fake.norun"),
                                       .title = {},
                                       .kinds = {},
                                       .run = {},
                                       .drivers = {}})
            && !host->openTab(QStringLiteral("sample.tables"), {}, {})
            && !host->openQueryTab(QStringLiteral("no-such-session"), {},
                                   QStringLiteral("SELECT 1"))
            // Refused: outside the prefix, a built-in id, a duplicate.
            && !host->addCommand({.id = QStringLiteral("other.cmd"),
                                  .title = {},
                                  .category = {},
                                  .defaultShortcut = {},
                                  .run = [] {}})
            && !host->addCommand({.id = QStringLiteral("fake.say"),
                                  .title = {},
                                  .category = {},
                                  .defaultShortcut = {},
                                  .run = [] {}})
            && !host->addSetting(
                {.key = QStringLiteral("count"), .defaultValue = 1, .label = {}, .description = {
                 }});
        if (!ok)
            *error = QStringLiteral("the host didn't behave");
        return ok;
#endif
    }

    void shutdown() override { qputenv("OWL_FAKE_FEATURE_SHUTDOWN", "1"); }

private:
    bool command(const QString &id, std::function<void()> run)
    {
        return m_host->addCommand({.id = id,
                                   .title = id,
                                   .category = QStringLiteral("Fake"),
                                   .defaultShortcut = {},
                                   .run = std::move(run)});
    }

    void setOutcome(const QString &outcome)
    {
        m_host->setSetting(QStringLiteral("outcome"), outcome);
    }

    static QString errorText(const owl::DbError &error)
    {
        return QStringLiteral("error:%1:%2")
            .arg(owl::DbError::categoryName(error.category), error.message);
    }

    QString sessionNamed(const QString &name) const
    {
        for (const owl::plugin::SessionSummary &s : m_host->sessions()) {
            if (s.name == name)
                return s.id;
        }
        return {};
    }

    void open()
    {
        m_host->openConnection(
            {.sessionId = sessionNamed(m_host->setting(QStringLiteral("session")).toString()),
             .database = {},
             .opened =
                 [this](quint64 connection, const std::optional<owl::DbError> &error) {
                     if (error) {
                         setOutcome(errorText(*error));
                         return;
                     }
                     m_connection = connection;
                     setOutcome(QStringLiteral("opened"));
                 },
             .closed =
                 [this] {
                     m_connection = 0;
                     setOutcome(QStringLiteral("closed"));
                 }});
    }

    void runOwn() { run(m_connection); }

    void tables()
    {
        const owl::ObjectPath container{
            {{.kind = owl::kind::Database,
              .name = m_host->setting(QStringLiteral("container")).toString(),
              .oid = {}}}};
        m_host->readTables(m_connection, container,
                           [this](const owl::Result<QList<owl::TableDef>> &result) {
                               if (!result) {
                                   setOutcome(errorText(result.error()));
                                   return;
                               }
                               QStringList names;
                               for (const owl::TableDef &t : *result)
                                   names << t.name;
                               setOutcome(QStringLiteral("tables:") + names.join(u','));
                           });
    }

    void listSessions()
    {
        QStringList out;
        for (const owl::plugin::SessionSummary &s : m_host->sessions())
            out << QStringLiteral("%1:%2:%3").arg(s.name, s.level).arg(s.connected ? 1 : 0);
        setOutcome(out.join(u';'));
    }

    void run(quint64 connection = 0)
    {
        m_host->runQuery(
            {.tabId = connection != 0 ? QString() : m_host->currentQueryTab().tabId,
             .connection = connection,
             .sql = m_host->setting(QStringLiteral("sql")).toString(),
             .maxRows = 2,
             .done =
                 [this](const owl::plugin::QueryResult &result) {
                     QString outcome;
                     if (result.error) {
                         outcome = QStringLiteral("error:%1:%2")
                                       .arg(owl::DbError::categoryName(result.error->category),
                                            result.error->message);
                     } else {
                         QStringList names;
                         for (const owl::ColumnInfo &column : result.columns)
                             names << column.name;
                         outcome = QStringLiteral("rows:%1 truncated:%2 columns:%3")
                                       .arg(result.rows.size())
                                       .arg(result.truncated ? 1 : 0)
                                       .arg(names.join(u','));
                     }
                     m_host->setSetting(QStringLiteral("outcome"), outcome);
                 },
             .history = m_host->setting(QStringLiteral("history")).toBool()});
    }

    IPluginHost *m_host = nullptr;
    quint64 m_connection = 0;
};

#include "fakefeature.moc"
