// SPDX-License-Identifier: GPL-3.0-or-later
#include "importers/dbeaverimporter.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QStandardPaths>

#include <array>
#include <memory>
#include <openssl/evp.h>

using namespace Qt::StringLiterals;

namespace owl::app {

namespace {

// DBeaver's built-in key for credentials-config.json (AES-128-CBC, the IV first).
constexpr std::array<unsigned char, 16> credentialsKey{
    0xba, 0xbb, 0x4a, 0x9f, 0x77, 0x4a, 0xb8, 0x53, 0xc9, 0x6c, 0x2d, 0x65, 0x3d, 0xfe, 0x54, 0x4a};
constexpr int ivSize = 16;

struct Credentials
{
    QString user;
    QString password;
    // The SSH tunnel's ("network/ssh_tunnel"): its password, or the key's passphrase.
    QString sshUser;
    QString sshPassword;
};

// handlers.ssh_tunnel: "properties" has host, port, authType (PASSWORD, PUBLIC_KEY, AGENT) and
// keyPath; the user and password are in credentials-config.json, or in the handler in older
// files.
void readTunnel(ImportedSession &s, const QJsonObject &handler, const Credentials &stored)
{
    const QJsonObject props = handler.value(u"properties"_s).toObject();
    SshOptions ssh;
    ssh.host = props.value(u"host"_s).toString();
    ssh.port = static_cast<quint16>(props.value(u"port"_s).toVariant().toUInt());
    ssh.user = !stored.sshUser.isEmpty()
        ? stored.sshUser
        : handler.value(u"user"_s).toString(props.value(u"user"_s).toString());
    const QString auth = props.value(u"authType"_s).toString();
    if (auth == u"PUBLIC_KEY") {
        ssh.auth = SshOptions::Auth::Key;
        ssh.keyFile = props.value(u"keyPath"_s).toString();
    } else if (auth == u"AGENT") {
        ssh.auth = SshOptions::Auth::Agent;
    } else {
        ssh.auth = SshOptions::Auth::Password;
    }
    QString secret;
    if (handler.value(u"save-password"_s).toBool() && ssh.auth != SshOptions::Auth::Agent)
        secret = !stored.sshPassword.isEmpty() ? stored.sshPassword
                                               : handler.value(u"password"_s).toString();
    importing::setTunnel(s, std::move(ssh), secret);
}

// The driver OwlSql opens a DBeaver connection with, "" if none.
QString driverOf(const QString &provider, const QString &driver)
{
    const QString both = (provider + u' ' + driver).toLower();
    if (both.contains(u"sqlite"))
        return u"sqlite"_s;
    if (provider == u"postgresql" && (driver.isEmpty() || driver.startsWith(u"postgres")))
        return u"postgres"_s;
    if (provider == u"mysql" || both.contains(u"mariadb"))
        return u"mysql"_s;
    return {};
}

SafetyLevel levelOf(const QString &type)
{
    if (type == u"prod")
        return SafetyLevel::Prod;
    if (type == u"test")
        return SafetyLevel::Staging;
    return SafetyLevel::Dev;
}

// Host, port and database from a JDBC URL, for connections configured by URL.
void fromUrl(const QString &url, ConnectionParams &p)
{
    static const QRegularExpression server(
        u"^jdbc:(?:postgresql|mysql|mariadb)://([^/:?;]+)(?::(\\d+))?(?:/([^?;]*))?"_s);
    static const QRegularExpression file(u"^jdbc:sqlite:(.+)$"_s);
    if (const QRegularExpressionMatch m = file.match(url); m.hasMatch()) {
        p.database = m.captured(1);
        return;
    }
    if (const QRegularExpressionMatch m = server.match(url); m.hasMatch()) {
        p.host = m.captured(1);
        p.port = static_cast<quint16>(m.captured(2).toUInt());
        p.database = m.captured(3);
    }
}

} // namespace

std::optional<QByteArray> decryptDBeaverCredentials(const QByteArray &encrypted)
{
    if (encrypted.size() <= ivSize)
        return std::nullopt;
    const std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)> ctx(EVP_CIPHER_CTX_new(),
                                                                              EVP_CIPHER_CTX_free);
    const auto *iv = reinterpret_cast<const unsigned char *>(encrypted.constData());
    if (!ctx
        || EVP_DecryptInit_ex(ctx.get(), EVP_aes_128_cbc(), nullptr, credentialsKey.data(), iv)
            != 1)
        return std::nullopt;
    const QByteArray cipher = encrypted.mid(ivSize);
    QByteArray plain(cipher.size() + ivSize, Qt::Uninitialized);
    int written = 0;
    int last = 0;
    auto *out = reinterpret_cast<unsigned char *>(plain.data());
    if (EVP_DecryptUpdate(ctx.get(), out, &written,
                          reinterpret_cast<const unsigned char *>(cipher.constData()),
                          static_cast<int>(cipher.size()))
            != 1
        || EVP_DecryptFinal_ex(ctx.get(), out + written, &last) != 1)
        return std::nullopt;
    plain.resize(written + last);
    return plain;
}

QString DBeaverImporter::id() const
{
    return u"dbeaver"_s;
}

QString DBeaverImporter::name() const
{
    return QObject::tr("DBeaver");
}

QStringList DBeaverImporter::filePatterns() const
{
    return {u"data-sources*.json"_s};
}

