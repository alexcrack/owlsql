// SPDX-License-Identifier: GPL-3.0-or-later
// The OpenSSH server for SSH tunnel tests (ssh-tunnels.md §7, tools/ssh-test-server.sh):
//   OWL_TEST_SSH_URL=ssh://owl:owlsql@127.0.0.1:52222?dbhost=host.docker.internal
// `dbhost` is the database host as the SSH server sees it; `innerport` (default 2222) the SSH
// server's own port inside its container, which the jump host tests go through it to. With
// OWL_TEST_VIA_SSH set, the driver conformance suites connect through it (a second ctest run of
// each).
#pragma once

#include "sshtunnel.h"
#include "testserver.h"

#include <QTemporaryDir>
#include <QUrl>
#include <QUrlQuery>

namespace owl::test {

struct SshTestServer
{
    QString host;
    quint16 port = 22;
    QString user;
    QString password;
    QString dbHost; // empty: the database URL's host
    quint16 innerPort = 2222;
    QString skipReason;
    QString error;
};

inline SshTestServer sshTestServer()
{
    SshTestServer s;
    const QString text = qEnvironmentVariable("OWL_TEST_SSH_URL");
    if (text.isEmpty()) {
        if (qEnvironmentVariableIsSet("OWL_REQUIRE_INTEGRATION_TESTS"))
            s.error
                = QStringLiteral("OWL_TEST_SSH_URL not set but OWL_REQUIRE_INTEGRATION_TESTS is");
        else
            s.skipReason
                = QStringLiteral("OWL_TEST_SSH_URL not set — no SSH server to test against");
        return s;
    }
    const QUrl url(text);
    if (!url.isValid() || url.scheme() != QLatin1String("ssh")) {
        s.error = QStringLiteral("OWL_TEST_SSH_URL is not an ssh:// URL");
        return s;
    }
    s.host = url.host();
    s.port = static_cast<quint16>(url.port(22));
    s.user = url.userName();
    s.password = url.password();
    const QUrlQuery query(url);
    s.dbHost = query.queryItemValue(QStringLiteral("dbhost"));
    if (const uint inner = query.queryItemValue(QStringLiteral("innerport")).toUInt(); inner > 0)
        s.innerPort = static_cast<quint16>(inner);
    return s;
}

// A tunnel to `server`'s database through the SSH test server, logging in with its password and
// trusting its host key, when OWL_TEST_VIA_SSH is set; null otherwise. A missing SSH server
// becomes `server`'s skip reason or error.
inline std::shared_ptr<app::SshTunnel> viaSshIfAsked(TestServer &server)
{
    if (!qEnvironmentVariableIsSet("OWL_TEST_VIA_SSH") || !server.skipReason.isEmpty()
        || !server.error.isEmpty())
        return nullptr;
    const SshTestServer ssh = sshTestServer();
    if (!ssh.skipReason.isEmpty() || !ssh.error.isEmpty()) {
        server.skipReason = ssh.skipReason;
        server.error = ssh.error;
        return nullptr;
    }
    static QTemporaryDir dir;
    app::SshTunnelConfig c;
    c.ssh.host = ssh.host;
    c.ssh.port = ssh.port;
    c.ssh.user = ssh.user;
    c.ssh.auth = app::SshOptions::Auth::Password;
    c.password = ssh.password;
    c.targetHost = ssh.dbHost.isEmpty() ? server.params.host : ssh.dbHost;
    c.targetPort = server.params.port;
    c.connectTimeout = server.params.connectTimeout;
    c.knownHostsFile = dir.filePath(QStringLiteral("known_hosts"));
    c.userKnownHostsFile = dir.filePath(QStringLiteral("user_known_hosts"));
    const Result<app::SshHostKey> key
        = app::SshTunnel::fetchHostKey(ssh.host, ssh.port, c.connectTimeout);
    if (!key || !app::SshTunnel::trustHostKey(c.knownHostsFile, *key)) {
        server.error = QStringLiteral("Cannot read the SSH test server's host key: %1")
                           .arg(key ? QString() : key.error().message);
        return nullptr;
    }
    return std::make_shared<app::SshTunnel>(c);
}

} // namespace owl::test
