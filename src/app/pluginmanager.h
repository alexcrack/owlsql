// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "owl/plugin/featureplugin.h"

#include <QHash>
#include <QObject>
#include <QPointer>
#include <QStringList>
#include <QVariantList>
#include <QtQmlIntegration/qqmlintegration.h>

#include <functional>
#include <memory>
#include <vector>

class QJSEngine;
class QPluginLoader;
class QQmlEngine;

namespace owl {
class ConnectionWorker;
class QueryJob;
} // namespace owl

namespace owl::app {

class CommandRegistry;
class HistoryStore;
class SessionManager;
class SessionStore;
class Settings;
class PluginHost;

// Loads the feature plugins (docs/specs/plugins.md) and gives each one its IPluginHost: commands
// in the CommandRegistry, settings in Settings under the plugin's prefix, messages for the window,
// statements on a query tab's connection and result tabs in it.
// QML: Plugins.commands (the plugin commands, bound to window actions in Main.qml),
// Plugins.plugins, onMessageRequested; Plugins.currentTab (set by Main.qml), resultTabs(tabId)
// and the guard (onGuardRequested, answerGuard()) for QueryTab. Statements a plugin asks to be
// recorded go to the query history with its name as their source.
class PluginManager : public QObject
{
    Q_OBJECT
    QML_NAMED_ELEMENT(Plugins)
    QML_SINGLETON

    // [{id, name, version, file}] of the loaded plugins.
    Q_PROPERTY(QVariantList plugins READ plugins NOTIFY pluginsChanged FINAL)
    Q_PROPERTY(QStringList commands READ commands NOTIFY pluginsChanged FINAL)
    Q_PROPERTY(QStringList problems READ problems NOTIFY pluginsChanged FINAL)
    // Every feature plugin found, loaded or not, in load order, for Help → Plugins: [{id, name,
    // version, description, file, loaded, problem}]; a refused one has what its metadata says.
    Q_PROPERTY(QVariantList installed READ installed NOTIFY pluginsChanged FINAL)
    // The directories plugins were loaded from.
    Q_PROPERTY(QStringList directories READ directories NOTIFY pluginsChanged FINAL)
    // The window's current tab item; a QueryTab answers pluginContext().
    Q_PROPERTY(
        QObject *currentTab READ currentTab WRITE setCurrentTab NOTIFY currentTabChanged FINAL)
    // The sidebar's plugin entries: [{id, title, kinds, drivers}].
    Q_PROPERTY(QVariantList objectActions READ objectActions NOTIFY pluginsChanged FINAL)

public:
    // `store` and `sessions` may be null (no sessions for plugins: tests).
    PluginManager(CommandRegistry *commands, Settings *settings, SessionStore *store,
                  SessionManager *sessions, QObject *parent);
    ~PluginManager() override;

    static PluginManager *create(QQmlEngine *qmlEngine, QJSEngine *jsEngine);

    // Where plugins' statements with QueryRequest::history go; null: nowhere (tests).
    void setHistory(HistoryStore *history) { m_history = history; }

    // Loads the plugins in each directory, in file name order; a plugin built for another API,
    // with a duplicate id, or failing to initialize is skipped and named in the problems.
    void load(const QStringList &directories);
    // Calls each plugin's shutdown() once, in reverse load order.
    void shutdown();

    QVariantList plugins() const;
    QStringList commands() const { return m_commandIds; }
    QStringList problems() const { return m_problems; }
    QVariantList installed() const;
    QStringList directories() const { return m_directories; }
    // What --list-plugins prints, one line each: "Plugin: <id> <version> (<name>) <file>" per
    // loaded plugin, then "Problem: <text>" per problem.
    QStringList listing() const;
    QObject *currentTab() const { return m_currentTab; }
    void setCurrentTab(QObject *tab);

    // A query tab's plugin result tabs: [{title, icon, qml, model}].
    Q_INVOKABLE QVariantList resultTabs(const QString &tabId) const;
    // When the tab runs again or closes.
    Q_INVOKABLE void clearResultTabs(const QString &tabId);
    // The user's answer to guardRequested.
    Q_INVOKABLE void answerGuard(int requestId, bool run);

    // Workspace tabs (specs/plugins.md §3.4). A tab of `kind` made from `state`, with the key it
    // was opened with: {ok, uid, title, icon, qml, model}, or {ok: false, plugin} (the plugin the
    // kind needs isn't loaded).
    Q_INVOKABLE QVariantMap createWorkspaceTab(const QString &kind, const QString &state,
                                               const QString &key = {});
    // The same for a tab a plugin opened (workspaceTabOpened); {ok: false} once released.
    Q_INVOKABLE QVariantMap workspaceTab(const QString &uid) const;
    // The tab's state to save.
    Q_INVOKABLE QString workspaceTabState(const QString &uid) const;
    // The tab closed: its model goes.
    Q_INVOKABLE void releaseWorkspaceTab(const QString &uid);

