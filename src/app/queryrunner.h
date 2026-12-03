// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "owl/core/queryjob.h"
#include "resultmodel.h"

#include <QObject>
#include <QPointer>
#include <QQmlEngine>

#include <memory>

namespace owl::app {

class Session;
class SessionManager;

// Runs a query tab's statements one after another on the tab's own connection
// (Session::workerForTab, decision 043) — specs/sql-editor.md §3. The grid shows the last
// statement that returned rows; its rows beyond the first chunk stay on the server until
// fetchMore(). Every statement gets an entry in `results`.
//   QueryRunner { sessionId: tab.sessionId; tabId: tab.bufferId }
//   runner.run(editor.statementsFor("all"))
class QueryRunner : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QString sessionId READ sessionId WRITE setSessionId NOTIFY sessionIdChanged FINAL)
    Q_PROPERTY(QString tabId READ tabId WRITE setTabId NOTIFY tabIdChanged FINAL)
    // The database the tab's connection opens (empty: the session's); applies from its next
    // connection.
    Q_PROPERTY(QString database READ database WRITE setDatabase NOTIFY databaseChanged FINAL)
    Q_PROPERTY(owl::app::ResultModel *model READ model CONSTANT FINAL)
    Q_PROPERTY(bool running READ isRunning NOTIFY runningChanged FINAL)
    Q_PROPERTY(bool hasMore READ hasMore NOTIFY resultsChanged FINAL)
    Q_PROPERTY(
        bool stopOnError READ stopOnError WRITE setStopOnError NOTIFY stopOnErrorChanged FINAL)
    // [{ sql, start, state ("queued", "running", "done", "failed", "cancelled", "skipped"),
    //    rows, affected (-1 = none), hasRows, ms, error, errorPosition (in the document, -1) }]
    Q_PROPERTY(QVariantList results READ results NOTIFY resultsChanged FINAL)
    // The entry whose rows the grid shows, -1 = none.
    Q_PROPERTY(int shownResult READ shownResult NOTIFY resultsChanged FINAL)

public:
    explicit QueryRunner(QObject *parent = nullptr);
    // For tests: a manager other than the application's.
    explicit QueryRunner(SessionManager *sessions, QObject *parent = nullptr);
    ~QueryRunner() override;

    QString sessionId() const { return m_sessionId; }
    void setSessionId(const QString &id);
    QString tabId() const { return m_tabId; }
    void setTabId(const QString &id);
    QString database() const { return m_database; }
    void setDatabase(const QString &database);
    ResultModel *model() const { return m_model.get(); }
    bool isRunning() const { return m_running; }
    bool hasMore() const;
    bool stopOnError() const { return m_stopOnError; }
    void setStopOnError(bool stop);
    QVariantList results() const;
    int shownResult() const { return m_shown; }

    // [{ sql, start }] from EditorController::statementsFor(). Ignored while running.
    Q_INVOKABLE void run(const QVariantList &statements);
    Q_INVOKABLE void cancel();
    Q_INVOKABLE void fetchMore();
    // Closes the tab's connection (the tab is closing).
    Q_INVOKABLE void release();

signals:
    void sessionIdChanged();
    void tabIdChanged();
    void databaseChanged();
    void runningChanged();
    void stopOnErrorChanged();
    void resultsChanged();
    // A run is over (all done, stopped at an error, or cancelled).
    void finished();

private:
    struct Entry
    {
        QString sql;
        int start = 0;
        QString state = QStringLiteral("queued");
        qint64 rows = 0;
        qint64 affected = -1;
        bool hasRows = false;
        qint64 ms = 0;
        QString error;
        int errorPosition = -1;
    };

    Session *session() const;
    void runNext();
    void stop(const QString &remainingState);
    void setRunning(bool running);

    QPointer<SessionManager> m_sessions;
    std::unique_ptr<ResultModel> m_model;
    QString m_sessionId;
    QString m_tabId;
    QString m_database;
    bool m_running = false;
    bool m_stopOnError = true;
    QList<Entry> m_entries;
    int m_next = 0; // the next entry to run
    int m_shown = -1;
    QPointer<QueryJob> m_job; // the running one, or the shown one while paused
};

} // namespace owl::app
