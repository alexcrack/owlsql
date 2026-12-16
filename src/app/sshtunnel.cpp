// SPDX-License-Identifier: GPL-3.0-or-later
#include "sshtunnel.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QMutexLocker>
#include <QObject>
#include <QSocketNotifier>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>
#include <QTimer>

#include <array>
#include <libssh/libssh.h>
#include <mutex>
#include <optional>
#include <vector>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

using namespace Qt::StringLiterals;

namespace owl::app {

namespace {

constexpr int keepaliveMs = 30'000;
constexpr qint64 chunkBytes = qint64{32} * 1024;

void initLibssh()
{
    static std::once_flag once;
    std::call_once(once, [] { ssh_init(); }); // required with the static library
}

DbError sshError(DbError::Category category, const QString &message)
{
    DbError e;
    e.category = category;
    e.message = message;
    return e;
}

QString lastError(ssh_session session)
{
    return QString::fromUtf8(ssh_get_error(session));
}

struct SessionDeleter
{
    void operator()(ssh_session s) const
    {
        if (ssh_is_connected(s) != 0)
            ssh_disconnect(s);
        ssh_free(s);
    }
};
using SessionPtr = std::unique_ptr<ssh_session_struct, SessionDeleter>;

struct KeyDeleter
{
    void operator()(ssh_key k) const { ssh_key_free(k); }
};
using KeyPtr = std::unique_ptr<ssh_key_struct, KeyDeleter>;

// A session with host, port, user and timeout set. libssh doesn't read ~/.ssh/config: OwlSql
// resolves it before (resolveSshRoute(), ssh-tunnels.md §3.1).
SessionPtr newSession(const QString &host, quint16 port, const QString &user,
                      std::chrono::seconds timeout)
{
    initLibssh();
    SessionPtr s(ssh_new());
    if (!s)
        return s;
    const QByteArray h = host.toUtf8();
    const int p = port;
    const long t = static_cast<long>(timeout.count());
    const bool processConfig = false;
    ssh_options_set(s.get(), SSH_OPTIONS_PROCESS_CONFIG, &processConfig);
    ssh_options_set(s.get(), SSH_OPTIONS_HOST, h.constData());
    ssh_options_set(s.get(), SSH_OPTIONS_PORT, &p);
    ssh_options_set(s.get(), SSH_OPTIONS_TIMEOUT, &t);
    if (!user.isEmpty())
        ssh_options_set(s.get(), SSH_OPTIONS_USER, user.toUtf8().constData());
    return s;
}

Result<SshHostKey> hostKeyOf(ssh_session s, const QString &host, quint16 port)
{
    ssh_key raw = nullptr;
    if (ssh_get_server_publickey(s, &raw) != SSH_OK)
        return fail(sshError(
            DbError::Category::Connection,
            QObject::tr("SSH: cannot read the host key of %1: %2").arg(host, lastError(s))));
    const KeyPtr key(raw);
    SshHostKey out;
    out.host = host;
    out.port = port;
    out.type = QString::fromLatin1(ssh_key_type_to_char(ssh_key_type(key.get())));
    unsigned char *hash = nullptr;
    size_t length = 0;
    if (ssh_get_publickey_hash(key.get(), SSH_PUBLICKEY_HASH_SHA256, &hash, &length) == SSH_OK) {
        if (char *text = ssh_get_fingerprint_hash(SSH_PUBLICKEY_HASH_SHA256, hash, length)) {
            out.fingerprint = QString::fromLatin1(text);
            ssh_string_free_char(text);
        }
        ssh_clean_pubkey_hash(&hash);
    }
    char *line = nullptr;
    if (ssh_session_export_known_hosts_entry(s, &line) == SSH_OK && line) {
        out.knownHostsLine = QByteArray(line).trimmed();
        ssh_string_free_char(line);
    }
    return out;
}

// libssh's passphrase callback when there is none: notes that the key is encrypted.
int noPassphrase(const char * /*prompt*/, char * /*buffer*/, size_t /*length*/, int /*echo*/,
                 int /*verify*/, void *encrypted)
{
    *static_cast<bool *>(encrypted) = true;
    return -1;
}

// "bastion", "bastion:2222", "prod (10.0.0.4)" for an alias.
QString hopLabel(const SshHop &hop)
{
    const QString address = hop.port == 22 ? hop.host : u"%1:%2"_s.arg(hop.host).arg(hop.port);
    return hop.alias.isEmpty() || hop.alias == hop.host ? address
                                                        : u"%1 (%2)"_s.arg(hop.alias, address);
}

// A blocking TCP connection to 127.0.0.1:port — the previous hop's tunnel — for libssh to run
// the next hop's session over (SSH_OPTIONS_FD; libssh closes it). SSH_INVALID_SOCKET on failure.
socket_t connectToLocalPort(quint16 port)
{
    const socket_t fd = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd == SSH_INVALID_SOCKET)
        return fd;
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (::connect(fd, reinterpret_cast<const sockaddr *>(&address), sizeof address) != 0) {
#ifdef _WIN32
        ::closesocket(fd);
#else
        ::close(fd);
#endif
        return SSH_INVALID_SOCKET;
    }
    return fd;
}

} // namespace

