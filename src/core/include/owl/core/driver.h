// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "owl/core/catalog.h"
#include "owl/core/connectionform.h"
#include "owl/core/dberror.h"
#include "owl/core/dialect.h"
#include "owl/core/result.h"
#include "owl/core/resultset.h"
#include "owl/core/value.h"

#include <QList>
#include <QString>
#include <QVariantMap>
#include <QtPlugin>

#include <chrono>
#include <memory>
#include <optional>

// Driver plugin interfaces (docs/specs/driver-api.md §3).
//
// Threading contract: an IConnection and the cursors it returns are used from exactly one thread
// (its ConnectionWorker). ICancelHandle::cancel() is the only call allowed from other threads.
// ICatalog (owl/core/catalog.h) belongs to its connection and follows the same rule.

namespace owl {

// Bumped whenever these interfaces change incompatibly. Plugins declare the version they were
// built against in their metadata ("coreApi") and are rejected on mismatch (decision 049).
// 2: IDriver::dialect(), 3: IConnection::catalog(), 4: IDriver::connectionForm() / parseUrl(),
// 5: IDialect::qualifiedName() / browseQuery() / countQuery(),
// 6: IDialect::rowChangeSql() / beginTransactionSql(),
// 7: ColumnDef::enumValues / isSet,
// 8: ColumnInfo::tableId / tableColumnId, ICatalog::resolveColumnOrigins(),
// 9: IConnection::isAutocommit(), IDialect::runsInTransaction(),
// 10: IDialect::tableEditFeatures() / tableChanges(), ColumnDef::onUpdate
// 11: TableChange key / FK / check origins, TableEditFeatures keys / foreignKeys / checks
// 12: DdlPlan::settings, DdlStep::failIfRows, TableEditFeatures::comments,
//     ColumnDef::generatedStored
// 13: TableChange with an unnamed `before` creates the table (decision 216)
// 14: ICatalog::editChoices() (decision 217)
// 15: ICatalog::search(), FoundObject (decision 221)
// 16: ConnectionParams::tlsHostName (decision 229)
// 17-29: the object editors (database-objects.md)
// 30: ICatalog::tables() (decision 279)
inline constexpr int coreApiVersion = 30;

struct SslOptions
{
    enum class Mode : quint8 { Disable, Prefer, Require, VerifyCa, VerifyFull };
    Mode mode = Mode::Prefer;
    QString caFile;
    QString certFile;
    QString keyFile;

    bool operator==(const SslOptions &) const = default;
};

// "disable", "prefer", "require", "verify-ca", "verify-full" (libpq's names; URLs, forms, JSON).
QString sslModeName(SslOptions::Mode mode);
std::optional<SslOptions::Mode> sslModeFromName(QStringView name);

struct ConnectionParams
{
    enum class Transport : quint8 { Tcp, Socket };

    QString driverId;
    Transport transport = Transport::Tcp;
    QString host;
    quint16 port = 0;
    QString socketPath;
    QString user;
    QString password; // resolved from the keychain by the app layer just before open()
    QString database;
    SslOptions ssl;
    // Set when the connection goes through a tunnel (ssh-tunnels.md §3): the driver connects to
    // host:port (127.0.0.1:<local port>), but TLS checks the certificate against this name, the
    // database's real host. Empty: against `host`.
    QString tlsHostName;
    QVariantMap driverOptions; // per-driver extras
    QString applicationName = QStringLiteral("OwlSql");
    std::chrono::seconds connectTimeout{15};

