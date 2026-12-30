// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

// The feature plugin interface (docs/specs/plugins.md §3), part of the OwlSql Plugin Interface
// (PLUGIN-INTERFACE). A feature plugin is a shared library with one IFeaturePlugin, loaded at
// startup from OwlSql's plugins directory; it uses OwlSql only through IPluginHost.
//
//   class HelloPlugin : public QObject, public owl::plugin::IFeaturePlugin
//   {
//       Q_OBJECT
//       Q_PLUGIN_METADATA(IID OWL_FEATURE_PLUGIN_IID FILE "hello.json")
//       Q_INTERFACES(owl::plugin::IFeaturePlugin)
//       ...
//   };
//
// hello.json: { "id": "hello", "name": "Hello", "version": "1.0", "pluginApi": 1 }. A plugin
// whose "pluginApi" isn't pluginApiVersion is never loaded (one number, decision 276).

#include <QString>
#include <QVariant>
#include <QtPlugin>

#include <functional>

namespace owl::plugin {

// The version of this interface plugins are built against, in their metadata ("pluginApi").
// Any change to the interface bumps it.
// 1: IFeaturePlugin, IPluginHost (commands, settings, messages)
inline constexpr int pluginApiVersion = 1;

// A command: in the command palette, with a default shortcut that keybindings.json can change
// (docs/specs/plugins.md §3.2). The id starts with the plugin's id and a dot ("hello.greet").
struct PluginCommand
{
    QString id;
    QString title; // "Hello: Greet"
    QString category; // the palette's group, e.g. the plugin's name
    QString defaultShortcut; // portable text ("Ctrl+Alt+H"); Ctrl is Cmd on macOS; may be empty
    std::function<void()> run; // called on the GUI thread
};

// A setting in settings.json, under the plugin's prefix: key "greeting" of plugin "hello" is
// "hello.greeting". Its type is the default value's: bool, int or string.
struct PluginSetting
{
    QString key;
    QVariant defaultValue;
    QString label; // the Settings dialog's title for it
    QString description;
};

// What OwlSql offers a plugin; one per plugin, valid from initialize() until shutdown().
class IPluginHost
{
public:
    virtual ~IPluginHost() = default;

    // The plugin's id, from its metadata.
    virtual QString pluginId() const = 0;
    // OwlSql's version as About shows it ("0.9.0", "0.9.0-dev.12").
    virtual QString appVersion() const = 0;

    // False (with a warning in the log) for an id outside the plugin's prefix or one that
    // exists.
    virtual bool addCommand(const PluginCommand &command) = 0;

    // False for a key that exists or a default of another type.
    virtual bool addSetting(const PluginSetting &setting) = 0;
    // The setting's value (its default until the user changes it); key without the prefix.
    virtual QVariant setting(const QString &key) const = 0;
    virtual bool setSetting(const QString &key, const QVariant &value) = 0;

    // A message in a dialog over the window.
    virtual void showMessage(const QString &title, const QString &text) = 0;
};

class IFeaturePlugin
{
public:
    virtual ~IFeaturePlugin() = default;

    // Called once after loading; the host outlives the plugin. False (with *error) unloads it.
    virtual bool initialize(IPluginHost *host, QString *error) = 0;
    // Called once before the app quits.
    virtual void shutdown() = 0;
};

} // namespace owl::plugin

#define OWL_FEATURE_PLUGIN_IID "org.owlsql.FeaturePlugin/1"
Q_DECLARE_INTERFACE(owl::plugin::IFeaturePlugin, OWL_FEATURE_PLUGIN_IID)