// --- Engine (the tunnel's thread) --------------------------------------------------------------

class SshTunnel::Engine : public QObject
{
public:
    Engine(SshTunnel *tunnel, const SshTunnelConfig &config)
        : m_tunnel(tunnel)
        , m_config(config)
    { }

    // Logs in to `hop`, directly or through the previous hop's tunnel at 127.0.0.1:via.
    Result<quint16> start(const SshHop &hop, std::optional<quint16> via)
    {
        if (m_session)
            return m_server->serverPort();
        m_hop = hop;
        m_via = via;
        Result<void> r = connectAndLogIn();
        if (!r) {
            stop();
            return fail(r.error());
        }
        m_server = new QTcpServer(this);
        if (!m_server->listen(QHostAddress::LocalHost, 0)) {
            const QString why = m_server->errorString();
            stop();
            return fail(sshError(DbError::Category::Connection,
                                 QObject::tr("SSH: cannot listen on 127.0.0.1: %1").arg(why)));
        }
        QObject::connect(m_server, &QTcpServer::pendingConnectionAvailable, this,
                         [this] { accept(); });
        m_event = ssh_event_new();
        ssh_event_add_session(m_event, m_session.get());
        m_notifier = new QSocketNotifier(static_cast<qintptr>(ssh_get_fd(m_session.get())),
                                         QSocketNotifier::Read, this);
        QObject::connect(m_notifier, &QSocketNotifier::activated, this, [this] { poll(); });
        m_keepalive = new QTimer(this);
        m_keepalive->setInterval(keepaliveMs);
        QObject::connect(m_keepalive, &QTimer::timeout, this, [this] {
            // An SSH_MSG_IGNORE: keeps NAT and firewalls from dropping an idle session, and a
            // dead one shows up as a write error.
            if (m_session && ssh_send_ignore(m_session.get(), "") != SSH_OK)
                lost();
        });
        m_keepalive->start();
        return m_server->serverPort();
    }

    // Closes every forwarded connection and the SSH session. Runs inside the signals of the
    // notifier, the timer or the server when the session drops: those are deleted later.
    void stop()
    {
        for (Forward &f : m_forwards)
            closeForward(f, /*abort=*/true);
        m_forwards.clear();
        if (m_keepalive) {
            m_keepalive->stop();
            m_keepalive->deleteLater();
            m_keepalive = nullptr;
        }
        if (m_notifier) {
            m_notifier->setEnabled(false);
            m_notifier->deleteLater();
            m_notifier = nullptr;
        }
        if (m_event) {
            if (m_session)
                ssh_event_remove_session(m_event, m_session.get());
            ssh_event_free(m_event);
            m_event = nullptr;
        }
        if (m_server) {
            m_server->disconnect(this);
            m_server->close();
            m_server->deleteLater();
            m_server = nullptr;
        }
        m_session.reset();
    }

    int forwardCount() const { return static_cast<int>(m_forwards.size()); }

private:
    struct Forward
    {
        QTcpSocket *socket = nullptr;
        ssh_channel channel = nullptr;
    };

    Result<void> connectAndLogIn()
    {
        m_session = newSession(m_hop.host, m_hop.port, m_hop.user, m_config.connectTimeout);
        if (!m_session)
            return fail(sshError(DbError::Category::Other, QObject::tr("SSH: out of memory")));
        ssh_session s = m_session.get();
        if (m_via) {
            // The host and port stay the real ones: they are what known_hosts is checked for.
            socket_t fd = connectToLocalPort(*m_via);
            if (fd == SSH_INVALID_SOCKET)
                return fail(sshError(DbError::Category::Connection,
                                     QObject::tr("SSH: cannot reach %1 through the jump host")
                                         .arg(hopLabel(m_hop))));
            ssh_options_set(s, SSH_OPTIONS_FD, &fd);
        }
        if (ssh_connect(s) != SSH_OK)
            return fail(sshError(
                DbError::Category::Connection,
                QObject::tr("SSH: cannot connect to %1: %2").arg(hopLabel(m_hop), lastError(s))));
        if (Result<void> r = checkHostKey(); !r)
            return r;
        return logIn();
    }

