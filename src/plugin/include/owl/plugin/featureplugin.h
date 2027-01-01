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

#include "owl/core/catalog.h"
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
// 3: sessions(), onSessionsChanged(), own connections (openConnection(), closeConnection(),
//    QueryRequest::connection), readChildren(), readTables()
// 4: workspace tabs (addTabKind(), openTab()), sidebar entries (addObjectAction())
// 5: QueryRequest::history, openQueryTab(), openTab()'s key, ObjectAction::drivers
inline constexpr int pluginApiVersion = 5;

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

// A saved session (docs/specs/plugins.md §3.3).
struct SessionSummary
{
    QString id;
    QString name;
    QString driver; // "postgres", "mysql", "sqlite"
    QString level; // "dev", "staging", "prod"
    QString database; // the session's own database ("" when it has none)
    bool connected = false;
    bool readOnly = false;
};

// A connection of the plugin's own on a session, for openConnection(): the session is opened
// first if it isn't (asking for its password as usual), then the connection, on `database` (empty:
// the session's). With the session's "single connection" option it's the session's connection.
struct ConnectionRequest
{
    QString sessionId;
    QString database;
    // Once: the connection's id for runQuery() and the catalog reads, or why there is none.
    std::function<void(quint64 connection, const std::optional<owl::DbError> &error)> opened;
    // When it goes without closeConnection(): the session disconnected. May be empty.
    std::function<void()> closed;
};

// A statement for runQuery(). It runs on a query tab's own connection, after what the tab is
// running, or on one of the plugin's connections; either way through the session's safety guard:
// on a production session a write asks first (in the tab's dialog, or one over the window) and
// an unbounded write is refused, as for the user's own statements. Internal by default: in the
// Log panel, not in the query history.
struct QueryRequest
{
    QString tabId;
    quint64 connection = 0; // instead of tabId: a connection from openConnection()
    QString sql; // one statement
    qsizetype maxRows = 1000; // rows kept from the first result; the rest are skipped
    // Called once on the GUI thread, never from inside runQuery().
    std::function<void(const QueryResult &)> done;
    // Recorded in the query history (with the plugin's name as its source) once it ends, as a
    // statement the user ran in a query tab of that session: for what the user asked the plugin
    // to run (a cancel, a kill), not its polling.
    bool history = false;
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

// A workspace tab's content, as TabKind::create makes it: the plugin's QML ("qrc:/qt/qml/..."),
// given `model` in a property of that name. The host owns `model` and deletes it when the tab
// closes or the app quits.
struct WorkspaceTab
{
    QString title;
    QString icon; // a Tabler icon name; may be empty
    QUrl qml;
    QObject *model = nullptr;
};

// A kind of workspace tab (docs/specs/plugins.md §3.4), next to query and object tabs. Its tabs
// are saved with the workspace and come back after a restart: `save` gives a tab's state, any
// text (JSON, say), and `create` makes the tab again from it. A tab whose plugin isn't loaded
// comes back as a placeholder that keeps its state.
struct TabKind
{
    QString id; // starts with the plugin's id and a dot: "dashboard.activity"
    // A tab from its state: "" for a new one (openTab() passes what it's given).
    std::function<WorkspaceTab(const QString &state)> create;
    // The tab's state, from its model, when the workspace is saved. May be empty: no state.
    std::function<QString(QObject *model)> save;
};

// An entry in the sidebar's context menu (docs/specs/plugins.md §3.4).
struct ObjectAction
{
    QString id; // starts with the plugin's id and a dot: "erd.show"
    QString title; // "Show Diagram"
    // The rows it's offered on: "session", or node kinds (owl::kind: "database", "schema",
    // "table", "view"…).
    QStringList kinds;
    // Called on the GUI thread with the row's session and catalog path (empty for "session").
    std::function<void(const QString &sessionId, const owl::ObjectPath &path)> run;
    // The session drivers it's offered for ("postgres", "mysql", "sqlite"); empty: all.
    QStringList drivers;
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

    // The saved sessions, in the sidebar's order.
    virtual QList<SessionSummary> sessions() const = 0;
    // `changed` is called when sessions are added, removed or edited, or connect or disconnect.
    virtual void onSessionsChanged(std::function<void()> changed) = 0;

    // Returns the connection's id at once; request.opened says when it can be used.
    virtual quint64 openConnection(const ConnectionRequest &request) = 0;
    // Closes it (rolling back what it left open); its `closed` isn't called.
    virtual void closeConnection(quint64 connection) = 0;

    // The catalog, read on one of the plugin's connections (on PostgreSQL its database's).
    // `done` is called once from the event loop.
    // The nodes below `path` (the root: the databases), as the sidebar shows them.
    virtual void readChildren(quint64 connection, const owl::ObjectPath &path,
                              std::function<void(const owl::Result<QList<owl::ObjectNode>> &)> done)
        = 0;
    // Every table and view in `container` (a PostgreSQL schema, a MySQL or SQLite database) with
    // its columns, keys, indexes and triggers, read together (ICatalog::tables()).
    virtual void readTables(quint64 connection, const owl::ObjectPath &container,
                            std::function<void(const owl::Result<QList<owl::TableDef>> &)> done)
        = 0;

    // False for an id outside the plugin's prefix, one that exists, or a kind without `create`.
    virtual bool addTabKind(const TabKind &kind) = 0;
    // Opens a tab of one of the plugin's kinds and shows it; false for an unknown kind. With a
    // `key`, a tab of that kind already open with the same key is shown instead (state unused):
    // one tab per session, say. Keys are kept with the tabs' state across restarts.
    virtual bool openTab(const QString &kind, const QString &state, const QString &key) = 0;
    // False for an id outside the plugin's prefix, one that exists, or one without `run`.
    virtual bool addObjectAction(const ObjectAction &action) = 0;

    // A new query tab on the session holding `sql`, not run, in `database` (empty: the
    // session's), shown at once; false for an unknown session.
    virtual bool openQueryTab(const QString &sessionId, const QString &database, const QString &sql)
        = 0;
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
