// SPDX-License-Identifier: GPL-3.0-or-later
// SSH tunnels (ssh-tunnels.md §7) against the OpenSSH test server (tests/support/sshtestserver.h,
// tools/ssh-test-server.sh); PostgreSQL and MySQL come from OWL_TEST_PG_URL / OWL_TEST_MYSQL_URL,
// each part skipping without its URL. The server authorizes tests/fixtures/ssh/id_ed25519 (test
// only).
#include "mysqldriver.h"
#include "owl/core/connectionworker.h"
#include "pgdriver.h"
#include "secretstore.h"
#include "session.h"
#include "sshtestserver.h"

#include <QFile>
#include <QProcess>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTest>

#include <future>

using namespace Qt::StringLiterals;
using namespace owl;
using namespace owl::app;

namespace {

const QString fixtures = QStringLiteral(OWL_SSH_FIXTURES);

// Forwards a local port to the SSH server, so a test can cut the SSH connection (the server
// "going away") without touching the container.
class TcpRelay : public QObject
{
public:
    TcpRelay(QString host, quint16 port)
        : m_host(std::move(host))
        , m_port(port)
    {
        m_server.listen(QHostAddress::LocalHost, 0);
        connect(&m_server, &QTcpServer::newConnection, this, [this] {
            while (QTcpSocket *in = m_server.nextPendingConnection()) {
                auto *out = new QTcpSocket(in);
                out->connectToHost(m_host, m_port);
                connect(in, &QTcpSocket::readyRead, out, [in, out] { out->write(in->readAll()); });
                connect(out, &QTcpSocket::readyRead, in, [in, out] { in->write(out->readAll()); });
                connect(in, &QTcpSocket::disconnected, in, &QObject::deleteLater);
                connect(out, &QTcpSocket::disconnected, in, &QTcpSocket::disconnectFromHost);
                m_pairs.append(in);
            }
        });
    }

    quint16 port() const { return m_server.serverPort(); }

    void cut()
    {
        for (const QPointer<QTcpSocket> &s : std::as_const(m_pairs)) {
            if (s)
                s->abort();
        }
        m_pairs.clear();
    }

private:
    QTcpServer m_server;
    QString m_host;
    quint16 m_port;
    QList<QPointer<QTcpSocket>> m_pairs;
};

// Runs a statement through a worker: the first value, or the error.
struct Outcome
{
    Value value;
    std::optional<DbError> error;
};

Outcome run(ConnectionWorker *worker, const QString &sql, int timeoutMs = 15000)
{
    Statement s;
    s.sql = sql;
    QueryJob *job = worker->execute(s);
    Outcome out;
    QObject::connect(job, &QueryJob::rowsReady, job, [&out](const RowBatch &b) {
        if (b.rowCount() > 0 && out.value.isNull())
            out.value = b.at(0, 0);
    });
    if (!QTest::qWaitFor([job] { return job->isDone(); }, timeoutMs)) {
        out.error = DbError{};
        out.error->message = u"timed out"_s;
    } else if (job->state() == QueryJob::State::Failed) {
        out.error = job->error();
    }
    return out;
}

} // namespace

class TestSshTunnel : public QObject
{
    Q_OBJECT

    QTemporaryDir m_dir;
    QString m_host;
    quint16 m_port = 22;
    QString m_user;
    QString m_password;
    QString m_dbHost;
    quint16 m_innerPort = 2222;
    postgres::PgDriver m_pg;
    mysql::MySqlDriver m_mysql;

    QString knownHosts() const { return m_dir.filePath(u"known_hosts"_s); }

    // A tunnel to `server`'s database, logging in with the authorized key.
    SshTunnelConfig configFor(const test::TestServer &server) const
    {
        SshTunnelConfig c;
        c.ssh.host = m_host;
        c.ssh.port = m_port;
        c.ssh.user = m_user;
        c.ssh.auth = SshOptions::Auth::Key;
        c.ssh.keyFile = fixtures + u"/id_ed25519"_s;
        c.targetHost = m_dbHost.isEmpty() ? server.params.host : m_dbHost;
        c.targetPort = server.params.port;
        c.connectTimeout = std::chrono::seconds(10);
        c.knownHostsFile = knownHosts();
        // Not the user's own ~/.ssh/known_hosts.
        c.userKnownHostsFile = m_dir.filePath(u"user_known_hosts"_s);
        return c;
    }