    // ~/.ssh/known_hosts (and the system's) first, then OwlSql's own file (§4).
    Result<void> checkHostKey()
    {
        ssh_session s = m_session.get();
        const QString userFile = m_config.userKnownHostsFile;
        if (!userFile.isEmpty())
            ssh_options_set(s, SSH_OPTIONS_KNOWNHOSTS, QFile::encodeName(userFile).constData());
        ssh_known_hosts_e state = ssh_session_is_known_server(s);
        QString file = userFile.isEmpty() ? QDir::home().filePath(u".ssh/known_hosts"_s) : userFile;
        if ((state == SSH_KNOWN_HOSTS_UNKNOWN || state == SSH_KNOWN_HOSTS_NOT_FOUND)
            && !m_config.knownHostsFile.isEmpty()) {
            file = m_config.knownHostsFile;
            ssh_options_set(s, SSH_OPTIONS_KNOWNHOSTS, QFile::encodeName(file).constData());
            state = ssh_session_is_known_server(s);
        }
        const QString host = hopLabel(m_hop);
        switch (state) {
        case SSH_KNOWN_HOSTS_OK:
            return {};
        case SSH_KNOWN_HOSTS_CHANGED:
        case SSH_KNOWN_HOSTS_OTHER:
            return fail(sshError(DbError::Category::Connection,
                                 QObject::tr("SSH: the host key of %1 changed — possible "
                                             "man-in-the-middle. If the server was reinstalled, "
                                             "remove its old key from %2")
                                     .arg(host, QDir::toNativeSeparators(file))));
        case SSH_KNOWN_HOSTS_UNKNOWN:
        case SSH_KNOWN_HOSTS_NOT_FOUND: {
            const Result<SshHostKey> key = hostKeyOf(s, m_hop.host, m_hop.port);
            if (key)
                m_tunnel->setUnknownHostKey(*key); // for the dialog that asks to trust it
            return fail(sshError(
                DbError::Category::Connection,
                QObject::tr("SSH: the host key of %1 is not known (%2 %3)")
                    .arg(host, key ? key->type : QString(), key ? key->fingerprint : QString())));
        }
        case SSH_KNOWN_HOSTS_ERROR:
            break;
        }
        return fail(sshError(
            DbError::Category::Connection,
            QObject::tr("SSH: cannot check the host key of %1: %2").arg(host, lastError(s))));
    }

    Result<void> logIn()
    {
        ssh_session s = m_session.get();
        char *name = nullptr;
        ssh_options_get(s, SSH_OPTIONS_USER, &name);
        const QString who = u"%1@%2"_s.arg(QString::fromUtf8(name),
                                           m_hop.alias.isEmpty() ? m_hop.host : m_hop.alias);
        ssh_string_free_char(name);
        const auto refused = [&](const QString &how) {
            return fail(
                sshError(DbError::Category::Auth,
                         QObject::tr("SSH: authentication failed for %1 (%2)").arg(who, how)));
        };
        switch (m_config.ssh.auth) {
        case SshOptions::Auth::Agent:
            if (ssh_userauth_agent(s, nullptr) == SSH_AUTH_SUCCESS)
                return {};
            // With ~/.ssh/config, its IdentityFile is tried after the agent's keys.
            if (m_hop.keyFile.isEmpty())
                return refused(QObject::tr("no key in the SSH agent was accepted"));
            if (Result<bool> r = logInWithKey(m_hop.keyFile); !r || *r)
                return r ? Result<void>{} : fail(r.error());
            return refused(QObject::tr("neither the SSH agent's keys nor %1 were accepted")
                               .arg(m_hop.keyFile));
        case SshOptions::Auth::Key: {
            const Result<bool> r = logInWithKey(m_hop.keyFile);
            if (!r)
                return fail(r.error());
            if (!*r)
                return refused(QObject::tr("the key was not accepted"));
            return {};
        }
        case SshOptions::Auth::Password:
            if (ssh_userauth_password(s, nullptr, m_config.password.toUtf8().constData())
                != SSH_AUTH_SUCCESS)
                return refused(QObject::tr("wrong password"));
            return {};
        }
        return refused(QString());
    }

