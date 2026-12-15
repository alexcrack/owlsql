// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "owl/core/connectionworker.h"
#include "sessioninfo.h"
#include "sshconfig.h"

#include <QMutex>
#include <QString>

#include <chrono>
#include <memory>
#include <optional>

class QThread;

namespace owl::app {

// What a tunnel needs (ssh-tunnels.md §3).
struct SshTunnelConfig
{
    SshOptions ssh;
    QString targetHost; // the database, as the SSH server resolves it
    quint16 targetPort = 0;
    std::chrono::seconds connectTimeout{15};
    QString password; // SshOptions::Auth::Password
    QString keyPassphrase; // SshOptions::Auth::Key; empty: the key is not encrypted
    // Host keys (§4): OwlSql's own file, which trustHostKey() writes, and the user's, read only.
    QString knownHostsFile;
    QString userKnownHostsFile; // empty: ~/.ssh/known_hosts
    // Read when ssh.useSshConfig (§3.1); empty: ~/.ssh/config.
    QString sshConfigFile;
};

// An SSH server's host key, as shown to the user before it is trusted (§4).
struct SshHostKey
{
    QString host;
    quint16 port = 22;
    QString type; // "ssh-ed25519"
    QString fingerprint; // "SHA256:…"
    QByteArray knownHostsLine; // the line trustHostKey() appends
};

// One SSH session forwarding the database port (ssh-tunnels.md §3): it logs in to the SSH
// server, listens on 127.0.0.1:<local port> and opens a direct-tcpip channel to the database
// for every connection accepted there. Several connections share it (one tunnel per session);
// it runs on its own thread, and closes when the last shared_ptr goes away. If the SSH session
// drops, every forwarded connection is closed and the next route() logs in again.
//
// Jump hosts (§3.2): the route is resolved on the first start() (resolveSshRoute()). With more
// than one hop, this tunnel logs in to the last one only, over a connection forwarded by a
// tunnel it owns for the hops before it, which forwards to the last hop's SSH port. Each hop
// checks its own host key and logs in on its own thread.
class SshTunnel final : public IConnectionRoute
{
public:
    explicit SshTunnel(SshTunnelConfig config);
    ~SshTunnel() override; // not on the tunnel's own thread

    // IConnectionRoute (any thread but the tunnel's): starts the tunnel if it is not running,
    // then returns `params` pointed at 127.0.0.1:<local port>, with tlsHostName = the database.
    Result<ConnectionParams> route(const ConnectionParams &params) override;
    DbError routeError(const DbError &driverError) override;

    // Starts the tunnel if it is not running (blocking); the local port.
    Result<quint16> start();
    // The number of forwarded connections now open (tests).
    int forwardCount() const;
    // The SSH server's key when the last route() failed because the key is not known (§4): what
    // the dialog asks the user to trust.
    std::optional<SshHostKey> unknownHostKey() const;
    // Whether the last route() failed because the key file is encrypted and no passphrase was
    // given.
    bool needsPassphrase() const;
    // The SSH servers it logs in to, jump hosts first (once started).
    QList<SshHop> hops() const;

    const SshTunnelConfig &config() const { return m_config; }

    // Connects to the SSH server only to read its host key (blocking).
    static Result<SshHostKey> fetchHostKey(const QString &host, quint16 port,
                                           std::chrono::seconds timeout);
    // Appends the key to OwlSql's known_hosts file (created if missing).
    static Result<void> trustHostKey(const QString &knownHostsFile, const SshHostKey &key);

private:
    class Engine;

    // The tunnel for the hops before the last (jump hosts), forwarding to `config`'s target.
    SshTunnel(SshTunnelConfig config, QList<SshHop> hops);

    // From the engine.
    void setForwardError(const DbError &error);
    void setUnknownHostKey(const SshHostKey &key);
    void setNeedsPassphrase();

    void resetFlags();
    std::optional<DbError> forwardError() const;
    SshTunnel *previous() const;

    SshTunnelConfig m_config;
    mutable QMutex m_mutex;
    // Since the last route(); guarded by m_mutex.
    std::optional<DbError> m_forwardError;
    std::optional<SshHostKey> m_unknownHostKey;
    bool m_needsPassphrase = false;
    // Set by the first start(); guarded by m_startMutex, and m_previous also by m_mutex.
    mutable QMutex m_startMutex;
    std::optional<QList<SshHop>> m_hops;
    std::unique_ptr<SshTunnel> m_previous;
    QThread *m_thread;
    Engine *m_engine; // lives on m_thread
};

} // namespace owl::app