    // A started tunnel's error, or "" when it started.
    static QString startError(const SshTunnelConfig &config)
    {
        SshTunnel tunnel(config);
        const Result<quint16> port = tunnel.start();
        return port ? QString() : port.error().message;
    }

    // Opens a connection through `tunnel`; true when it opened.
    static bool open(ConnectionWorker &worker, const test::TestServer &server,
                     const std::shared_ptr<SshTunnel> &tunnel, DbError *error = nullptr)
    {
        QSignalSpy opened(&worker, &ConnectionWorker::opened);
        QSignalSpy failed(&worker, &ConnectionWorker::openFailed);
        worker.open(server.params, {}, tunnel);
        if (!QTest::qWaitFor([&] { return !opened.isEmpty() || !failed.isEmpty(); }, 20000))
            return false;
        if (!failed.isEmpty() && error)
            *error = failed.first().first().value<DbError>();
        return !opened.isEmpty();
    }

    // A tunnel through jump hosts, trusting each unknown host key as the dialog would (one
    // per attempt); the route, or the last error.
    static Result<ConnectionParams> routeTrusting(std::shared_ptr<SshTunnel> &tunnel,
                                                  const SshTunnelConfig &config,
                                                  const ConnectionParams &params)
    {
        for (int attempt = 0;; ++attempt) {
            tunnel = std::make_shared<SshTunnel>(config);
            Result<ConnectionParams> routed = tunnel->route(params);
            const std::optional<SshHostKey> key = tunnel->unknownHostKey();
            if (routed || !key || attempt == 3)
                return routed;
            if (!SshTunnel::trustHostKey(config.knownHostsFile, *key))
                return routed;
        }
    }

    test::TestServer pgServer() { return test::testServer("OWL_TEST_PG_URL", u"postgres"_s); }
    test::TestServer mysqlServer() { return test::testServer("OWL_TEST_MYSQL_URL", u"mysql"_s); }

private slots:
    void initTestCase()
    {
        const test::SshTestServer ssh = test::sshTestServer();
        if (!ssh.error.isEmpty())
            QFAIL(qPrintable(ssh.error));
        if (!ssh.skipReason.isEmpty())
            QSKIP(qPrintable(ssh.skipReason));
        m_host = ssh.host;
        m_port = ssh.port;
        m_user = ssh.user;
        m_password = ssh.password;
        m_dbHost = ssh.dbHost;
        m_innerPort = ssh.innerPort;

        // Trust the server as the host key dialog will (§4).
        const Result<SshHostKey> key
            = SshTunnel::fetchHostKey(m_host, m_port, std::chrono::seconds(10));
        QVERIFY2(key, qPrintable(key ? QString() : key.error().message));
        QVERIFY(key->fingerprint.startsWith(u"SHA256:"_s));
        QVERIFY(!key->type.isEmpty());
        QVERIFY(SshTunnel::trustHostKey(knownHosts(), *key));
    }

    void postgresThroughTheTunnel()
    {
        const test::TestServer server = pgServer();
        if (!server.skipReason.isEmpty())
            QSKIP(qPrintable(server.skipReason));
        auto tunnel = std::make_shared<SshTunnel>(configFor(server));
        const Result<ConnectionParams> routed = tunnel->route(server.params);
        QVERIFY2(routed, qPrintable(routed ? QString() : routed.error().message));
        QCOMPARE(routed->host, u"127.0.0.1"_s);
        QCOMPARE(routed->tlsHostName, server.params.host);
        QVERIFY(routed->port != server.params.port);

        ConnectionWorker worker(&m_pg);
        DbError error;
        QVERIFY2(open(worker, server, tunnel, &error), qPrintable(error.toString()));
        const Outcome one = run(&worker, u"select 40 + 2"_s);
        QVERIFY2(!one.error, qPrintable(one.error ? one.error->toString() : QString()));
        QCOMPARE(one.value.toInt(), 42);
        QCOMPARE(tunnel->forwardCount(), 1);
    }

