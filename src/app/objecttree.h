// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QModelIndex>
#include <QObject>
#include <QPointer>
#include <QQmlEngine>

#include <memory>

namespace owl::app {

class ObjectTreeFilter;
class ObjectTreeModel;
class SessionManager;
class SessionStore;
class UiState;

// The sidebar's object tree as the QML singleton `ObjectTree` (roadmap 1.10, decision 176): the
// tree model behind a name filter. Indexes passed in and out are the filtered model's.
class ObjectTree : public QObject
{
    Q_OBJECT
    QML_NAMED_ELEMENT(ObjectTree)
    QML_SINGLETON
    Q_PROPERTY(QAbstractItemModel *model READ model CONSTANT FINAL)
    Q_PROPERTY(QString filter READ filter WRITE setFilter NOTIFY filterChanged FINAL)
    // pg_catalog, information_schema, mysql, sqlite_sequence… (hidden by default).
    Q_PROPERTY(bool showSystem READ showSystem WRITE setShowSystem NOTIFY showSystemChanged FINAL)

public:
    ObjectTree(SessionStore *store, SessionManager *sessions, UiState *uiState,
               QObject *parent = nullptr);
    ~ObjectTree() override;

    static ObjectTree *create(QQmlEngine *qmlEngine, QJSEngine *jsEngine);

    QAbstractItemModel *model() const;
    ObjectTreeModel *sourceModel() const { return m_model.get(); }
    QString filter() const { return m_filter; }
    void setFilter(const QString &filter);
    bool showSystem() const;
    void setShowSystem(bool show);

    // The view expanded / collapsed a row: loads its children and remembers it.
    Q_INVOKABLE void expand(const QModelIndex &index);
    Q_INVOKABLE void collapse(const QModelIndex &index);
    // F5: reloads the row's subtree from the database.
    Q_INVOKABLE void refresh(const QModelIndex &index);
    Q_INVOKABLE void restoreExpansion();
    // The session's row was expanded when the app quit: it reconnects with the sidebar shown.
    Q_INVOKABLE bool isSessionRemembered(const QString &sessionId) const;
    // The view's current row, remembered for the next start.
    Q_INVOKABLE void setCurrent(const QModelIndex &index);
    // The session a row belongs to ("" for folders).
    Q_INVOKABLE QString sessionOf(const QModelIndex &index) const;
    // The catalog path of an object row ([] for folders and sessions), for opening it in a tab.
    Q_INVOKABLE QVariantList pathOf(const QModelIndex &index) const;
    // { nodeType, kind, name, icon, sessionId, path } of a row.
    Q_INVOKABLE QVariantMap nodeInfo(const QModelIndex &index) const;
    Q_INVOKABLE void copyText(const QString &text) const;

signals:
    void filterChanged();
    void showSystemChanged();
    // The view should expand / collapse this row (and make it visible).
    void expandRequested(const QModelIndex &index);
    void collapseRequested(const QModelIndex &index);
    // The row current at quit is loaded again: the view should select it and scroll to it.
    void currentRequested(const QModelIndex &index);

private:
    QModelIndex toSource(const QModelIndex &index) const;

    std::unique_ptr<ObjectTreeModel> m_model;
    std::unique_ptr<ObjectTreeFilter> m_proxy;
    QPointer<UiState> m_uiState;
    QString m_filter;
};

} // namespace owl::app
