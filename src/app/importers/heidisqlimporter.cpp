// SPDX-License-Identifier: GPL-3.0-or-later
#include "importers/heidisqlimporter.h"

#include <QFile>
#include <QFileInfo>

using namespace Qt::StringLiterals;

namespace owl::app {

namespace {

constexpr QLatin1StringView separator("<|||>");
constexpr QLatin1StringView newline("<{{{><}}}>");

// HeidiSQL's network types (TNetType) that OwlSql can open.
enum NetType : quint8 {
    MySqlTcp = 0,
    MySqlNamedPipe = 1,
    MySqlSsh = 2,
    PgSqlTcp = 8,
    PgSqlSsh = 9,
    SQLite = 10,
    ProxySqlAdmin = 11,
};

QString netTypeName(int type)
{
    if (type >= 3 && type <= 7)
        return QObject::tr("Microsoft SQL Server");
    if (type == 12 || type == 13)
        return QObject::tr("InterBase");
    if (type == 14 || type == 15)
        return QObject::tr("Firebird");
    if (type == MySqlNamedPipe)
        return QObject::tr("MySQL over a named pipe");
    return QObject::tr("network type %1").arg(type);
}

} // namespace

// HeidiSQL's password obfuscation: every character + a salt (the last digit), as two hex digits.
QString decodeHeidiPassword(const QString &encoded)
{
    if (encoded.size() < 3)
        return {};
    const int salt = encoded.back().digitValue();
    if (salt < 0)
        return {};
    QString out;
    for (qsizetype i = 0; i + 1 < encoded.size() - 1; i += 2) {
        bool ok = false;
        int c = encoded.mid(i, 2).toInt(&ok, 16);
        if (!ok)
            return {};
        c -= salt;
        if (c < 0)
            c += 255;
        out += QChar(c);
    }
    return out;
}

QString HeidiSqlImporter::id() const
{
    return u"heidisql"_s;
}

QString HeidiSqlImporter::name() const
{
    return QObject::tr("HeidiSQL");
}

QStringList HeidiSqlImporter::filePatterns() const
{
    return {u"*.txt"_s};
}

QString HeidiSqlImporter::fileHint() const
{
    return QObject::tr("File → Export settings in HeidiSQL, or its portable_settings.txt");
}

bool HeidiSqlImporter::recognizes(const QString &path, const QByteArray &bytes) const
{
    Q_UNUSED(path)
    return bytes.contains("<|||>") && bytes.contains("Servers\\");
}

Result<ImportBundle> HeidiSqlImporter::read(const QString &path, const QByteArray &bytes) const
{
    Q_UNUSED(path)
    // node path ("Work\\local") → key → value, in file order.
    QStringList order;
    QHash<QString, QHash<QString, QString>> nodes;
    for (QString line : QString::fromUtf8(bytes).split(u'\n')) {
        if (line.endsWith(u'\r'))
            line.chop(1);
        const qsizetype first = line.indexOf(separator);
        const qsizetype second = first < 0 ? -1 : line.indexOf(separator, first + separator.size());
        if (second < 0)
            continue;
        const QString key = line.left(first);
        if (!key.startsWith(u"Servers\\"))
            continue;
        const qsizetype slash = key.lastIndexOf(u'\\');
        const QString node = key.mid(8, slash - 8);
        if (node.isEmpty() || slash <= 8)
            continue;
        if (!nodes.contains(node))
            order << node;
        nodes[node].insert(key.mid(slash + 1),
                           line.mid(second + separator.size()).replace(newline, u"\n"_s));
    }
    if (order.isEmpty())
        return fail(DbError::Category::Other, QObject::tr("No HeidiSQL sessions in this file"));

    ImportBundle bundle;
    for (const QString &node : std::as_const(order)) {
        const QHash<QString, QString> &v = nodes[node];
        if (v.value(u"Folder"_s) == u"1")
            continue;
        if (!v.contains(u"Host"_s) && !v.contains(u"NetType"_s))
            continue;
        QStringList segments = node.split(u'\\');
        const QString sessionName = segments.takeLast();
        const int netType = v.value(u"NetType"_s, u"0"_s).toInt();

        ConnectionParams p;
        QString note;
        switch (netType) {
        case MySqlTcp:
        case MySqlSsh:
        case ProxySqlAdmin:
            p.driverId = u"mysql"_s;
            break;
        case PgSqlTcp:
        case PgSqlSsh:
            p.driverId = u"postgres"_s;
            break;
        case SQLite:
            p.driverId = u"sqlite"_s;
            break;
        default:
            bundle.skipped.append(
                {.name = sessionName,
                 .reason = QObject::tr("%1 isn't supported").arg(netTypeName(netType))});
            continue;
        }
        const bool tunnel = netType == MySqlSsh || netType == PgSqlSsh;

        const QStringList databases = v.value(u"Databases"_s).split(u';', Qt::SkipEmptyParts);
        if (p.driverId == u"sqlite") {
            // The database file(s) are in Host; OwlSql opens the first.
            const QStringList files = v.value(u"Host"_s).split(u';', Qt::SkipEmptyParts);
            p.database = files.value(0).trimmed();
        } else {
            p.host = v.value(u"Host"_s);
            p.port = static_cast<quint16>(v.value(u"Port"_s).toUInt());
            p.user = v.value(u"User"_s);
            if (v.value(u"LoginPrompt"_s) != u"1")
                p.password = decodeHeidiPassword(v.value(u"Password"_s));
            if (databases.size() == 1 || p.driverId == u"postgres")
                p.database = databases.value(0).trimmed();
            const QString ssl = v.value(u"SSL_Active"_s);
            if (ssl == u"0") {
                p.ssl.mode = SslOptions::Mode::Disable;
            } else if (!ssl.isEmpty()) {
                p.ssl.mode = SslOptions::Mode::Require;
                p.ssl.caFile = v.value(u"SSL_CA"_s);
                p.ssl.certFile = v.value(u"SSL_Cert"_s);
                p.ssl.keyFile = v.value(u"SSL_Key"_s);
            }
        }
        ImportedSession s = importing::session(std::move(p), sessionName, id());
        if (tunnel) {
            // HeidiSQL runs plink: a key file (often PuTTY's .ppk), else the password, else
            // Pageant — the agent here.
            SshOptions ssh;
            ssh.host = v.value(u"SSHtunnelHost"_s);
            ssh.port = static_cast<quint16>(v.value(u"SSHtunnelHostPort"_s).toUInt());
            ssh.user = v.value(u"SSHtunnelUser"_s);
            ssh.keyFile = v.value(u"SSHtunnelPrivateKey"_s);
            const QString password = decodeHeidiPassword(v.value(u"SSHtunnelPassword"_s));
            if (!ssh.keyFile.isEmpty())
                ssh.auth = SshOptions::Auth::Key;
            else if (!password.isEmpty())
                ssh.auth = SshOptions::Auth::Password;
            const QString secret = ssh.auth == SshOptions::Auth::Password ? password : QString();
            importing::setTunnel(s, std::move(ssh), secret);
        }
        if (databases.size() > 1)
            s.info.options.visibleDatabases = databases;
        s.info.notes = v.value(u"Comment"_s);
        if (const QString script = v.value(u"StartupScriptFilename"_s); !script.isEmpty()) {
            QFile f(script);
            if (f.open(QIODevice::ReadOnly))
                s.info.options.startupScript = QString::fromUtf8(f.readAll());
            else
                s.warnings << QObject::tr("Startup script not found: %1").arg(script);
        }
        s.info.folderId = importing::folderFor(bundle, u"heidisql:"_s, segments);
        bundle.sessions.append(std::move(s));
    }
    return bundle;
}

} // namespace owl::app