    void mysqlThroughTheTunnel()
    {
        const test::TestServer server = mysqlServer();
        if (!server.skipReason.isEmpty())
            QSKIP(qPrintable(server.skipReason));
        auto tunnel = std::make_shared<SshTunnel>(configFor(server));
        ConnectionWorker worker(&m_mysql);
        DbError error;
        QVERIFY2(open(worker, server, tunnel, &error), qPrintable(error.toString()));
        const Outcome one = run(&worker, u"select 40 + 2"_s);
        QVERIFY2(!one.error, qPrintable(one.error ? one.error->toString() : QString()));
        QCOMPARE(one.value.toInt(), 42);
    }

    // One SSH session, a channel per connection; closing a connection closes its channel.
    void connectionsShareOneTunnel()
    {
        const test::TestServer server = pgServer();
        if (!server.skipReason.isEmpty())
            QSKIP(qPrintable(server.skipReason));
        auto tunnel = std::make_shared<SshTunnel>(configFor(server));
        std::vector<std::unique_ptr<ConnectionWorker>> workers;
        for (int i = 0; i < 3; ++i) {
            workers.push_back(std::make_unique<ConnectionWorker>(&m_pg));
            QVERIFY(open(*workers.back(), server, tunnel));
        }
        QCOMPARE(tunnel->forwardCount(), 3);
        for (const auto &w : workers)
            QCOMPARE(run(w.get(), u"select 1"_s).value.toInt(), 1);
        workers.pop_back();
        QTRY_COMPARE_WITH_TIMEOUT(tunnel->forwardCount(), 2, 5000);
        workers.clear();
        QTRY_COMPARE_WITH_TIMEOUT(tunnel->forwardCount(), 0, 5000);
        QCOMPARE(tunnel.use_count(), 1); // the connections released it
    }

    void passwordLogin()
    {
        SshTunnelConfig c = configFor(pgServer());
        c.ssh.auth = SshOptions::Auth::Password;
        c.password = m_password;
        QCOMPARE(startError(c), QString());
        c.password = u"wrong"_s;
        QVERIFY(startError(c).contains(u"SSH: authentication failed for %1@"_s.arg(m_user)));
    }

    void agentLogin()
    {
        const QString agent = QStandardPaths::findExecutable(u"ssh-agent"_s);
        const QString add = QStandardPaths::findExecutable(u"ssh-add"_s);
        if (agent.isEmpty() || add.isEmpty())
            QSKIP("no ssh-agent / ssh-add");
        // ssh-add refuses a key file others can read (as git checks it out).
        const QString key = m_dir.filePath(u"agent_key"_s);
        QVERIFY(QFile::copy(fixtures + u"/id_ed25519"_s, key));
        QFile::setPermissions(key, QFile::ReadOwner | QFile::WriteOwner);
        const QString socket = m_dir.filePath(u"agent.sock"_s);
        QProcess daemon;
        daemon.start(agent, {u"-D"_s, u"-a"_s, socket});
        QVERIFY(daemon.waitForStarted());
        QTRY_VERIFY(QFile::exists(socket));
        const QByteArray previous = qgetenv("SSH_AUTH_SOCK");
        qputenv("SSH_AUTH_SOCK", QFile::encodeName(socket));
        const auto restore = qScopeGuard([&] {
            qputenv("SSH_AUTH_SOCK", previous);
            daemon.terminate();
            daemon.waitForFinished();
        });

        SshTunnelConfig c = configFor(pgServer());
        c.ssh.auth = SshOptions::Auth::Agent;
        QVERIFY(startError(c).contains(u"no key in the SSH agent"_s)); // empty agent
        QCOMPARE(QProcess::execute(add, {key}), 0);
        QCOMPARE(startError(c), QString());
    }

    void keyProblems()
    {
        SshTunnelConfig c = configFor(pgServer());
        c.ssh.keyFile = fixtures + u"/id_ed25519_unauthorized"_s;
        QVERIFY(startError(c).contains(u"SSH: authentication failed for %1@%2 (the key was not "
                                       "accepted)"_s.arg(m_user, m_host)));
        c.ssh.keyFile = fixtures + u"/no_such_key"_s;
        QVERIFY(startError(c).contains(u"cannot read the key file"_s));
        QVERIFY(startError(c).contains(u"does not exist"_s));
        c.ssh.keyFile = fixtures + u"/id_ed25519.pub"_s;
        QVERIFY(startError(c).contains(u"not a private key"_s));
    }