    // Offers the key in `file`: whether it was accepted, or why it couldn't be read.
    Result<bool> logInWithKey(const QString &file)
    {
        const QString path = expandHome(file);
        const QByteArray passphrase = m_config.keyPassphrase.toUtf8();
        ssh_key raw = nullptr;
        bool encrypted = false; // libssh asked for a passphrase we don't have
        if (ssh_pki_import_privkey_file(QFile::encodeName(path).constData(),
                                        passphrase.isEmpty() ? nullptr : passphrase.constData(),
                                        &noPassphrase, &encrypted, &raw)
            != SSH_OK) {
            QString why = QObject::tr("not a private key");
            if (!QFileInfo::exists(path)) {
                why = QObject::tr("the file does not exist");
            } else if (encrypted) {
                why = QObject::tr("it is protected by a passphrase");
                m_tunnel->setNeedsPassphrase(); // the session asks for it and tries again
            } else if (!passphrase.isEmpty()) {
                why = QObject::tr("wrong passphrase, or not a private key");
            }
            return fail(sshError(DbError::Category::Auth,
                                 QObject::tr("SSH: cannot read the key file %1: %2")
                                     .arg(QDir::toNativeSeparators(path), why)));
        }
        const KeyPtr key(raw);
        return ssh_userauth_publickey(m_session.get(), nullptr, key.get()) == SSH_AUTH_SUCCESS;
    }

    void accept()
    {
        while (QTcpSocket *socket = m_server ? m_server->nextPendingConnection() : nullptr) {
            socket->setParent(this);
            if (!m_session) {
                socket->abort();
                socket->deleteLater();
                continue;
            }
            ssh_channel channel = ssh_channel_new(m_session.get());
            const QByteArray target
                = (m_config.targetHost.isEmpty() ? u"localhost"_s : m_config.targetHost).toUtf8();
            if (!channel
                || ssh_channel_open_forward(channel, target.constData(), m_config.targetPort,
                                            "127.0.0.1", socket->peerPort())
                    != SSH_OK) {
                m_tunnel->setForwardError(
                    sshError(DbError::Category::Connection,
                             QObject::tr("SSH: %1 cannot reach %2:%3: %4")
                                 .arg(hopLabel(m_hop), QString::fromUtf8(target))
                                 .arg(m_config.targetPort)
                                 .arg(lastError(m_session.get()))));
                if (channel)
                    ssh_channel_free(channel);
                socket->abort();
                socket->deleteLater();
                if (ssh_is_connected(m_session.get()) == 0)
                    lost();
                continue;
            }
            m_forwards.push_back({.socket = socket, .channel = channel});
            QObject::connect(socket, &QTcpSocket::readyRead, this,
                             [this, socket] { toServer(socket); });
            QObject::connect(socket, &QTcpSocket::disconnected, this, [this, socket] {
                toServer(socket);
                remove(socket);
            });
            toServer(socket); // bytes sent before the channel was open
        }
    }

    // Local socket → channel.
    void toServer(QTcpSocket *socket)
    {
        Forward *f = find(socket);
        if (!f)
            return;
        while (socket->bytesAvailable() > 0) {
            const QByteArray chunk = socket->read(chunkBytes);
            qsizetype done = 0;
            while (done < chunk.size()) {
                const int n = ssh_channel_write(f->channel, chunk.constData() + done,
                                                static_cast<uint32_t>(chunk.size() - done));
                if (n == SSH_ERROR) {
                    lost();
                    return;
                }
                done += n;
            }
        }
        pump(); // writing may have read data for other channels
    }

    void poll()
    {
        if (!m_event || ssh_event_dopoll(m_event, 0) == SSH_ERROR
            || ssh_is_connected(m_session.get()) == 0) {
            lost();
            return;
        }
        pump();
    }

    // Channels → local sockets: what libssh has read for each, then closed channels.
    void pump()
    {
        std::array<char, chunkBytes> buffer{};
        for (size_t i = 0; i < m_forwards.size();) {
            Forward &f = m_forwards[i];
            int n = 0;
            while ((n = ssh_channel_read_nonblocking(f.channel, buffer.data(),
                                                     static_cast<uint32_t>(buffer.size()), 0))
                   > 0)
                f.socket->write(buffer.data(), n);
            if (n == SSH_ERROR && ssh_is_connected(m_session.get()) == 0) {
                lost();
                return;
            }
            if (n == SSH_EOF || ssh_channel_is_eof(f.channel) != 0
                || ssh_channel_is_closed(f.channel) != 0) {
                closeForward(f, /*abort=*/false);
                m_forwards.erase(m_forwards.begin() + static_cast<std::ptrdiff_t>(i));
                continue;
            }
            ++i;
        }
    }

