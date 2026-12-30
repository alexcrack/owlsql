// SPDX-License-Identifier: GPL-3.0-or-later
// Fake feature plugins for tst_plugins (docs/specs/plugins.md): one source, built three ways.
//   FAKE_FEATURE_FAIL: initialize() fails after adding a command (none must be left behind).
//   otherwise: a setting "fake.count", commands "fake.bump" (increments it) and "fake.say"
//   (shows a message); a command outside the prefix and a duplicate are refused. "fake.run"
//   runs the setting "fake.sql" on the current query tab (2 rows at most) and writes what came
//   of it to "fake.outcome": "rows:<n> truncated:<0|1> columns:<a,b>" or "error:<category>:<msg>".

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
        const bool ok = host->addSetting({.key = QStringLiteral("count"),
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
    void run()
    {
        m_host->runQuery({.tabId = m_host->currentQueryTab().tabId,
                          .sql = m_host->setting(QStringLiteral("sql")).toString(),
                          .maxRows = 2,
                          .done = [this](const owl::plugin::QueryResult &result) {
                              QString outcome;
                              if (result.error) {
                                  outcome
                                      = QStringLiteral("error:%1:%2")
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
                          }});
    }

    IPluginHost *m_host = nullptr;
};

#include "fakefeature.moc"
