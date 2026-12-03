// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "owl/core/connectionworker.h"

#include <QAbstractListModel>
#include <QDateTime>
#include <QHash>
#include <QPointer>
#include <QtQmlIntegration/qqmlintegration.h>

#include <deque>

class QJSEngine;
class QQmlEngine;

namespace owl::app {

class SessionManager;

// The Log panel (driver-api.md §8, decision 053): every statement any connection of an open
// session sends — the user's, table browsing, catalog queries, startup scripts — and the notices
// the server returns, newest last. A statement appears when it starts and is updated when it
// ends. Keeps the last `capacity` entries in memory; nothing is written to disk (that is history,
// roadmap 1.13b). The filter properties narrow what the view shows. Main thread only.
class LogModel : public QAbstractListModel
{
    Q_OBJECT
    QML_NAMED_ELEMENT(Log)
    QML_SINGLETON
    Q_PROPERTY(int count READ rowCount NOTIFY countChanged FINAL)
    Q_PROPERTY(int total READ total NOTIFY countChanged FINAL)
    Q_PROPERTY(int capacity READ capacity WRITE setCapacity NOTIFY capacityChanged FINAL)
    Q_PROPERTY(bool showUser READ showUser WRITE setShowUser NOTIFY filterChanged FINAL)
    Q_PROPERTY(bool showBrowse READ showBrowse WRITE setShowBrowse NOTIFY filterChanged FINAL)
    Q_PROPERTY(bool showInternal READ showInternal WRITE setShowInternal NOTIFY filterChanged FINAL)
    Q_PROPERTY(bool showNotices READ showNotices WRITE setShowNotices NOTIFY filterChanged FINAL)
    Q_PROPERTY(bool errorsOnly READ errorsOnly WRITE setErrorsOnly NOTIFY filterChanged FINAL)
    // Case-insensitive text in the SQL, the error or the session name.
    Q_PROPERTY(QString search READ search WRITE setSearch NOTIFY filterChanged FINAL)

public:
    enum Role : quint16 {
        TimeRole = Qt::UserRole + 1, // "14:03:12.345"
        AtRole,
        SessionIdRole,
        SessionNameRole,
        ConnectionRole, // "main", "db:<database>", "tab:<tab id>"
        KindRole, // "user", "browse", "internal", "notice"
        SqlRole, // the full statement (notices: the message)
        SqlLineRole, // one line, shortened
        StatusRole, // "running", "ok", "error", "cancelled"; notices: "notice", "warning"
        DurationRole, // ms, -1 while running
        RowsRole, // rows read, -1 while running
        AffectedRole, // -1 when not applicable
        ErrorRole,
    };
    Q_ENUM(Role)

    static constexpr int defaultCapacity = 5000;

    // Logs the statements of `sessions` (may be null: only log() adds entries).
    explicit LogModel(SessionManager *sessions, QObject *parent = nullptr);

    static LogModel *create(QQmlEngine *qmlEngine, QJSEngine *jsEngine);

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    int total() const { return static_cast<int>(m_entries.size()); }
    int capacity() const { return m_capacity; }
    void setCapacity(int capacity);
    bool showUser() const { return m_showUser; }
    void setShowUser(bool show);
    bool showBrowse() const { return m_showBrowse; }
    void setShowBrowse(bool show);
    bool showInternal() const { return m_showInternal; }
    void setShowInternal(bool show);
    bool showNotices() const { return m_showNotices; }
    void setShowNotices(bool show);
    bool errorsOnly() const { return m_errorsOnly; }
    void setErrorsOnly(bool only);
    QString search() const { return m_search; }
    void setSearch(const QString &search);

    void logStatement(const QString &sessionId, const QString &connection, const LogEvent &event);
    void logNotice(const QString &sessionId, const QString &connection,
                   const ServerMessage &message);

    Q_INVOKABLE void clear();
    // The SQL of a shown row to the clipboard.
    Q_INVOKABLE void copySql(int row) const;
    // { sessionId, sql } of a shown row, for "Open in query tab".
    Q_INVOKABLE QVariantMap entry(int row) const;

signals:
    void countChanged();
    void capacityChanged();
    void filterChanged();

private:
    enum class Kind : quint8 { User, Browse, Internal, Notice };

    struct Entry
    {
        quint64 statementId = 0; // 0 for notices
        QDateTime at;
        QString sessionId;
        QString sessionName;
        QString connection;
        Kind kind = Kind::User;
        QString sql;
        bool done = false;
        qint64 durationMs = -1;
        qint64 rows = -1;
        qint64 affected = -1;
        QString error;
        bool cancelled = false;
        bool warning = false; // notices
    };

    const Entry &entryAt(int row) const;
    bool matches(const Entry &e) const;
    void append(Entry entry);
    void updated(qint64 seq);
    void trim();
    void refilter();
    void setFilter(bool &member, bool value);
    QString sessionName(const QString &sessionId);

    QPointer<SessionManager> m_sessions;
    std::deque<Entry> m_entries;
    qint64 m_firstSeq = 0; // sequence number of m_entries.front()
    QHash<quint64, qint64> m_statements; // statement id -> sequence number
    QList<qint64> m_visible; // sequence numbers of the shown entries, ascending
    QHash<QString, QString> m_sessionNames;
    int m_capacity = defaultCapacity;
    bool m_showUser = true;
    bool m_showBrowse = true;
    bool m_showInternal = true;
    bool m_showNotices = true;
    bool m_errorsOnly = false;
    QString m_search;
};

} // namespace owl::app
