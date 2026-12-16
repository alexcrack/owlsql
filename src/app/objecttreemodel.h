// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "owl/core/catalogcache.h"
#include "sessioninfo.h"

#include <QAbstractItemModel>
#include <QHash>
#include <QPointer>
#include <QSet>

#include <memory>
#include <vector>

namespace owl::app {

class SessionManager;
class SessionStore;
class UiState;

// The sidebar's object tree (decision 010, roadmap 1.10): session folders and saved sessions at the
// top, then each open session's catalog — databases, schemas, groups, objects — loaded lazily from
// its CatalogCache (decision 162). Expanding a session opens it; expanding an object loads its
// children; placeholder rows show "Loading…" and errors. The set of expanded nodes is remembered
// (UiState "objectTree.expanded") and re-applied whenever their rows appear: after loading,
// refreshing, DDL invalidation or a restart (decision 176).
class ObjectTreeModel : public QAbstractItemModel
{
    Q_OBJECT

public:
    enum Role : quint16 {
        NodeTypeRole = Qt::UserRole + 1, // "folder" | "session" | "object" | "message"
        NameRole,
        IconRole,
        KindRole, // catalog kind (table, view, …) for objects
        BadgeRole, // short text on the right: "~52k", "int4", "current"
        TooltipRole,
        SystemRole,
        LevelRole, // sessions: "dev" | "staging" | "prod"
        TagRole, // sessions: color tag
        StateRole, // sessions: "" | "connecting" | "needsPassword" | "connected" | "failed"
        ErrorRole, // message rows: true for errors
        LoadingRole, // message rows: true while loading
        SessionIdRole,
        KeyRole, // stable identity, used for the remembered expansion
    };

    ObjectTreeModel(SessionStore *store, SessionManager *sessions, UiState *uiState,
                    QObject *parent = nullptr);
    ~ObjectTreeModel() override;

    QModelIndex index(int row, int column, const QModelIndex &parent = {}) const override;
    QModelIndex parent(const QModelIndex &child) const override;
    int rowCount(const QModelIndex &parent = {}) const override;
    int columnCount(const QModelIndex &parent = {}) const override;
    bool hasChildren(const QModelIndex &parent = {}) const override;
    // Unloaded nodes "can fetch more" so that proxies still show their expand arrow; the loading
    // itself starts in expand(), which the view calls.
    bool canFetchMore(const QModelIndex &parent) const override;
    void fetchMore(const QModelIndex &parent) override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    // The view expanded / collapsed a node.
    void expand(const QModelIndex &index);
    void collapse(const QModelIndex &index);
    // Reloads a node (F5): drops its cached subtree and loads it again if expanded.
    void refresh(const QModelIndex &index);
    bool isRemembered(const QModelIndex &index) const;
    // Asks the view to expand every remembered node that is loaded (a new view, a cleared
    // filter), and to select the remembered current row once it is there.
    void restoreExpansion();
    // The session's row was expanded when the app quit (or is now).
    bool isSessionRemembered(const QString &sessionId) const;
    // The view's current row: remembered (UiState "objectTree.current") for the next start.
    void setCurrent(const QModelIndex &index);

    // The catalog path of an object row, and its session.
    ObjectPath pathOf(const QModelIndex &index) const;
    QString sessionOf(const QModelIndex &index) const;

signals:
    // A node whose rows just appeared was expanded before: the view should expand it again.
    void expandRequested(const QModelIndex &index);
    void collapseRequested(const QModelIndex &index);
    // The row that was current when the app quit is there again: the view should select it.
    void currentRequested(const QModelIndex &index);

private:
    struct Node;

    QVariant rawData(const QModelIndex &index, int role) const;
    Node *nodeOf(const QModelIndex &index) const;
    QModelIndex indexOf(const Node *node) const;
    Node *sessionNode(const QString &sessionId) const;
    Node *findObject(const QString &sessionId, const ObjectPath &path) const;
    CatalogCache *cacheFor(const QString &sessionId, const ObjectPath &path);

    void rebuildTop(); // folders and sessions from the store
    void currentDatabaseChanged(const QString &sessionId); // the badge moves
    void sessionStateChanged(const QString &sessionId);
    void load(Node *node);
    void fill(Node *node, const QList<ObjectNode> &children);
    void showMessage(Node *node, const QString &text, bool error, bool loading);
    void clearChildren(Node *node);
    bool isExpanded(const Node *node) const;
    void remember(const Node *node, bool expanded);
    void requestExpansions(Node *parent);
    void requestCurrent(const Node *parent);
    void watch(CatalogCache *cache, const QString &sessionId);
    void cacheLoaded(CatalogCache *cache, CatalogCache::What what, const ObjectPath &path);
    void cacheFailed(CatalogCache *cache, CatalogCache::What what, const ObjectPath &path,
                     const DbError &error);
    void cacheInvalidated(CatalogCache *cache, const ObjectPath &path);

    SessionStore *m_store;
    SessionManager *m_sessions;
    QPointer<UiState> m_uiState;
    std::unique_ptr<Node> m_root;
    QSet<QString> m_expanded; // keys of sessions and objects the user expanded
    QSet<QString> m_collapsedFolders; // folder ids
    QString m_pendingCurrent; // key of the remembered current row, until it is shown
    QHash<CatalogCache *, QString> m_caches; // watched caches → their session
};

} // namespace owl::app