QString DBeaverImporter::fileHint() const
{
    return QObject::tr("data-sources.json in DBeaverData/workspace6/General/.dbeaver");
}

bool DBeaverImporter::recognizes(const QString &path, const QByteArray &bytes) const
{
    return QFileInfo(path).fileName().startsWith(u"data-sources")
        || (bytes.trimmed().startsWith('{') && bytes.contains("\"connections\"")
            && bytes.contains("\"provider\""));
}

QStringList DBeaverImporter::defaultFiles() const
{
    const QString workspace = u"DBeaverData/workspace6/General/.dbeaver/data-sources.json"_s;
#if defined(Q_OS_WIN)
    return {QDir(qEnvironmentVariable("APPDATA")).filePath(workspace)};
#elif defined(Q_OS_MACOS)
    return {QDir::home().filePath(u"Library/"_s + workspace)};
#else
    return {QDir(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation))
                .filePath(workspace)};
#endif
}

Result<ImportBundle> DBeaverImporter::read(const QString &path, const QByteArray &bytes) const
{
    QJsonParseError error;
    const QJsonDocument doc = QJsonDocument::fromJson(bytes, &error);
    if (error.error != QJsonParseError::NoError)
        return fail(DbError::Category::Other,
                    QObject::tr("Not a JSON document: %1").arg(error.errorString()));
    const QJsonObject connections = doc.object().value(u"connections"_s).toObject();
    if (connections.isEmpty())
        return fail(DbError::Category::Other, QObject::tr("No DBeaver connections in this file"));

    ImportBundle bundle;
    // User names and passwords, by connection id.
    QHash<QString, Credentials> credentials;
    if (const QString file = importing::sibling(path, u"credentials-config.json"_s);
        !file.isEmpty()) {
        QFile f(file);
        const std::optional<QByteArray> plain
            = f.open(QIODevice::ReadOnly) ? decryptDBeaverCredentials(f.readAll()) : std::nullopt;
        if (plain) {
            const QJsonObject all = QJsonDocument::fromJson(*plain).object();
            for (auto it = all.begin(); it != all.end(); ++it) {
                const QJsonObject entry = it.value().toObject();
                const QJsonObject c = entry.value(u"#connection"_s).toObject();
                const QJsonObject ssh = entry.value(u"network/ssh_tunnel"_s).toObject();
                credentials.insert(it.key(),
                                   {.user = c.value(u"user"_s).toString(),
                                    .password = c.value(u"password"_s).toString(),
                                    .sshUser = ssh.value(u"user"_s).toString(),
                                    .sshPassword = ssh.value(u"password"_s).toString()});
            }
        } else {
            bundle.warnings << QObject::tr("credentials-config.json couldn't be read (a "
                                           "secure-storage password?): user names and passwords "
                                           "are left out");
        }
    }

    for (auto it = connections.begin(); it != connections.end(); ++it) {
        const QJsonObject c = it.value().toObject();
        const QJsonObject config = c.value(u"configuration"_s).toObject();
        const QString name = c.value(u"name"_s).toString(it.key());
        ConnectionParams p;
        p.driverId = driverOf(c.value(u"provider"_s).toString(), c.value(u"driver"_s).toString());
        if (p.driverId.isEmpty()) {
            bundle.skipped.append(
                {.name = name,
                 .reason
                 = QObject::tr("%1 isn't supported").arg(c.value(u"provider"_s).toString())});
            continue;
        }
        p.host = config.value(u"host"_s).toString();
        p.port = static_cast<quint16>(config.value(u"port"_s).toVariant().toUInt());
        p.database = config.value(u"database"_s).toString();
        if (p.host.isEmpty() && p.database.isEmpty())
            fromUrl(config.value(u"url"_s).toString(), p);
        if (p.driverId == u"sqlite") {
            p.host.clear();
            p.port = 0;
        }
        const Credentials stored = credentials.value(it.key());
        p.user = stored.user.isEmpty() ? config.value(u"user"_s).toString() : stored.user;
        if (c.value(u"save-password"_s).toBool())
            p.password = stored.password.isEmpty() ? config.value(u"password"_s).toString()
                                                   : stored.password;
        const QJsonObject tunnel
            = config.value(u"handlers"_s).toObject().value(u"ssh_tunnel"_s).toObject();
        const bool sqlite = p.driverId == u"sqlite";

        ImportedSession s = importing::session(std::move(p), name, id());
        if (tunnel.value(u"enabled"_s).toBool() && !sqlite)
            readTunnel(s, tunnel, stored);
        s.info.safetyLevel = levelOf(config.value(u"type"_s).toString());
        s.info.notes = c.value(u"description"_s).toString();
        s.info.options.readOnly = c.value(u"read-only"_s).toBool();
        const QJsonObject bootstrap = config.value(u"bootstrap"_s).toObject();
        QStringList init;
        for (const auto &q : bootstrap.value(u"initQueries"_s).toArray())
            init << q.toString();
        s.info.options.startupScript = init.join(u";\n"_s);
        s.info.options.defaultDatabase = bootstrap.value(u"defaultCatalog"_s).toString();
        s.info.options.defaultSchema = bootstrap.value(u"defaultSchema"_s).toString();
        s.info.folderId = importing::folderFor(
            bundle, u"dbeaver:"_s, c.value(u"folder"_s).toString().split(u'/', Qt::SkipEmptyParts));
        bundle.sessions.append(std::move(s));
    }
    return bundle;
}

} // namespace owl::app
