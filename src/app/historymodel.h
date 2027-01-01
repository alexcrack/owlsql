// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "historystore.h"
#include "owl/core/connectionworker.h"

#include <QAbstractListModel>
#include <QPointer>
#include <QTimer>
#include <QtQmlIntegration/qqmlintegration.h>

class QJSEngine;
class QQmlEngine;

namespace owl::app {

class SessionManager;
class Settings;

// The History panel (app-store.md §4, decisions 037, 199): records every statement the user ran
// (origin User, once it ended) in history.db — except on prod sessions with history.skipProd —
// prunes entries older than history.retentionDays at startup and daily, and lists the newest
// matches of the search. Main thread only.
class HistoryModel : public QAbstractListModel
{
    Q_OBJECT
    QML_NAMED_ELEMENT(History)
    QML_SINGLETON
    Q_PROPERTY(bool available READ isAvailable CONSTANT FINAL)
    Q_PROPERTY(int count READ rowCount NOTIFY countChanged FINAL)
    // Words the SQL contains (prefix match).
    Q_PROPERTY(QString search READ search WRITE setSearch NOTIFY filterChanged FINAL)
    // Empty: all sessions.
    Q_PROPERTY(QString sessionId READ sessionId WRITE setSessionId NOTIFY filterChanged FINAL)
    Q_PROPERTY(bool errorsOnly READ errorsOnly WRITE setErrorsOnly NOTIFY filterChanged FINAL)

public:
    enum Role : quint16 {
        IdRole = Qt::UserRole + 1,
        TimeRole, // "14:03:12" today, "2026-12-01 14:03" before
        AtRole,
        SessionIdRole,
        SessionNameRole,
        DatabaseRole,
        SqlRole,
        SqlLineRole,
        StatusRole, // "ok", "error", "cancelled"
        ErrorRole,
        DurationRole, // ms, -1 unknown
        RowsRole, // -1 unknown
        RunCountRole,
        SourceRole, // a feature plugin's name; "": the user
    };
    Q_ENUM(Role)

    static constexpr int maxShown = 500;

    // `store` may be closed (no history); `sessions` and `settings` may be null in tests.
    HistoryModel(HistoryStore *store, SessionManager *sessions, Settings *settings,
                 QObject *parent = nullptr);

    static HistoryModel *create(QQmlEngine *qmlEngine, QJSEngine *jsEngine);

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    bool isAvailable() const { return m_store && m_store->isOpen(); }
    QString search() const { return m_search; }
    void setSearch(const QString &search);
    QString sessionId() const { return m_sessionId; }
    void setSessionId(const QString &sessionId);
    bool errorsOnly() const { return m_errorsOnly; }
    void setErrorsOnly(bool only);

    // A statement from the Log's feed; recorded when it is the user's and has ended.
    void logStatement(const QString &sessionId, const QString &connection, const LogEvent &event);

    Q_INVOKABLE void reload();
    Q_INVOKABLE void remove(int row);
    Q_INVOKABLE void clear();
    Q_INVOKABLE void copySql(int row) const;
    // { sessionId, sql } of a row.
    Q_INVOKABLE QVariantMap entry(int row) const;

signals:
    void countChanged();
    void filterChanged();

private:
    void prune();

    QPointer<HistoryStore> m_store;
    QPointer<SessionManager> m_sessions;
    QPointer<Settings> m_settings;
    QList<HistoryStore::Entry> m_entries;
    QString m_search;
    QString m_sessionId;
    bool m_errorsOnly = false;
    QTimer m_reload; // coalesces the writer's change notifications
    QTimer m_daily;
};

} // namespace owl::app