    // An encrypted key: its passphrase, or a request for one (slice b).
    void keyPassphrase()
    {
        const test::TestServer server = pgServer();
        SshTunnelConfig c = configFor(server);
        c.ssh.keyFile = fixtures + u"/id_ed25519_encrypted"_s;
        {
            SshTunnel tunnel(c);
            const Result<ConnectionParams> routed = tunnel.route(server.params);
            QVERIFY(!routed);
            QVERIFY2(routed.error().message.contains(u"protected by a passphrase"_s),
                     qPrintable(routed.error().message));
            QVERIFY(tunnel.needsPassphrase());
        }
        c.keyPassphrase = u"wrong"_s;
        QVERIFY(startError(c).contains(u"wrong passphrase"_s));
        c.keyPassphrase = u"owlsql-passphrase"_s;
        QCOMPARE(startError(c), QString());
        // A plain key needs none.
        SshTunnel plain(configFor(server));
        QVERIFY(plain.route(server.params));
        QVERIFY(!plain.needsPassphrase());
    }

    void hostKeys()
    {
        SshTunnelConfig c = configFor(pgServer());
        c.knownHostsFile = m_dir.filePath(u"empty_known_hosts"_s);
        const QString unknown = startError(c);
        QVERIFY2(unknown.contains(u"is not known"_s) && unknown.contains(u"SHA256:"_s),
                 qPrintable(unknown));
        {
            // The key the dialog shows: the one the server presents.
            SshTunnel tunnel(c);
            QVERIFY(!tunnel.route(pgServer().params));
            const SshHostKey key = tunnel.unknownHostKey().value_or(SshHostKey{});
            QVERIFY(!key.fingerprint.isEmpty() && unknown.contains(key.fingerprint));
            QCOMPARE(key.host, m_host);
            QCOMPARE(key.port, m_port);
        }

        // Another key for the same host: refused, no matter what.
        const QString changed = m_dir.filePath(u"changed_known_hosts"_s);
        QFile pub(fixtures + u"/id_ed25519.pub"_s);
        QVERIFY(pub.open(QIODevice::ReadOnly));
        const QByteArray key = pub.readAll().split(' ').value(1);
        QFile file(changed);
        QVERIFY(file.open(QIODevice::WriteOnly));
        const QByteArray host = m_port == 22
            ? m_host.toUtf8()
            : "[" + m_host.toUtf8() + "]:" + QByteArray::number(m_port);
        file.write(host + " ssh-ed25519 " + key + "\n");
        file.close();
        c.knownHostsFile = changed;
        QVERIFY(startError(c).contains(u"changed — possible man-in-the-middle"_s));
        // The user's file counts as well, and is checked first.
        c.knownHostsFile = knownHosts();
        c.userKnownHostsFile = changed;
        QVERIFY(startError(c).contains(u"changed"_s));
    }

    // A session connecting through a server it doesn't know yet, with its SSH password asked:
    // the password, the host key, then connected, without asking twice (ssh-tunnels.md §4).
    void sessionAsksThenTrusts()
    {
        const test::TestServer server = pgServer();
        if (!server.skipReason.isEmpty())
            QSKIP(qPrintable(server.skipReason));
        const SshTunnelConfig config = configFor(server);
        SessionInfo info;
        info.id = u"tunneled"_s;
        info.name = u"tunneled"_s;
        info.driverId = u"postgres"_s;
        info.params = server.params;
        info.params.password.clear();
        if (!m_dbHost.isEmpty()) // as the SSH server sees it
            info.params.host = m_dbHost;
        info.ssh = config.ssh;
        info.ssh->auth = SshOptions::Auth::Password;
        // The database password in the keychain; no mode for the SSH one.
        MemorySecretStore secrets;
        secrets.write(info.id, secret::Password, server.params.password);
        info.secretModes.insert(secret::Password, SecretMode::Keychain);

        const QString knownHostsFile = m_dir.filePath(u"session_known_hosts"_s);
        Session session(info, &m_pg, &secrets);
        session.setSshKnownHostsFile(knownHostsFile);
        QSignalSpy asked(&session, &Session::passwordRequired);
        QSignalSpy unknown(&session, &Session::hostKeyUnknown);
        QSignalSpy connected(&session, &Session::connected);
        QSignalSpy failed(&session, &Session::failed);

        session.connectToServer();
        QTRY_COMPARE(asked.size(), 1); // no mode saved for the SSH password: asked
        QCOMPARE(session.askingFor(), secret::SshPassword);
        session.providePassword(m_password);
        QVERIFY(unknown.wait(20000));
        QCOMPARE(session.state(), Session::State::NeedsHostKey);
        const std::optional<SshHostKey> key = session.unknownHostKey();
        QVERIFY(key.has_value());
        session.trustHostKey();
        QVERIFY2(connected.wait(20000),
                 qPrintable(failed.isEmpty() ? QString()
                                             : failed.first().first().value<DbError>().message));
        QCOMPARE(asked.size(), 1);
        QVERIFY(QFile(knownHostsFile).size() > 0);
    }

