// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "owl/core/catalogcache.h"
#include "owl/core/connectionworker.h"
#include "sessioninfo.h"
#include "sshtunnel.h"

#include <QHash>
#include <QObject>
#include <QPointer>

#include <map>
#include <memory>

namespace owl::app {

class SecretStore;

// A saved session while it is open (driver-api.md §6.1, decision 043): the `meta` connection
// with its catalog, plus — for engines that cannot switch databases in a session (PostgreSQL) —
// one connection and catalog per further database the user browses. Every physical connection
// runs the session's startup script. Main thread only.
//
//   Disconnected → (NeedsPassword →)* Connecting → Connected
//                                                ↘ Failed
//                                                ↘ NeedsHostKey → (trusted) Connecting
// NeedsPassword is entered once per secret asked for: the SSH password or key passphrase,
// then the database password (secretsToResolve()).
class Session : public QObject
{
    Q_OBJECT
    Q_PROPERTY(State state READ state NOTIFY stateChanged FINAL)

public:
    enum class State : quint8 {
        Disconnected,
        NeedsPassword,
        Connecting,
        Connected,
        Failed,
        NeedsHostKey, // the SSH server's key is not known: trustHostKey() or disconnect
    };
    Q_ENUM(State)

    // `driver` and `secrets` must outlive the session.
    Session(SessionInfo info, IDriver *driver, SecretStore *secrets, QObject *parent = nullptr);
    ~Session() override;

    const SessionInfo &info() const { return m_info; }
    IDriver *driver() const { return m_driver; }
    State state() const { return m_state; }
    DbError lastError() const { return m_lastError; }
    ServerInfo serverInfo() const;

    // Gets the secrets as the session's secret modes say (keychain / ask / none) and opens the
    // meta connection. In NeedsPassword, call providePassword() for askingFor().
    void connectToServer();
    // The secret asked for in NeedsPassword (secret::Password, SshPassword, SshKeyPassphrase).
    QLatin1StringView askingFor() const { return m_asking; }
    // `remember`: also store it in the keychain (its mode becomes "keychain"; the caller saves
    // info() — infoChanged() tells it to).
    void providePassword(const QString &password, bool remember = false);
    // In NeedsHostKey: the key to trust, and trusting it (OwlSql's known_hosts), which connects.
    std::optional<SshHostKey> unknownHostKey() const { return m_unknownHostKey; }
    void trustHostKey();
    void disconnectFromServer();

    ConnectionWorker *metaWorker() const { return m_meta.get(); }
    CatalogCache *catalog() const { return m_metaCatalog.get(); }
    // The catalog that can browse `database`: the meta one, or (PostgreSQL) one on its own
    // connection, opened on first use. Null while not connected.
    CatalogCache *catalogFor(const QString &database);
    ConnectionWorker *workerFor(const QString &database);
    // The connection a query tab runs its statements on (decision 043): its own, opened on first
    // use, on `database` (empty: the session's) — or the database's shared one with the
    // "single connection" option. Null while not connected.
    ConnectionWorker *workerForTab(const QString &tabId, const QString &database = {});
    // Closes a query tab's connection (rolling back what it left open).
    void releaseTab(const QString &tabId);
    // Connections with a transaction open (disconnecting rolls them back).
    int openTransactions() const;
    // The tab's own connection if it has one open (never opens one).
    ConnectionWorker *tabWorker(const QString &tabId) const;
    // True when `database` gets its own connection (see class comment).
    bool usesDatabaseConnections() const;

    // The session's startup script, split into statements by the driver's dialect.
    QStringList startupStatements() const;
    // Statement defaults from the session options (read-only, fetch size).
    ExecOptions defaultExecOptions() const;
    // options.visibleDatabases is empty or lists it.
    bool isDatabaseVisible(const QString &database) const;

    // OwlSql's known_hosts file for SSH tunnels (ssh-tunnels.md §4).
    void setSshKnownHostsFile(const QString &file) { m_knownHostsFile = file; }
    // True when the session connects through an SSH tunnel (ssh set, TCP transport).
    static bool usesTunnel(const SessionInfo &info);
    // The secret the SSH login needs (SshPassword, SshKeyPassphrase), or none for the agent.
    static QLatin1StringView sshSecret(const SshOptions &ssh);
    // The same for a session, none when it doesn't use a tunnel.
    static QLatin1StringView sshSecretOf(const SessionInfo &info);
    // The tunnel for `info` (usesTunnel() must be true); secrets are filled in by the caller.
    static SshTunnelConfig tunnelConfig(const SessionInfo &info, const IDriver &driver,
                                        const QString &knownHostsFile);

signals:
    void stateChanged();
    void passwordRequired(); // state NeedsPassword, for askingFor()
    void hostKeyUnknown(); // state NeedsHostKey
    void connected();
    void failed(const owl::DbError &error);
    void disconnected();
    // A statement or notice on one of the session's connections (driver-api.md §8);
    // `connection`: "main", "db:<database>" or "tab:<tab id>".
    void statementLogged(const owl::LogEvent &event, const QString &connection);
    void noticeLogged(const owl::ServerMessage &message, const QString &connection);
    void infoChanged(); // the session now stores its password in the keychain: save info()

private:
    struct Database
    {
        std::unique_ptr<ConnectionWorker> worker;
        std::unique_ptr<CatalogCache> catalog;
    };

    void setState(State state);
    void openMeta();
    void watch(ConnectionWorker *worker, const QString &connection);
    ConnectionParams paramsFor(const QString &database) const;
    QList<QLatin1StringView> secretsToResolve() const;
    void resolveNextSecret();
    // Opens `worker` through the session's tunnel, if it has one.
    void openWorker(ConnectionWorker *worker, const QString &database);

    SessionInfo m_info;
    IDriver *m_driver;
    QPointer<SecretStore> m_secrets;
    State m_state = State::Disconnected;
    DbError m_lastError;
    // Secrets given or read for this connect, kept for further connections while open.
    QHash<QString, QString> m_secretValues;
    QList<QLatin1StringView> m_pending; // still to resolve
    QLatin1StringView m_asking;
    std::optional<SshHostKey> m_unknownHostKey;
    std::unique_ptr<ConnectionWorker> m_meta;
    std::unique_ptr<CatalogCache> m_metaCatalog;
    std::map<QString, Database> m_databases;
    std::map<QString, std::unique_ptr<ConnectionWorker>> m_tabs;
    quint64 m_attempt = 0; // ignores keychain answers for an earlier connect
    QString m_knownHostsFile;
    // One per session while connected (ssh-tunnels.md §3); each connection also holds it until
    // it closes.
    std::shared_ptr<SshTunnel> m_tunnel;
};

} // namespace owl::app
