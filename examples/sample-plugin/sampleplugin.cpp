// SPDX-License-Identifier: GPL-3.0-or-later
// The sample feature plugin (docs/specs/plugins.md): a setting and a command that shows it;
// "Describe Statement", which runs the query tab's statement without its rows and shows the
// columns it returns in a result tab of its own QML; and "List Tables" in the sidebar's menu on a
// schema or database, a workspace tab that reads its tables on a connection of its own and comes
// back after a restart. It includes only the Plugin Interface, as a closed plugin must
// (PLUGIN-INTERFACE).

#include "owl/plugin/featureplugin.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QVariantList>

using owl::plugin::IFeaturePlugin;
using owl::plugin::IPluginHost;
using owl::plugin::QueryResult;
using owl::plugin::QueryTabInfo;

// The result tab's model: what DescribeView.qml shows.
class DescribeModel : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QString statement READ statement CONSTANT FINAL)
    // [{name, type, nullable}]
    Q_PROPERTY(QVariantList columns READ columns CONSTANT FINAL)

public:
    DescribeModel(QString statement, QVariantList columns)
        : m_statement(std::move(statement))
        , m_columns(std::move(columns))
    { }

    QString statement() const { return m_statement; }
    QVariantList columns() const { return m_columns; }

private:
    QString m_statement;
    QVariantList m_columns;
};

// A List Tables tab's model (TablesView.qml): the tables of one schema or database, read on a
// connection of the plugin's own when the tab asks (a restored tab waits for the user).
class TablesModel : public QObject
{
    Q_OBJECT
    Q_PROPERTY(QString where READ where CONSTANT FINAL)
    Q_PROPERTY(bool busy READ busy NOTIFY changed FINAL)
    Q_PROPERTY(QString message READ message NOTIFY changed FINAL)
    // [{name, kind, columns, indexes}]
    Q_PROPERTY(QVariantList tables READ tables NOTIFY changed FINAL)

public:
    TablesModel(IPluginHost *host, QString sessionId, owl::ObjectPath path)
        : m_host(host)
        , m_sessionId(std::move(sessionId))
        , m_path(std::move(path))
    { }
    ~TablesModel() override
    {
        if (m_connection)
            m_host->closeConnection(m_connection);
    }

    QString sessionId() const { return m_sessionId; }
    const owl::ObjectPath &path() const { return m_path; }
    QString where() const
    {
        QString session = m_sessionId;
        for (const owl::plugin::SessionSummary &s : m_host->sessions()) {
            if (s.id == m_sessionId)
                session = s.name;
        }
        return session + u" · " + m_path.last().name;
    }
    bool busy() const { return m_busy; }
    QString message() const { return m_message; }
    QVariantList tables() const { return m_tables; }

    // Reads the tables: opens the connection first (the session too, if it isn't).
    Q_INVOKABLE void load()
    {
        if (m_busy)
            return;
        setState(true, tr("Reading…"));
        if (m_connection) {
            read();
            return;
        }
        const QPointer<TablesModel> self(this);
        m_host->openConnection(
            {.sessionId = m_sessionId,
             .database = m_path.find(owl::kind::Database),
             .opened =
                 [self](quint64 connection, const std::optional<owl::DbError> &error) {
                     if (!self)
                         return;
                     if (error) {
                         self->setState(false, error->message);
                         return;
                     }
                     self->m_connection = connection;
                     self->read();
                 },
             .closed =
                 [self] {
                     if (self)
                         self->m_connection = 0;
                 }});
    }

signals:
    void changed();

private:
    void read()
    {
        const QPointer<TablesModel> self(this);
        m_host->readTables(
            m_connection, m_path, [self](const owl::Result<QList<owl::TableDef>> &result) {
                if (!self)
                    return;
                if (!result) {
                    self->setState(false, result.error().message);
                    return;
                }
                self->m_tables.clear();
                for (const owl::TableDef &table : *result) {
                    self->m_tables
                        << QVariantMap{{QStringLiteral("name"), table.name},
                                       {QStringLiteral("kind"), table.kind},
                                       {QStringLiteral("columns"), table.columns.size()},
                                       {QStringLiteral("indexes"), table.indexes.size()}};
                }
                self->setState(false, result->isEmpty() ? tr("No tables.") : QString());
            });
    }

    void setState(bool busy, const QString &message)
    {
        m_busy = busy;
        m_message = message;
        emit changed();
    }

    IPluginHost *m_host;
    QString m_sessionId;
    owl::ObjectPath m_path;
    quint64 m_connection = 0;
    bool m_busy = false;
    QString m_message;
    QVariantList m_tables;
};