    // The SSH session dropped: every forwarded connection sees a lost connection.
    void lost()
    {
        m_tunnel->setForwardError(
            sshError(DbError::Category::Lost,
                     QObject::tr("SSH: the connection to %1 was lost").arg(hopLabel(m_hop))));
        stop();
    }

    void remove(QTcpSocket *socket)
    {
        for (auto it = m_forwards.begin(); it != m_forwards.end(); ++it) {
            if (it->socket == socket) {
                closeForward(*it, /*abort=*/false);
                m_forwards.erase(it);
                return;
            }
        }
    }

    void closeForward(Forward &f, bool abort)
    {
        if (f.channel) {
            if (ssh_channel_is_closed(f.channel) == 0) {
                ssh_channel_send_eof(f.channel);
                ssh_channel_close(f.channel);
            }
            ssh_channel_free(f.channel);
            f.channel = nullptr;
        }
        if (f.socket) {
            f.socket->disconnect(this);
            if (abort)
                f.socket->abort();
            else
                f.socket->disconnectFromHost(); // after what is still buffered for it
            f.socket->deleteLater();
            f.socket = nullptr;
        }
    }

    Forward *find(QTcpSocket *socket)
    {
        for (Forward &f : m_forwards) {
            if (f.socket == socket)
                return &f;
        }
        return nullptr;
    }

    SshTunnel *m_tunnel;
    const SshTunnelConfig &m_config;
    SshHop m_hop;
    std::optional<quint16> m_via;
    SessionPtr m_session;
    ssh_event m_event = nullptr;
    QTcpServer *m_server = nullptr;
    QSocketNotifier *m_notifier = nullptr;
    QTimer *m_keepalive = nullptr;
    std::vector<Forward> m_forwards;
};

// --- SshTunnel ---------------------------------------------------------------------------------

SshTunnel::SshTunnel(SshTunnelConfig config)
    : m_config(std::move(config))
    , m_thread(new QThread)
    , m_engine(new Engine(this, m_config))
{
    m_thread->setObjectName(u"owlsql-ssh"_s);
    m_engine->moveToThread(m_thread);
    m_thread->start();
}

SshTunnel::SshTunnel(SshTunnelConfig config, QList<SshHop> hops)
    : SshTunnel(std::move(config))
{
    m_hops = std::move(hops);
}

SshTunnel::~SshTunnel()
{
    // This hop first: its session runs over the previous hop's tunnel (m_previous, destroyed
    // after this body).
    QMetaObject::invokeMethod(
        m_engine, [e = m_engine] { e->stop(); }, Qt::BlockingQueuedConnection);
    m_thread->quit();
    m_thread->wait();
    delete m_engine;
    delete m_thread;
}

Result<quint16> SshTunnel::start()
{
    const QMutexLocker lock(&m_startMutex);
    if (!m_hops) {
        SshConfigFile config;
        if (m_config.ssh.useSshConfig) {
            const QString file = m_config.sshConfigFile.isEmpty()
                ? QDir::home().filePath(u".ssh/config"_s)
                : m_config.sshConfigFile;
            config = SshConfigFile::load(file);
        }
        Result<QList<SshHop>> hops = resolveSshRoute(m_config.ssh, config);
        if (!hops)
            return fail(hops.error());
        m_hops = std::move(*hops);
    }
    if (m_hops->size() > 1 && !previous()) {
        // The hops before the last, forwarding to the last one's SSH port.
        SshTunnelConfig inner = m_config;
        inner.targetHost = m_hops->last().host;
        inner.targetPort = m_hops->last().port;
        std::unique_ptr<SshTunnel> created(new SshTunnel(inner, m_hops->first(m_hops->size() - 1)));
        const QMutexLocker flags(&m_mutex);
        m_previous = std::move(created);
    }
    std::optional<quint16> via;
    if (SshTunnel *before = previous()) {
        const Result<quint16> port = before->start();
        if (!port)
            return fail(port.error());
        via = *port;
    }
    std::optional<Result<quint16>> result;
    const SshHop hop = m_hops->last();
    QMetaObject::invokeMethod(
        m_engine, [&] { result = m_engine->start(hop, via); }, Qt::BlockingQueuedConnection);
    if (!result)
        return fail(sshError(DbError::Category::Other, QObject::tr("SSH: the tunnel stopped")));
    if (!*result) {
        // The jump host couldn't reach this hop: its words, not "connection closed".
        if (SshTunnel *before = previous()) {
            if (std::optional<DbError> why = before->forwardError())
                return fail(*why);
        }
    }
    return *result;
}

