// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QHash>
#include <QObject>
#include <QStringList>
#include <QVariantList>
#include <QtQmlIntegration/qqmlintegration.h>

#include <functional>
#include <memory>
#include <vector>

class QJSEngine;
class QPluginLoader;
class QQmlEngine;

namespace owl::plugin {
class IFeaturePlugin;
}

namespace owl::app {

class CommandRegistry;
class Settings;
class PluginHost;

// Loads the feature plugins (docs/specs/plugins.md) and gives each one its IPluginHost: commands
// in the CommandRegistry, settings in Settings under the plugin's prefix, messages for the window.
// QML: Plugins.commands (the plugin commands, bound to window actions in Main.qml),
// Plugins.plugins, and onMessageRequested.
class PluginManager : public QObject
{
    Q_OBJECT
    QML_NAMED_ELEMENT(Plugins)
    QML_SINGLETON

    // [{id, name, version, file}] of the loaded plugins.
    Q_PROPERTY(QVariantList plugins READ plugins NOTIFY pluginsChanged FINAL)
    Q_PROPERTY(QStringList commands READ commands NOTIFY pluginsChanged FINAL)
    Q_PROPERTY(QStringList problems READ problems NOTIFY pluginsChanged FINAL)

public:
    PluginManager(CommandRegistry *commands, Settings *settings, QObject *parent);
    ~PluginManager() override;

    static PluginManager *create(QQmlEngine *qmlEngine, QJSEngine *jsEngine);

    // Loads the plugins in each directory, in file name order; a plugin built for another API,
    // with a duplicate id, or failing to initialize is skipped and named in the problems.
    void load(const QStringList &directories);
    // Calls each plugin's shutdown() once, in reverse load order.
    void shutdown();

    QVariantList plugins() const;
    QStringList commands() const { return m_commandIds; }
    QStringList problems() const { return m_problems; }

signals:
    void pluginsChanged();
    void messageRequested(const QString &title, const QString &text);

private:
    friend class PluginHost;

    struct Loaded
    {
        QString id;
        QString name;
        QString version;
        QString file;
        QPluginLoader *loader = nullptr;
        plugin::IFeaturePlugin *plugin = nullptr;
        std::unique_ptr<PluginHost> host;
    };

    void loadFile(const QString &path);
    void run(const QString &commandId);

    CommandRegistry *m_registry;
    Settings *m_settings;
    std::vector<Loaded> m_loaded;
    QHash<QString, std::function<void()>> m_handlers;
    QStringList m_commandIds;
    QStringList m_problems;
    bool m_shutDown = false;
};

} // namespace owl::app