class SamplePlugin
    : public QObject
    , public IFeaturePlugin
{
    Q_OBJECT
    Q_PLUGIN_METADATA(IID OWL_FEATURE_PLUGIN_IID FILE "sample.json")
    Q_INTERFACES(owl::plugin::IFeaturePlugin)

public:
    bool initialize(IPluginHost *host, QString *error) override
    {
        Q_UNUSED(error)
        m_host = host;
        // settings.json: "sample.greeting"; the Settings dialog shows it on its Plugins page.
        host->addSetting({.key = QStringLiteral("greeting"),
                          .defaultValue = QStringLiteral("Hello from a plugin"),
                          .label = tr("Greeting"),
                          .description = tr("What Sample: Greet shows.")});
        // In the command palette; keybindings.json can give them shortcuts.
        host->addCommand({.id = QStringLiteral("sample.greet"),
                          .title = tr("Sample: Greet"),
                          .category = tr("Sample plugin"),
                          .defaultShortcut = {},
                          .run = [this] { greet(); }});
        host->addCommand({.id = QStringLiteral("sample.describe"),
                          .title = tr("Sample: Describe Statement"),
                          .category = tr("Sample plugin"),
                          .defaultShortcut = {},
                          .run = [this] { describe(); }});
        // A workspace tab, saved with the workspace as {sessionId, path}.
        host->addTabKind(
            {.id = QStringLiteral("sample.tables"),
             .create = [this](const QString &state) { return tablesTab(state); },
             .save =
                 [](QObject *model) {
                     const auto *tables = qobject_cast<TablesModel *>(model);
                     if (!tables)
                         return QString();
                     return QString::fromUtf8(
                         QJsonDocument(
                             QJsonObject{{QStringLiteral("sessionId"), tables->sessionId()},
                                         {QStringLiteral("path"),
                                          QJsonValue::fromVariant(tables->path().toVariant())}})
                             .toJson(QJsonDocument::Compact));
                 }});
        // In the sidebar's menu on a schema, or a database where there are no schemas; one tab per
        // schema (its key), shown again when asked again.
        host->addObjectAction(
            {.id = QStringLiteral("sample.listTables"),
             .title = tr("Sample: List Tables"),
             .kinds = {QStringLiteral("schema"), QStringLiteral("database")},
             .run =
                 [this](const QString &sessionId, const owl::ObjectPath &path) {
                     m_host->openTab(
                         QStringLiteral("sample.tables"),
                         QString::fromUtf8(
                             QJsonDocument(QJsonObject{{QStringLiteral("sessionId"), sessionId},
                                                       {QStringLiteral("path"),
                                                        QJsonValue::fromVariant(path.toVariant())},
                                                       {QStringLiteral("load"), true}})
                                 .toJson(QJsonDocument::Compact)),
                         sessionId + u'/' + path.toString());
                 },
             .drivers = {}});
        return true;
    }

    void shutdown() override { m_host = nullptr; }

private:
    void greet()
    {
        m_host->showMessage(
            tr("Sample plugin"),
            tr("%1 (OwlSql %2)")
                .arg(m_host->setting(QStringLiteral("greeting")).toString(), m_host->appVersion()));
    }

    // The statement as a subquery that returns no rows: its columns, without running it for
    // real. Statements that aren't queries fail to parse, which the message says.
    void describe()
    {
        const QueryTabInfo tab = m_host->currentQueryTab();
        if (tab.tabId.isEmpty() || tab.statement.trimmed().isEmpty()) {
            m_host->showMessage(tr("Describe Statement"),
                                tr("Put the cursor on a query in a query tab."));
            return;
        }
        QString statement = tab.statement.trimmed();
        while (statement.endsWith(u';'))
            statement.chop(1);
        const QString tabId = tab.tabId;
        m_host->runQuery(
            {.tabId = tabId,
             .sql
             = QStringLiteral("SELECT * FROM (%1) AS sample_describe WHERE 1 = 0").arg(statement),
             .maxRows = 0,
             .done = [this, tabId, statement](const QueryResult &result) {
                 if (!m_host)
                     return;
                 if (result.error) {
                     m_host->showMessage(tr("Describe Statement"), result.error->message);
                     return;
                 }
                 QVariantList columns;
                 for (const owl::ColumnInfo &column : result.columns) {
                     columns << QVariantMap{{QStringLiteral("name"), column.name},
                                            {QStringLiteral("type"), column.nativeType},
                                            {QStringLiteral("nullable"), column.nullable}};
                 }
                 m_host->addResultTab(tabId,
                                      {.title = tr("Columns"),
                                       .icon = QStringLiteral("columns"),
                                       .qml = QUrl(QStringLiteral(
                                           "qrc:/qt/qml/OwlSql/Examples/Sample/DescribeView.qml")),
                                       .model = new DescribeModel(statement, columns)});
             }});
    }

    // A List Tables tab from its state; one the user just opened reads at once.
    owl::plugin::WorkspaceTab tablesTab(const QString &state)
    {
        const QJsonObject json = QJsonDocument::fromJson(state.toUtf8()).object();
        const owl::ObjectPath path = owl::ObjectPath::fromVariant(json.value(u"path").toVariant());
        if (path.isRoot())
            return {};
        auto *model = new TablesModel(m_host, json.value(u"sessionId").toString(), path);
        if (json.value(u"load").toBool())
            model->load();
        return {.title = tr("Tables: %1").arg(path.last().name),
                .icon = QStringLiteral("table"),
                .qml = QUrl(QStringLiteral("qrc:/qt/qml/OwlSql/Examples/Sample/TablesView.qml")),
                .model = model};
    }

    IPluginHost *m_host = nullptr;
};

#include "sampleplugin.moc"
