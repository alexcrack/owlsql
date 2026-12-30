// SPDX-License-Identifier: GPL-3.0-or-later
// Fake feature plugins for tst_plugins (docs/specs/plugins.md): one source, built three ways.
//   FAKE_FEATURE_FAIL: initialize() fails after adding a command (none must be left behind).
//   otherwise: a setting "fake.count", commands "fake.bump" (increments it) and "fake.say"
//   (shows a message); a command outside the prefix and a duplicate are refused.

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
    IPluginHost *m_host = nullptr;
};

#include "fakefeature.moc"