    // Jump hosts (§3.2): through the SSH server to itself, as "localhost:2222" from inside its
    // container — a second login over the first one's forwarded connection, with its own host
    // key (under its real name, asked for once) and its own channel to the database.
    void jumpHost()
    {
        const test::TestServer server = pgServer();
        if (!server.skipReason.isEmpty())
            QSKIP(qPrintable(server.skipReason));
        SshTunnelConfig c = configFor(server);
        c.ssh.host = u"localhost"_s;
        c.ssh.port = m_innerPort;
        c.ssh.proxyJump = u"%1@%2:%3"_s.arg(m_user, m_host).arg(m_port);

        // The inner server's key isn't known yet: asked for under its own name.
        {
            SshTunnel first(c);
            const Result<ConnectionParams> routed = first.route(server.params);
            QVERIFY(!routed);
            const std::optional<SshHostKey> key = first.unknownHostKey();
            QVERIFY2(key.has_value(), qPrintable(routed.error().message));
            QCOMPARE(key.value_or(SshHostKey{}).host, u"localhost"_s);
            QCOMPARE(key.value_or(SshHostKey{}).port, m_innerPort);
            QVERIFY(SshTunnel::trustHostKey(c.knownHostsFile, key.value_or(SshHostKey{})));
        }

        auto tunnel = std::make_shared<SshTunnel>(c);
        ConnectionWorker worker(&m_pg);
        DbError error;
        QVERIFY2(open(worker, server, tunnel, &error), qPrintable(error.toString()));
        const Outcome one = run(&worker, u"select 40 + 2"_s);
        QVERIFY2(!one.error, qPrintable(one.error ? one.error->toString() : QString()));
        QCOMPARE(one.value.toInt(), 42);
        const QList<SshHop> hops = tunnel->hops();
        QCOMPARE(hops.size(), 2);
        QCOMPARE(hops.at(0).host, m_host);
        QCOMPARE(hops.at(1).host, u"localhost"_s);
        QCOMPARE(tunnel->forwardCount(), 1);
    }

    // The same route from ~/.ssh/config: aliases, ProxyJump, and IdentityFile used after the
    // (empty) agent.
    void jumpHostFromSshConfig()
    {
        const test::TestServer server = pgServer();
        if (!server.skipReason.isEmpty())
            QSKIP(qPrintable(server.skipReason));
        const QString configFile = m_dir.filePath(u"ssh_config"_s);
        QFile f(configFile);
        QVERIFY(f.open(QIODevice::WriteOnly));
        const QString key = fixtures + u"/id_ed25519"_s;
        f.write(uR"(Host owl-gw
    HostName %1
    Port %2
    User %3
    IdentityFile "%4"
Host owl-inner
    HostName localhost
    Port %5
    User %3
    IdentityFile "%4"
    ProxyJump owl-gw
)"_s.arg(m_host)
                    .arg(m_port)
                    .arg(m_user, key)
                    .arg(m_innerPort)
                    .toUtf8());
        f.close();