    bool operator==(const ConnectionParams &) const = default;
};

struct ServerInfo
{
    QString product; // "PostgreSQL", "MariaDB", "MySQL", "SQLite"
    QString version; // as reported, e.g. "17.2"
    int versionNumber = 0; // comparable number, e.g. 170002
    // The connection to the server is encrypted (TLS); false for a local file (decision 266).
    bool encrypted = false;
};

enum class Capability : quint8 {
    Schemas,
    MultipleDatabases,
    DatabaseSwitchInSession,
    TransactionalDdl,
    Returning,
    MultipleResultSets,
    ServerSideCancel,
};

class Capabilities
{
public:
    Capabilities() = default;
    Capabilities(std::initializer_list<Capability> list)
    {
        for (const Capability c : list)
            m_bits |= bit(c);
    }
    bool has(Capability c) const { return (m_bits & bit(c)) != 0; }

private:
    static quint64 bit(Capability c) { return quint64{1} << static_cast<int>(c); }
    quint64 m_bits = 0;
};

enum class StatementOrigin : quint8 { User, Internal, Browse }; // for the Log panel

struct Statement
{
    QString sql;
    QList<Value> params; // bound positionally; empty = simple query
    StatementOrigin origin = StatementOrigin::User;
    // What the Log and history get instead of `sql` when it holds a secret (a password,
    // decision 265); "" logs `sql`. Initialized so designated initializers may leave it out
    // (GCC's -Wmissing-field-initializers).
    QString display{}; // NOLINT(readability-redundant-member-init)
};

struct ExecOptions
{
    std::optional<std::chrono::milliseconds> timeout;
    qsizetype fetchChunk = 1000; // rows delivered before a QueryJob pauses
    int previewLimitBytes = 64 * 1024; // large values are truncated to this (§6.3)
    bool readOnly = false;
};

enum class TxState : quint8 { Idle, InTransaction, Failed };

class IResultCursor
{
public:
    virtual ~IResultCursor() = default;
    // Columns of the current result; empty for statements that return no rows.
    virtual QList<ColumnInfo> columns() const = 0;
    // Up to maxRows rows; an empty batch means the current result is exhausted.
    virtual Result<RowBatch> fetch(qsizetype maxRows) = 0;
    virtual bool atEnd() const = 0;
    virtual qint64 affectedRows() const = 0; // -1 when not applicable
    virtual std::optional<Value> lastInsertId() const { return std::nullopt; }
    // Advances to the next result set (e.g. MySQL CALL); false when there is none.
    virtual bool nextResult() { return false; }
    // Discards the rest; may cancel or drain on the server.
    virtual void close() = 0;
};

class ICancelHandle
{
public:
    virtual ~ICancelHandle() = default;
    // Thread-safe: asks the server/library to abort the statement running on the connection.
    virtual Result<void> cancel() = 0;
};

// Sees every statement a connection executes (the Log panel, driver-api.md §8). Called on the
// connection's thread; `id` is unique in the process.
class IStatementObserver
{
public:
    virtual ~IStatementObserver() = default;
    virtual void statementStarted(quint64 id, const Statement &statement) = 0;
    // When the statement's cursor is closed (or it failed). `durationMs` is the time spent in the
    // driver (execute + fetches), not the time a paused cursor waited; `rows` are those fetched.
    // `error` is null on success.
    virtual void statementFinished(quint64 id, qint64 durationMs, qint64 rows, qint64 affected,
                                   const DbError *error)
        = 0;
};

class IConnection
{
public:
    virtual ~IConnection() = default;

    virtual Result<void> open(const ConnectionParams &params) = 0;
    virtual void close() = 0;
    virtual bool isOpen() const = 0;
    virtual bool ping() = 0;
    virtual ServerInfo serverInfo() const = 0;

    // A thread-safe handle; valid for the lifetime of the connection.
    virtual std::shared_ptr<ICancelHandle> cancelHandle() = 0;

    // Runs `statement` through doExecute(), reporting it to the observer if one is set — every
    // caller (jobs, catalog queries, startup scripts) goes through here.
    Result<std::unique_ptr<IResultCursor>> execute(const Statement &statement,
                                                   const ExecOptions &options);
    void setObserver(std::shared_ptr<IStatementObserver> observer)
    {
        m_observer = std::move(observer);
    }

    // Manual transactions (decision 014): off = statements stay in a transaction until COMMIT /
    // ROLLBACK. MySQL switches the server's autocommit; PostgreSQL and SQLite open one with an
    // implicit BEGIN before a statement that runs outside one (IDialect::runsInTransaction()).
    // Applies to this connection only (a new one starts with auto-commit on).
    virtual Result<void> setAutocommit(bool on) = 0;
    virtual bool isAutocommit() const = 0;
    virtual TxState txState() const = 0;

    // Notices/warnings produced since the last call.
    virtual QList<ServerMessage> takeMessages() = 0;

    // Introspection over this connection; valid while the connection object lives.
    virtual ICatalog &catalog() = 0;

protected:
    virtual Result<std::unique_ptr<IResultCursor>> doExecute(const Statement &statement,
                                                             const ExecOptions &options)
        = 0;

private:
    std::shared_ptr<IStatementObserver> m_observer;
};

class IDriver
{
public:
    virtual ~IDriver() = default;
    virtual QString id() const = 0; // "postgres", "mysql", "sqlite"
    virtual QString displayName() const = 0; // "PostgreSQL"
    virtual Capabilities capabilities() const = 0;
    // The engine's SQL knowledge; valid for the driver's lifetime, usable from any thread.
    virtual const IDialect &dialect() const = 0;
    // Fields of the connection dialog (connectionform.h, decision 166).
    virtual ConnectionFormSchema connectionForm() const = 0;
    // A connection URL or string this driver understands ("postgresql://…", "host=… dbname=…",
    // "mysql://…", a SQLite file path) as ConnectionParams, including a password if the URL has
    // one. Unsupported when the text is not for this driver.
    virtual Result<ConnectionParams> parseUrl(const QString &url) const = 0;
    virtual std::unique_ptr<IConnection> createConnection() const = 0;
};

} // namespace owl

#define OWL_DRIVER_IID "org.owlsql.Driver/1"
Q_DECLARE_INTERFACE(owl::IDriver, OWL_DRIVER_IID)