    QVariantList objectActions() const;
    // A sidebar entry chosen on the row at `path` of `sessionId`.
    Q_INVOKABLE void runObjectAction(const QString &id, const QString &sessionId,
                                     const QVariantList &path);

signals:
    void pluginsChanged();
    void messageRequested(const QString &title, const QString &text);
    void currentTabChanged();
    // `index` is the new tab's, to switch to; -1 when the tabs were cleared.
    void resultTabsChanged(const QString &tabId, int index);
    // A plugin's statement needs the user's yes (QueryRunner::review()): the query tab asks, or
    // (tabId "") the window, for a plugin's own connection on `sessionId`.
    void guardRequested(int requestId, const QString &tabId, const QString &sessionId,
                        const QVariantMap &review);
    // A plugin opened a workspace tab: Main.qml adds it (its content: workspaceTab(uid)) and
    // saves `key` with its state.
    void workspaceTabOpened(const QString &uid, const QString &kind, const QString &state,
                            const QString &key, const QString &title, const QString &icon);
    // A plugin asked for a tab it has open, by its key: Main.qml shows it.
    void workspaceTabShown(const QString &uid);
    // A plugin asked for a query tab holding `sql` (openQueryTab()).
    void queryTabRequested(const QString &sessionId, const QString &database, const QString &sql);

private:
    friend class PluginHost;

    struct Loaded
    {
        QString id;
        QString name;
        QString version;
        QString description;
        QString file;
        QPluginLoader *loader = nullptr;
        plugin::IFeaturePlugin *plugin = nullptr;
        std::unique_ptr<PluginHost> host;
    };

    struct Query;
    struct Connection
    {
        QString pluginId;
        QString sessionId;
        QString database;
        QString key; // the session's name for it: "plugin:<id>:<n>"
        std::function<void(quint64, const std::optional<DbError> &)> opened;
        std::function<void()> closed;
        QPointer<ConnectionWorker> worker; // set once open; gone with the session
        bool open = false;
    };
    struct TabKindEntry
    {
        QString pluginId;
        std::function<plugin::WorkspaceTab(const QString &)> create;
        std::function<QString(QObject *)> save;
    };
    struct WorkspaceEntry
    {
        QString kind;
        QString key; // openTab()'s: one tab per key
        QString title;
        QString icon;
        QUrl qml;
        QPointer<QObject> model;
    };
    struct ActionEntry
    {
        QString id;
        QString pluginId;
        QString title;
        QStringList kinds;
        QStringList drivers;
        std::function<void(const QString &, const ObjectPath &)> run;
    };
    struct Tab
    {
        QString title;
        QString icon;
        QUrl qml;
        QPointer<QObject> model;
    };

    void loadFile(const QString &path);
    void run(const QString &commandId);

    plugin::QueryTabInfo queryTabInfo() const;
    quint64 runQuery(const QString &pluginId, const plugin::QueryRequest &request);
    // A statement with QueryRequest::history, ended: into the query history.
    void recordHistory(const Query &query);
    void startQuery(quint64 id);
    void cancelQuery(quint64 id);
    // Ends the query: `done` is called from the event loop.
    void finishQuery(quint64 id, const std::optional<DbError> &error);
    bool addResultTab(const QString &tabId, const plugin::ResultTab &tab);

    QList<plugin::SessionSummary> sessionSummaries() const;
    void notifySessionsChanged();
    quint64 openConnection(const QString &pluginId, const plugin::ConnectionRequest &request);
    void closeConnection(quint64 id);
    // The session's state changed: pending connections open or fail, open ones may go.
    void updateConnections(const QString &sessionId);
    // Runs `task` on the connection's worker thread; its result comes back to `done` (GUI
    // thread, from the event loop), unless the manager is gone or shut down.
    template<typename T>
    void readCatalog(quint64 connection, std::function<Result<T>(ICatalog &)> task,
                     std::function<void(const Result<T> &)> done);
    bool addTabKind(const QString &pluginId, const plugin::TabKind &kind);
    bool openTab(const QString &pluginId, const QString &kind, const QString &state,
                 const QString &key);
    bool openQueryTab(const QString &sessionId, const QString &database, const QString &sql);
    bool addObjectAction(const QString &pluginId, const plugin::ObjectAction &action);
    // Makes a tab of `kind`: its uid, or "" when the kind is unknown or makes no tab.
    QString makeWorkspaceTab(const QString &kind, const QString &state, const QString &key);
    static QVariantMap workspaceTabMap(const QString &uid, const WorkspaceEntry &entry);
    // Calls `call` from the event loop, unless the plugins have been shut down by then.
    void later(std::function<void()> call);

    CommandRegistry *m_registry;
    Settings *m_settings;
    SessionStore *m_store;
    SessionManager *m_sessions;
    HistoryStore *m_history = nullptr;
    QList<std::function<void()>> m_sessionWatchers;
    QHash<quint64, Connection> m_connections;
    quint64 m_nextConnection = 0;
    std::vector<Loaded> m_loaded;
    QHash<QString, std::function<void()>> m_handlers;
    QStringList m_commandIds;
    QStringList m_problems;
    QVariantList m_installed;
    QStringList m_directories;
    QPointer<QObject> m_currentTab;
    QHash<quint64, std::shared_ptr<Query>> m_queries;
    quint64 m_nextQuery = 0;
    QHash<QString, QList<Tab>> m_tabs;
    QHash<QString, TabKindEntry> m_tabKinds;
    QHash<QString, WorkspaceEntry> m_workspaceTabs;
    quint64 m_nextWorkspaceTab = 0;
    QList<ActionEntry> m_actions;
    bool m_shutDown = false;
};

} // namespace owl::app