QList<SshHop> SshTunnel::hops() const
{
    const QMutexLocker lock(&m_startMutex);
    return m_hops.value_or(QList<SshHop>{}); // every hop: the inner tunnels have the first ones
}

int SshTunnel::forwardCount() const
{
    int n = 0;
    QMetaObject::invokeMethod(
        m_engine, [&] { n = m_engine->forwardCount(); }, Qt::BlockingQueuedConnection);
    return n;
}

void SshTunnel::resetFlags()
{
    {
        const QMutexLocker lock(&m_mutex);
        m_forwardError.reset();
        m_unknownHostKey.reset();
        m_needsPassphrase = false;
    }
    if (SshTunnel *before = previous())
        before->resetFlags();
}

SshTunnel *SshTunnel::previous() const
{
    const QMutexLocker lock(&m_mutex);
    return m_previous.get();
}

std::optional<DbError> SshTunnel::forwardError() const
{
    const QMutexLocker lock(&m_mutex);
    return m_forwardError;
}

Result<ConnectionParams> SshTunnel::route(const ConnectionParams &params)
{
    resetFlags();
    const Result<quint16> port = start();
    if (!port)
        return fail(port.error());
    ConnectionParams p = params;
    p.tlsHostName = params.host.isEmpty() ? u"localhost"_s : params.host;
    p.host = u"127.0.0.1"_s;
    p.port = *port;
    return p;
}

DbError SshTunnel::routeError(const DbError &driverError)
{
    const QMutexLocker lock(&m_mutex);
    return m_forwardError.value_or(driverError);
}

void SshTunnel::setUnknownHostKey(const SshHostKey &key)
{
    const QMutexLocker lock(&m_mutex);
    m_unknownHostKey = key;
}

std::optional<SshHostKey> SshTunnel::unknownHostKey() const
{
    {
        const QMutexLocker lock(&m_mutex);
        if (m_unknownHostKey)
            return m_unknownHostKey;
    }
    const SshTunnel *before = previous();
    return before ? before->unknownHostKey() : std::nullopt;
}

void SshTunnel::setNeedsPassphrase()
{
    const QMutexLocker lock(&m_mutex);
    m_needsPassphrase = true;
}

bool SshTunnel::needsPassphrase() const
{
    {
        const QMutexLocker lock(&m_mutex);
        if (m_needsPassphrase)
            return true;
    }
    const SshTunnel *before = previous();
    return before && before->needsPassphrase();
}

void SshTunnel::setForwardError(const DbError &error)
{
    const QMutexLocker lock(&m_mutex);
    m_forwardError = error;
}

Result<SshHostKey> SshTunnel::fetchHostKey(const QString &host, quint16 port,
                                           std::chrono::seconds timeout)
{
    const SessionPtr s = newSession(host, port, {}, timeout);
    if (!s)
        return fail(sshError(DbError::Category::Other, QObject::tr("SSH: out of memory")));
    if (ssh_connect(s.get()) != SSH_OK)
        return fail(
            sshError(DbError::Category::Connection,
                     QObject::tr("SSH: cannot connect to %1: %2").arg(host, lastError(s.get()))));
    return hostKeyOf(s.get(), host, port);
}

Result<void> SshTunnel::trustHostKey(const QString &knownHostsFile, const SshHostKey &key)
{
    const auto failed = [&](const QString &why) {
        return fail(sshError(
            DbError::Category::Other,
            QObject::tr("Cannot write %1: %2").arg(QDir::toNativeSeparators(knownHostsFile), why)));
    };
    if (key.knownHostsLine.isEmpty())
        return failed(QObject::tr("no host key"));
    if (!QDir().mkpath(QFileInfo(knownHostsFile).absolutePath()))
        return failed(QObject::tr("cannot create the folder"));
    QFile file(knownHostsFile);
    if (!file.open(QIODevice::Append | QIODevice::Text))
        return failed(file.errorString());
    file.setPermissions(QFile::ReadOwner | QFile::WriteOwner);
    if (file.write(key.knownHostsLine + '\n') < 0)
        return failed(file.errorString());
    return {};
}

} // namespace owl::app
