// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "owl/core/driver.h"
#include "owl/core/owlcore_export.h"
#include "owl/core/queryjob.h"

#include <QDateTime>
#include <QHash>
#include <QMutex>
#include <QObject>
#include <QPointer>

#include <atomic>
#include <memory>
#include <optional>

class QThread;

namespace owl {

// A statement for the Log panel (driver-api.md §8): sent when it starts (done = false) and again,
// complete, when it ends.
struct LogEvent
{
    quint64 id = 0; // unique in the process
    QDateTime at; // when it started
    QString sql;
    StatementOrigin origin = StatementOrigin::User;
    bool done = false;
    qint64 durationMs = -1; // time in the driver
    qint64 rows = -1; // rows read
    qint64 affected = -1;
    std::optional<DbError> error;
};

// A way to the server other than connecting straight to it: an SSH tunnel (ssh-tunnels.md §3).
// Shared by the connections that use it and released by each when its connection closes.
class IConnectionRoute
{
public:
    virtual ~IConnectionRoute() = default;
    // Called on the connection's thread before the driver connects; blocks until the route is
    // up. Returns the parameters to connect with (127.0.0.1:<local port>, tlsHostName set), or
    // why the route could not be set up. Must be thread-safe: several connections share a route.
    virtual Result<ConnectionParams> route(const ConnectionParams &params) = 0;
    // The driver could not connect through the route: the error to report. A route that knows
    // why (the SSH server could not reach the database) says so instead of the driver's
    // "connection closed".
    virtual DbError routeError(const DbError &driverError) { return driverError; }
};

// One physical connection on its own thread with a FIFO job queue (docs/specs/driver-api.md §6.1,
// decision 042). Lives on the main thread; the driver's blocking calls run on the worker thread.
// The IDriver must outlive the worker.
class OWL_CORE_EXPORT ConnectionWorker : public QObject
{
    Q_OBJECT
    Q_PROPERTY(State state READ state NOTIFY stateChanged FINAL)

public:
    enum class State : quint8 { Disconnected, Connecting, Connected, Closed };
    Q_ENUM(State)

    explicit ConnectionWorker(IDriver *driver, QObject *parent = nullptr);
    // Cancels running work, stops the thread and closes the connection.
    ~ConnectionWorker() override;

    // Connects, then runs `startupStatements` (a session's startup script, already split; logged
    // as Internal). A failing startup statement fails the open. With a `route`, connects through
    // it; the route is held until the connection closes.
    void open(const ConnectionParams &params, const QStringList &startupStatements = {},
              std::shared_ptr<IConnectionRoute> route = {});
    void close();

    // Queues a statement. The job is a child of this worker unless reparented; jobs queued
    // before open() completes run after it (and fail if the connection could not be opened).
    QueryJob *execute(const Statement &statement, const ExecOptions &options = {});

    // Runs `task` on the worker thread, in queue order with statements (a paused job is closed
    // first, as for a statement). The connection is null when it is not open. The task must
    // close the cursors it opens and posts its results back itself (catalog calls, CatalogCache).
    void runTask(std::function<void(IConnection *)> task);

    // Manual transactions (decision 014): kept for the connection and applied again after it
    // reopens. Ending an open transaction first is the caller's business.
    void setAutocommit(bool on);
    bool isAutocommit() const { return m_autocommit; }
    // The connection's transaction as of the last job or task, and the user statements run in
    // it so far.
    TxState txState() const { return m_txState; }
    int txStatements() const { return m_txStatements; }

    State state() const { return m_state; }
    ServerInfo serverInfo() const { return m_serverInfo; }
    DbError lastError() const { return m_lastError; }

signals:
    void stateChanged();
    void opened();
    void openFailed(const owl::DbError &error);
    void closed();
    // Every statement this connection runs — jobs, catalog queries, startup scripts.
    void statementLogged(const owl::LogEvent &event);
    // Notices and warnings the server sent while running a job.
    void noticeLogged(const owl::ServerMessage &message);
    // txState(), txStatements() changed; `error`: setAutocommit() failed on the connection.
    void transactionChanged();
    void autocommitFailed(const QString &error);

private:
    friend class QueryJob;
    class Executor;
    class Observer;

    // From the Observer, delivered on the main thread.
    void logStarted(quint64 id, const QDateTime &at, const Statement &statement);
    void logFinished(quint64 id, qint64 durationMs, qint64 rows, qint64 affected,
                     const std::optional<DbError> &error);

    // From QueryJob (main thread).
    void requestFetch(quint64 jobId, qint64 rows);
    void requestCancel(quint64 jobId);
    void jobDestroyed(quint64 jobId);

    // From the Executor, delivered on the main thread.
    void onOpened(const ServerInfo &info);
    void onOpenFailed(const DbError &error);
    void onClosed();
    void onTransaction(TxState state, int statements);
    void jobStarted(quint64 id);
    void jobColumns(quint64 id, const QList<ColumnInfo> &columns, int resultIndex);
    void jobRows(quint64 id, const RowBatch &batch);
    void jobMessage(quint64 id, const ServerMessage &message);
    void jobResultFinished(quint64 id, int resultIndex, qint64 affectedRows);
    void jobPaused(quint64 id);
    void jobFinished(quint64 id, bool complete);
    void jobFailed(quint64 id, const DbError &error);
    void jobCancelled(quint64 id);

    // Runs fn on the worker thread.
    template<typename Fn>
    void post(Fn &&fn);
    QueryJob *job(quint64 id) const { return m_jobs.value(id); }
    void setState(State state);

    QThread *m_thread;
    Executor *m_executor; // lives on m_thread
    QHash<quint64, QPointer<QueryJob>> m_jobs;
    QHash<quint64, LogEvent> m_running; // logged statements that have not ended
    quint64 m_nextJobId = 1;
    State m_state = State::Disconnected;
    bool m_autocommit = true;
    TxState m_txState = TxState::Idle;
    int m_txStatements = 0;
    ServerInfo m_serverInfo;
    DbError m_lastError;

    // Shared with the worker thread.
    QMutex m_cancelMutex;
    std::shared_ptr<ICancelHandle> m_cancelHandle;
    std::atomic<quint64> m_runningJob{0};
};

} // namespace owl