        const QByteArray agent = qgetenv("SSH_AUTH_SOCK");
        qunsetenv("SSH_AUTH_SOCK"); // no agent: the keys from the configuration
        const auto restore = qScopeGuard([&] {
            if (!agent.isEmpty())
                qputenv("SSH_AUTH_SOCK", agent);
        });
        SshTunnelConfig c = configFor(server);
        c.ssh = SshOptions{};
        c.ssh.host = u"owl-inner"_s;
        c.ssh.useSshConfig = true;
        c.ssh.auth = SshOptions::Auth::Agent;
        c.sshConfigFile = configFile;
        std::shared_ptr<SshTunnel> tunnel;
        const Result<ConnectionParams> routed = routeTrusting(tunnel, c, server.params);
        QVERIFY2(routed, qPrintable(routed ? QString() : routed.error().message));
        QCOMPARE(tunnel->hops().size(), 2);
        QCOMPARE(tunnel->hops().at(0).alias, u"owl-gw"_s);
        ConnectionWorker worker(&m_pg);
        DbError error;
        QVERIFY2(open(worker, server, tunnel, &error), qPrintable(error.toString()));
        QCOMPARE(run(&worker, u"select 1"_s).value.toInt(), 1);
    }

    // A hop that can't be reached is named, whether it's the jump host or the server behind it.
    void jumpHostProblems()
    {
        SshTunnelConfig c = configFor(pgServer());
        c.ssh.host = u"localhost"_s;
        c.ssh.port = m_innerPort;
        c.ssh.proxyJump = u"%1@127.0.0.1:1"_s.arg(m_user);
        QVERIFY2(startError(c).contains(u"SSH: cannot connect to 127.0.0.1:1"_s),
                 qPrintable(startError(c)));

        c.ssh.proxyJump = u"%1@%2:%3"_s.arg(m_user, m_host).arg(m_port);
        c.ssh.port = 1; // nothing listens there, inside the container
        const QString behind = startError(c);
        QVERIFY2(behind.contains(u"cannot reach localhost:1"_s), qPrintable(behind));

        c.ssh.proxyJump = u"not a host"_s;
        QVERIFY(startError(c).contains(u"Not a jump host"_s));
    }

    // The SSH server can't reach the database: said in SSH's words, not "connection closed".
    void unreachableDatabase()
    {
        test::TestServer server = pgServer();
        if (!server.skipReason.isEmpty())
            QSKIP(qPrintable(server.skipReason));
        SshTunnelConfig c = configFor(server);
        c.targetPort = 1;
        ConnectionWorker worker(&m_pg);
        DbError error;
        QVERIFY(!open(worker, server, std::make_shared<SshTunnel>(c), &error));
        QVERIFY2(error.message.contains(u"cannot reach"_s), qPrintable(error.message));
    }

    // The SSH connection drops mid-query: the query fails, the next open logs in again.
    void serverGoesAway()
    {
        const test::TestServer server = pgServer();
        if (!server.skipReason.isEmpty())
            QSKIP(qPrintable(server.skipReason));
        TcpRelay relay(m_host, m_port);
        SshTunnelConfig c = configFor(server);
        c.ssh.host = u"127.0.0.1"_s;
        c.ssh.port = relay.port();
        c.knownHostsFile = m_dir.filePath(u"relay_known_hosts"_s);
        // On another thread: the relay needs this one's event loop.
        std::future<Result<SshHostKey>> fetch = std::async(std::launch::async, [&c] {
            return SshTunnel::fetchHostKey(c.ssh.host, c.ssh.port, std::chrono::seconds(10));
        });
        QTRY_VERIFY_WITH_TIMEOUT(
            fetch.wait_for(std::chrono::seconds(0)) == std::future_status::ready, 15000);
        const Result<SshHostKey> key = fetch.get();
        QVERIFY2(key, qPrintable(key ? QString() : key.error().message));
        QVERIFY(SshTunnel::trustHostKey(c.knownHostsFile, *key));
        auto tunnel = std::make_shared<SshTunnel>(c);

        ConnectionWorker worker(&m_pg);
        QVERIFY(open(worker, server, tunnel));
        Statement sleep;
        sleep.sql = u"select pg_sleep(5)"_s;
        QueryJob *slow = worker.execute(sleep);
        QTest::qWait(300);
        relay.cut();
        QTRY_VERIFY_WITH_TIMEOUT(slow->isDone(), 10000);
        QCOMPARE(slow->state(), QueryJob::State::Failed);
        QTRY_COMPARE_WITH_TIMEOUT(tunnel->forwardCount(), 0, 5000);

        ConnectionWorker again(&m_pg);
        DbError error;
        QVERIFY2(open(again, server, tunnel, &error), qPrintable(error.toString()));
        QCOMPARE(run(&again, u"select 7"_s).value.toInt(), 7);
    }
};

QTEST_GUILESS_MAIN(TestSshTunnel)
#include "tst_ssh_tunnel.moc"
