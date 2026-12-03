// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "owl/core/queryjob.h"
#include "resultmodel.h"

#include <QModelIndexList>
#include <QObject>
#include <QPointer>
#include <QQmlEngine>

#include <vector>

namespace owl::app {

class Session;
class SessionManager;

// Runs a query tab's statements one after another on the tab's own connection
// (Session::workerForTab, decision 043) — specs/sql-editor.md §3. Every statement that returns
// rows gets its own ResultModel (a result tab); rows past the first chunk stay on the server
// until fetchMore(), which only the run's last statement keeps open. Before a run, the tab asks
// for placeholder values (placeholders() / bind(), driver-api.md §6.4) and has risky statements
// confirmed (review(), §9).
//   QueryRunner { sessionId: tab.sessionId; tabId: tab.bufferId }
//   runner.run(editor.statements("all"))
class QueryRunner : public QObject
{
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QString sessionId READ sessionId WRITE setSessionId NOTIFY sessionIdChanged FINAL)
    Q_PROPERTY(QString tabId READ tabId WRITE setTabId NOTIFY tabIdChanged FINAL)
    // The database the tab's connection opens (empty: the session's); applies from its next
    // connection.
    Q_PROPERTY(QString database READ database WRITE setDatabase NOTIFY databaseChanged FINAL)
    Q_PROPERTY(bool running READ isRunning NOTIFY runningChanged FINAL)
    Q_PROPERTY(bool hasMore READ hasMore NOTIFY resultsChanged FINAL)
    Q_PROPERTY(
        bool stopOnError READ stopOnError WRITE setStopOnError NOTIFY stopOnErrorChanged FINAL)
    // [{ sql, start, state ("queued", "running", "done", "failed", "cancelled", "skipped"),
    //    rows, complete (all rows read), affected (-1 = none), hasRows, ms, error,
    //    errorPosition (in the document, -1), messages: [{ severity, text }] }]
    Q_PROPERTY(QVariantList results READ results NOTIFY resultsChanged FINAL)
    // The last entry with rows, -1 = none.
    Q_PROPERTY(int lastResult READ lastResult NOTIFY resultsChanged FINAL)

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
    bool isRunning() const { return m_running; }
    bool hasMore() const;
    bool stopOnError() const { return m_stopOnError; }
    void setStopOnError(bool stop);
    QVariantList results() const;
    int lastResult() const;

    // The rows of entry `index`; null when it has none. Owned by the runner until the next run.
    Q_INVOKABLE owl::app::ResultModel *resultModel(int index) const;

    // The values a run needs, one per distinct placeholder: [{ key, label }]. Named and numbered
    // placeholders share a value across the run's statements; each bare `?` is its own.
    Q_INVOKABLE QVariantList placeholders(const QVariantList &statements) const;
    // The statements with "params" filled in from { key: { value, isNull } }, in the order the
    // engine binds them.
    Q_INVOKABLE QVariantList bind(const QVariantList &statements, const QVariantMap &values) const;
    // What needs confirming (§9): { level, confirm, blocked, items: [{ index, sql, start,
    // kind ("write", "ddl", "unbounded") }] }. Prod confirms writes and DDL and blocks unbounded
    // writes unless overridden; other levels confirm unbounded writes only.
    Q_INVOKABLE QVariantMap review(const QVariantList &statements) const;

    // [{ sql, start, params? }] from EditorController::statementsFor() (and bind()). Ignored
    // while running.
    Q_INVOKABLE void run(const QVariantList &statements);
    Q_INVOKABLE void cancel();
    Q_INVOKABLE void fetchMore();
    // Closes the tab's connection (the tab is closing).
    Q_INVOKABLE void release();

    // Copy as… (data-grid.md §8) for one of this run's results; INSERT names the result's table
    // when every column comes from the same one.
    Q_INVOKABLE bool copyAs(owl::app::ResultModel *model, const QModelIndexList &indexes,
                            const QString &format) const;
    QString formatAs(ResultModel *model, const QModelIndexList &indexes,
                     const QString &format) const;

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
        QList<Value> params;
        QString state = QStringLiteral("queued");
        qint64 rows = 0;
        bool complete = false;
        qint64 affected = -1;
        qint64 ms = 0;
        QString error;
        int errorPosition = -1;
        QVariantList messages;
        int currentResult = 0;
        ResultModel *model = nullptr; // owned by the runner
    };

    Session *session() const;
    const IDialect *dialect() const;
    void runNext();
    void stop(const QString &remainingState);
    void setRunning(bool running);
    void clearEntries();

    QPointer<SessionManager> m_sessions;
    QString m_sessionId;
    QString m_tabId;
    QString m_database;
    bool m_running = false;
    bool m_stopOnError = true;
    std::vector<Entry> m_entries;
    int m_next = 0; // the next entry to run
    QPointer<QueryJob> m_job; // the running one, or the last one while paused
};

} // namespace owl::app
