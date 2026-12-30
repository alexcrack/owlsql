// SPDX-License-Identifier: GPL-3.0-or-later
// The sample feature plugin (docs/specs/plugins.md): a setting and a command that shows it, and
// "Describe Statement", which runs the query tab's statement without its rows and shows the
// columns it returns in a result tab of its own QML. It includes only the Plugin Interface, as a
// closed plugin must (PLUGIN-INTERFACE).

#include "owl/plugin/featureplugin.h"

#include <QObject>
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

    IPluginHost *m_host = nullptr;
};

#include "sampleplugin.moc"
