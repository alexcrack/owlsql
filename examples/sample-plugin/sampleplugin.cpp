// SPDX-License-Identifier: GPL-3.0-or-later
// The sample feature plugin (docs/specs/plugins.md): a setting and a command that shows it.
// It includes only the Plugin Interface, as a closed plugin must (PLUGIN-INTERFACE).

#include "owl/plugin/featureplugin.h"

#include <QObject>

using owl::plugin::IFeaturePlugin;
using owl::plugin::IPluginHost;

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
        // In the command palette; keybindings.json can give it a shortcut.
        host->addCommand({.id = QStringLiteral("sample.greet"),
                          .title = tr("Sample: Greet"),
                          .category = tr("Sample plugin"),
                          .defaultShortcut = {},
                          .run = [this] { greet(); }});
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

    IPluginHost *m_host = nullptr;
};

#include "sampleplugin.moc"
