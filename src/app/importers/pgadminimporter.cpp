// SPDX-License-Identifier: GPL-3.0-or-later
#include "importers/pgadminimporter.h"

#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

using namespace Qt::StringLiterals;

namespace owl::app {

namespace {

// pgAdmin 7+ keeps libpq's parameters in ConnectionParameters; older exports at the top level.
QString setting(const QJsonObject &server, QStringView oldKey, QStringView libpqKey)
{
    const QJsonValue value = server.value(u"ConnectionParameters"_s).toObject().value(libpqKey);
    if (!value.isUndefined() && !value.isNull())
        return value.toVariant().toString();
    return server.value(oldKey).toVariant().toString();
}

// The password for `p` in a libpq password file, "" if none.
QString passwordFrom(const QString &passFile, const ConnectionParams &p)
{
    QFile f(passFile);
    if (passFile.isEmpty() || !f.open(QIODevice::ReadOnly))
        return {};
    const ImportBundle entries = importPgpass(QString::fromUtf8(f.readAll()));
    for (const ImportedSession &e : entries.sessions) {
        const ConnectionParams &q = e.info.params;
        const bool host = q.host == p.host || (q.host.isEmpty() && q.socketPath == p.socketPath);
        const bool port = q.port == 0 || q.port == p.port;
        const bool database = q.database.isEmpty() || q.database == p.database;
        if (host && port && database && q.user == p.user)
            return e.password;
    }
    return {};
}

} // namespace

QString PgAdminImporter::id() const
{
    return u"pgadmin"_s;
}

QString PgAdminImporter::name() const
{
    return QObject::tr("pgAdmin 4");
}

QStringList PgAdminImporter::filePatterns() const
{
    return {u"*.json"_s};
}

QString PgAdminImporter::fileHint() const
{
    return QObject::tr("servers.json from Tools → Import/Export Servers in pgAdmin");
}

bool PgAdminImporter::recognizes(const QString &path, const QByteArray &bytes) const
{
    Q_UNUSED(path)
    return bytes.trimmed().startsWith('{') && bytes.contains("\"Servers\"");
}

Result<ImportBundle> PgAdminImporter::read(const QString &path, const QByteArray &bytes) const
{
    QJsonParseError error;
    const QJsonDocument doc = QJsonDocument::fromJson(bytes, &error);
    if (error.error != QJsonParseError::NoError)
        return fail(DbError::Category::Other,
                    QObject::tr("Not a JSON document: %1").arg(error.errorString()));
    const QJsonObject servers = doc.object().value(u"Servers"_s).toObject();
    if (servers.isEmpty())
        return fail(DbError::Category::Other, QObject::tr("No pgAdmin servers in this file"));

    ImportBundle bundle;
    // Keys are "1", "2"…: in that order, not as text.
    QStringList keys = servers.keys();
    std::ranges::sort(keys, [](const QString &a, const QString &b) {
        return a.toInt() != b.toInt() ? a.toInt() < b.toInt() : a < b;
    });
    for (const QString &key : std::as_const(keys)) {
        const QJsonObject server = servers.value(key).toObject();
        const QString name = server.value(u"Name"_s).toString();
        QString host = server.value(u"Host"_s).toString();
        if (host.isEmpty())
            host = setting(server, u"HostAddr", u"hostaddr");
        if (host.isEmpty()) {
            bundle.skipped.append(
                {.name = name, .reason = QObject::tr("No host (a pg_service.conf service?)")});
            continue;
        }
        ConnectionParams p;
        p.driverId = u"postgres"_s;
        if (host.startsWith(u'/')) {
            p.transport = ConnectionParams::Transport::Socket;
            p.socketPath = host;
        } else {
            p.host = host;
        }
        p.port = static_cast<quint16>(server.value(u"Port"_s).toInt());
        p.database = server.value(u"MaintenanceDB"_s).toString();
        p.user = server.value(u"Username"_s).toString();
        if (const auto mode = sslModeFromName(setting(server, u"SSLMode", u"sslmode")))
            p.ssl.mode = *mode;
        else if (setting(server, u"SSLMode", u"sslmode") == u"allow")
            p.ssl.mode = SslOptions::Mode::Prefer;
        p.ssl.caFile = setting(server, u"SSLRootCert", u"sslrootcert");
        p.ssl.certFile = setting(server, u"SSLCert", u"sslcert");
        p.ssl.keyFile = setting(server, u"SSLKey", u"sslkey");
        if (const int timeout = setting(server, u"ConnectTimeout", u"connect_timeout").toInt();
            timeout > 0)
            p.connectTimeout = std::chrono::seconds(timeout);

        // pgAdmin doesn't export passwords; a password file it was told about may have one.
        QString passFile = setting(server, u"PassFile", u"passfile");
        if (!passFile.isEmpty() && !QFile::exists(passFile))
            passFile = importing::sibling(path, QFileInfo(passFile).fileName());
        p.password = passwordFrom(passFile, p);

        ImportedSession s = importing::session(std::move(p), name, id());
        if (server.value(u"UseSSHTunnel"_s).toInt() != 0
            && s.info.params.transport != ConnectionParams::Transport::Socket) {
            // TunnelAuthentication: 0 password, 1 identity file. No password is exported.
            SshOptions ssh;
            ssh.host = server.value(u"TunnelHost"_s).toString();
            ssh.port = static_cast<quint16>(server.value(u"TunnelPort"_s).toVariant().toUInt());
            ssh.user = server.value(u"TunnelUsername"_s).toString();
            if (server.value(u"TunnelAuthentication"_s).toVariant().toInt() == 1) {
                ssh.auth = SshOptions::Auth::Key;
                ssh.keyFile = server.value(u"TunnelIdentityFile"_s).toString();
            } else {
                ssh.auth = SshOptions::Auth::Password;
            }
            importing::setTunnel(s, std::move(ssh));
        }
        s.info.notes = server.value(u"Comment"_s).toString();
        // "db1 db2" (pgAdmin 4 also took commas).
        static const QRegularExpression separators(u"[\\s,]+"_s);
        s.info.options.visibleDatabases
            = server.value(u"DBRestriction"_s).toString().split(separators, Qt::SkipEmptyParts);
        const QString group = server.value(u"Group"_s).toString();
        s.info.folderId = importing::folderFor(bundle, u"pgadmin:"_s, {group});
        bundle.sessions.append(std::move(s));
    }
    return bundle;
}

} // namespace owl::app
