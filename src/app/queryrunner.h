// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "owl/core/connectionworker.h"
#include "owl/core/queryjob.h"
#include "resultmodel.h"
#include "sessioninfo.h"

#include <QDateTime>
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
    // The database the tab's connection opens (empty: the session's). Changing it closes the
    // tab's connection (rolling back what it left open); the next run opens one on it.
    Q_PROPERTY(QString database READ database WRITE setDatabase NOTIFY databaseChanged FINAL)
    // The session's databases for the tab's picker (loadDatabases()); empty when the engine has
    // one database per connection file (SQLite).
    Q_PROPERTY(QStringList databases READ databases NOTIFY databasesChanged FINAL)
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
    // Editing results (specs/data-grid.md §5.1 rule 2): staged changes being applied, and why
    // the last Apply failed.
    Q_PROPERTY(bool applying READ isApplying NOTIFY applyStateChanged FINAL)
    Q_PROPERTY(QString applyError READ applyError NOTIFY applyStateChanged FINAL)
    // Transactions (decision 014): auto-commit on, or statements stay in a transaction on the
    // tab's connection until commit() / rollback(). Kept when the connection reopens.
    Q_PROPERTY(bool autocommit READ autocommit WRITE setAutocommit NOTIFY transactionChanged FINAL)
    // "idle", "open" or "failed" (PostgreSQL: an error inside the transaction; only ROLLBACK
    // works), the user statements run in it, and when the last one ended.
    Q_PROPERTY(QString txState READ txState NOTIFY transactionChanged FINAL)
    Q_PROPERTY(int txStatements READ txStatements NOTIFY transactionChanged FINAL)
    Q_PROPERTY(QDateTime txActivity READ txActivity NOTIFY transactionChanged FINAL)
    // Staged changes in all of this run's results (a new run drops them).
    Q_PROPERTY(int changeCount READ changeCount NOTIFY changesChanged FINAL)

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
    QStringList databases() const { return m_databases; }
    // The database the object tree made current (SessionManager::currentDatabase()): taken
    // unless it would cut off a run, an Apply, staged changes or a transaction left open on the
    // tab's connection (checked there first).
    Q_INVOKABLE void followDatabase(const QString &database);
    // Lists the session's databases from the catalog (cached, or loaded), then databasesChanged.
    Q_INVOKABLE void loadDatabases();
    // The database statements run in: database, else the session's.
    Q_INVOKABLE QString databaseName() const;
    bool isRunning() const { return m_running; }
    bool hasMore() const;
    bool stopOnError() const { return m_stopOnError; }
    void setStopOnError(bool stop);
    QVariantList results() const;
    int lastResult() const;
    bool isApplying() const { return m_applying; }
    bool autocommit() const { return m_autocommit; }
    void setAutocommit(bool on);
    QString txState() const;
    int txStatements() const { return m_txStatements; }
    QDateTime txActivity() const { return m_txActivity; }
    QString applyError() const { return m_applyError; }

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
    // The same for any session's dialect and level (feature plugins' own connections).
    static QVariantMap review(const IDialect *dialect, SafetyLevel level,
                              const QVariantList &statements);
    Q_INVOKABLE QVariantMap review(const QVariantList &statements) const;

    // [{ sql, start, params? }] from EditorController::statementsFor() (and bind()). Ignored
    // while running.
    Q_INVOKABLE void run(const QVariantList &statements);

    // Feature plugins (specs/plugins.md §3.2): the runner of a query tab, by its tab id; the
    // tab's connection (opened for the tab if the session is connected, else null) and the
    // session's options for a statement.
    static QueryRunner *forTab(const QString &tabId);
    ConnectionWorker *pluginWorker() { return tabWorker(true); }
    ExecOptions execOptions() const;
    Q_INVOKABLE void cancel();
    Q_INVOKABLE void fetchMore();
    // Reads the rest of the paused result (Export of rows that can't be read again).
    Q_INVOKABLE void fetchAll();
    // What Export reads for entry `index` (specs/export-import.md §3.2): { sql, params (as bind()
    // gives them), database, rerun (it only reads and the tab is outside a transaction: run it
    // again), reason (why not), complete (the grid has every row, or can fetch them: the
    // paused last result) }. Empty for an entry without rows.
    Q_INVOKABLE QVariantMap exportSource(int index) const;
    // Closes the tab's connection (the tab is closing).
    Q_INVOKABLE void release();

    int changeCount() const;
    // The statements Apply runs for entry `index`, in order (Preview SQL).
    Q_INVOKABLE QStringList changeSql(int index) const;
    // Runs entry `index`'s staged changes on the tab's connection, in one transaction (or the
    // one the user opened; decision 102). The rows stay as edited (the query is not run again);
    // on the first error everything rolls back and the failing row shows the error. Rows not
    // fetched yet are dropped first: the connection can't keep a result open meanwhile.
    Q_INVOKABLE void apply(int index);
    // Ends the tab's open transaction (not while a run or an Apply is going on); a failure comes
    // back as transactionFailed.
    Q_INVOKABLE void commit();
    Q_INVOKABLE void rollback();
    Q_INVOKABLE void discardChanges(int index);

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
    void databasesChanged();
    void runningChanged();
    void stopOnErrorChanged();
    void resultsChanged();
    // A run is over (all done, stopped at an error, or cancelled).
    void finished();
    void applyStateChanged();
    void transactionChanged();
    void transactionFailed(const QString &error);
    void changesChanged();
    void applied(int index, int statements);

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
    // After a result's columns arrived: the names of its base tables (PostgreSQL), their
    // definitions, then which cells can be edited.
    void prepareEditing(int index);
    void loadEditTables(int index, const QList<ColumnInfo> &columns);
    void applyFinished(int failedStatement, const QString &error);
    // The tab's connection (opened when `create`), followed for its transaction.
    ConnectionWorker *tabWorker(bool create);
    void workerTransactionChanged();
    void endTransaction(const QString &sql);

    QPointer<SessionManager> m_sessions;
    QString m_sessionId;
    QString m_tabId;
    QString m_database;
    QStringList m_databases;
    QMetaObject::Connection m_databasesConnection;
    bool m_running = false;
    bool m_stopOnError = true;
    std::vector<Entry> m_entries;
    int m_next = 0; // the next entry to run
    QPointer<QueryJob> m_job; // the running one, or the last one while paused
    quint64 m_generation = 0; // the run: answers for an earlier one are dropped
    bool m_applying = false;
    bool m_autocommit = true;
    QPointer<ConnectionWorker> m_txWorker;
    TxState m_txState = TxState::Idle;
    int m_txStatements = 0;
    QDateTime m_txActivity;
    QString m_applyError;
    QPointer<ResultModel> m_applyModel;
    QList<int> m_applyRows; // model row of each applied statement
};

} // namespace owl::app
