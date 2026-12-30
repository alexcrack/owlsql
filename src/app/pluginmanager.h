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
class SessionManager;
class SessionStore;
class Settings;
class PluginHost;

// Loads the feature plugins (docs/specs/plugins.md) and gives each one its IPluginHost: commands
// in the CommandRegistry, settings in Settings under the plugin's prefix, messages for the window,
// statements on a query tab's connection and result tabs in it.
// QML: Plugins.commands (the plugin commands, bound to window actions in Main.qml),
// Plugins.plugins, onMessageRequested; Plugins.currentTab (set by Main.qml), resultTabs(tabId)
// and the guard (onGuardRequested, answerGuard()) for QueryTab.
class PluginManager : public QObject
{
    Q_OBJECT
    QML_NAMED_ELEMENT(Plugins)
    QML_SINGLETON

    // [{id, name, version, file}] of the loaded plugins.
    Q_PROPERTY(QVariantList plugins READ plugins NOTIFY pluginsChanged FINAL)
    Q_PROPERTY(QStringList commands READ commands NOTIFY pluginsChanged FINAL)
    Q_PROPERTY(QStringList problems READ problems NOTIFY pluginsChanged FINAL)
    // The window's current tab item; a QueryTab answers pluginContext().
    Q_PROPERTY(
        QObject *currentTab READ currentTab WRITE setCurrentTab NOTIFY currentTabChanged FINAL)

public:
    // `store` and `sessions` may be null (no sessions for plugins: tests).
    PluginManager(CommandRegistry *commands, Settings *settings, SessionStore *store,
                  SessionManager *sessions, QObject *parent);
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
    QObject *currentTab() const { return m_currentTab; }
    void setCurrentTab(QObject *tab);

    // A query tab's plugin result tabs: [{title, icon, qml, model}].
    Q_INVOKABLE QVariantList resultTabs(const QString &tabId) const;
    // When the tab runs again or closes.
    Q_INVOKABLE void clearResultTabs(const QString &tabId);
    // The user's answer to guardRequested.
    Q_INVOKABLE void answerGuard(int requestId, bool run);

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
    quint64 runQuery(const plugin::QueryRequest &request);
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
    // Calls `call` from the event loop, unless the plugins have been shut down by then.
    void later(std::function<void()> call);

    CommandRegistry *m_registry;
    Settings *m_settings;
    SessionStore *m_store;
    SessionManager *m_sessions;
    QList<std::function<void()>> m_sessionWatchers;
    QHash<quint64, Connection> m_connections;
    quint64 m_nextConnection = 0;
    std::vector<Loaded> m_loaded;
    QHash<QString, std::function<void()>> m_handlers;
    QStringList m_commandIds;
    QStringList m_problems;
    QPointer<QObject> m_currentTab;
    QHash<quint64, std::shared_ptr<Query>> m_queries;
    quint64 m_nextQuery = 0;
    QHash<QString, QList<Tab>> m_tabs;
    bool m_shutDown = false;
};

} // namespace owl::app
