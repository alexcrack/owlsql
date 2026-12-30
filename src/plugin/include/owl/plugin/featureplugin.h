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

#include "owl/core/dberror.h"
#include "owl/core/resultset.h"
#include "owl/core/value.h"

#include <QList>
#include <QObject>
#include <QString>
#include <QUrl>
#include <QVariant>
#include <QtPlugin>

#include <functional>
#include <optional>

namespace owl::plugin {

// The version of this interface plugins are built against, in their metadata ("pluginApi").
// Any change to the interface bumps it.
// 1: IFeaturePlugin, IPluginHost (commands, settings, messages)
// 2: query tabs: currentQueryTab(), runQuery(), cancelQuery(), addResultTab()
inline constexpr int pluginApiVersion = 2;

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

// The query tab a command acts on (docs/specs/plugins.md §3.2).
struct QueryTabInfo
{
    QString tabId; // empty: the current tab isn't a query tab
    QString sessionId;
    QString sessionName;
    QString driver; // "postgres", "mysql", "sqlite"
    QString database; // the database the tab's statements run in (empty: the session's)
    QString statement; // the statement under the cursor (the selection's, if any)
    QString selection; // the selected text
};

struct QueryResult
{
    QList<owl::ColumnInfo> columns; // the first result's
    QList<QList<owl::Value>> rows; // whole values, never cut short for a preview
    bool truncated = false; // more than maxRows rows
    qint64 affectedRows = -1;
    QList<owl::ServerMessage> messages;
    // The server's, or the host's: not connected, no such tab, refused by the guard (category
    // Permission), declined by the user or cancelled (Cancelled).
    std::optional<owl::DbError> error;
};

// A statement for runQuery(). It runs on the query tab's own connection, after what the tab is
// running, and through the tab's safety guard: on a production session a write asks first and
// an unbounded write is refused, as for the user's own statements.
struct QueryRequest
{
    QString tabId;
    QString sql; // one statement
    qsizetype maxRows = 1000; // rows kept from the first result; the rest are skipped
    // Called once on the GUI thread, never from inside runQuery().
    std::function<void(const QueryResult &)> done;
};

// A tab in a query tab's result area, next to Result and Messages. `qml` is a component in the
// plugin's own QML module ("qrc:/qt/qml/Acme/Explain/PlanView.qml"); it gets `model` in a
// property of that name. The tab lasts until the query tab runs again or closes; then the host
// deletes `model`, which it owns from here on.
struct ResultTab
{
    QString title;
    QString icon; // a Tabler icon name ("binary-tree"); may be empty
    QUrl qml;
    QObject *model = nullptr;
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

    // The window's current tab, if it's a query tab.
    virtual QueryTabInfo currentQueryTab() const = 0;
    // Runs request.sql; request.done gets the outcome. Returns an id for cancelQuery().
    virtual quint64 runQuery(const QueryRequest &request) = 0;
    // done is still called, with a Cancelled error, unless the statement had finished.
    virtual void cancelQuery(quint64 id) = 0;
    // Shows the tab in the query tab and switches to it; false (and the model deleted) when
    // there's no such query tab or the plugin is shutting down.
    virtual bool addResultTab(const QString &tabId, const ResultTab &tab) = 0;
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
