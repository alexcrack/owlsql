// SPDX-License-Identifier: GPL-3.0-or-later
// Connection importers (decision 222) on sample files in tests/fixtures/importers: recognizing
// each format, and what each one makes of its tool's connections.
#include "importers/connectionimporter.h"
#include "importers/dbeaverimporter.h"
#include "importers/heidisqlimporter.h"

#include <QFile>
#include <QTest>

using namespace Qt::StringLiterals;
using namespace owl;
using namespace owl::app;

namespace {

QString fixture(const QString &name)
{
    return QStringLiteral(OWL_IMPORTER_FIXTURES) + u'/' + name;
}

QByteArray bytesOf(const QString &path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

// Reads a fixture with the importer that recognizes it.
ImportBundle readFixture(const QString &name, const QString &expectedImporter)
{
    const QString path = fixture(name);
    const QByteArray bytes = bytesOf(path);
    const ConnectionImporter *importer = importerFor(path, bytes);
    if (!importer || importer->id() != expectedImporter) {
        qWarning() << name << "recognized as" << (importer ? importer->id() : u"nothing"_s);
        return {};
    }
    Result<ImportBundle> bundle = importer->read(path, bytes);
    if (!bundle) {
        qWarning() << bundle.error().message;
        return {};
    }
    return *bundle;
}

const ImportedSession *byName(const ImportBundle &bundle, const QString &name)
{
    for (const ImportedSession &s : bundle.sessions) {
        if (s.info.name == name)
            return &s;
    }
    return nullptr;
}

// "Work/Clients" for a session's folder.
QString folderPath(const ImportBundle &bundle, const QString &folderId)
{
    QStringList names;
    for (QString id = folderId; !id.isEmpty();) {
        const auto it = std::ranges::find_if(bundle.folders,
                                             [&id](const FolderInfo &f) { return f.id == id; });
        if (it == bundle.folders.cend())
            break;
        names.prepend(it->name);
        id = it->parentId;
    }
    return names.join(u'/');
}

// Whether anything the bundle reports says `part`: its warnings, a session's ("name: warning")
// or a skipped entry ("name: reason").
bool warned(const ImportBundle &bundle, const QString &part)
{
    QStringList all = bundle.warnings;
    for (const ImportedSession &s : bundle.sessions) {
        for (const QString &w : s.warnings)
            all << s.info.name + u": "_s + w;
    }
    for (const SkippedEntry &e : bundle.skipped)
        all << e.name + u": "_s + e.reason;
    return std::ranges::any_of(
        all, [&part](const QString &w) { return w.contains(part, Qt::CaseInsensitive); });
}

} // namespace

class TestImporters : public QObject
{
    Q_OBJECT

private slots:
    void everyImporterIsListed()
    {
        QStringList ids;
        for (const ConnectionImporter *importer : connectionImporters()) {
            ids << importer->id();
            QVERIFY(!importer->name().isEmpty());
            QVERIFY(!importer->fileHint().isEmpty());
            QVERIFY(!importer->filePatterns().isEmpty());
        }
        for (const QString &id : {u"json"_s, u"pgpass"_s, u"mycnf"_s, u"heidisql"_s, u"pgadmin"_s,
                                  u"dbeaver"_s, u"workbench"_s})
            QVERIFY2(ids.contains(id), qPrintable(id));
        QCOMPARE(importerById(u"dbeaver"_s)->name(), u"DBeaver"_s);
        QVERIFY(!importerById(u"nope"_s));
    }

    // Each format by its content, whatever the file is called; nothing for other files.
    void recognizesFormats()
    {
        const auto idOf = [](const QString &path, const QByteArray &bytes) {
            const ConnectionImporter *i = importerFor(path, bytes);
            return i ? i->id() : QString();
        };
        QCOMPARE(idOf(u"export.txt"_s, bytesOf(fixture(u"heidisql-settings.txt"_s))),
                 u"heidisql"_s);
        QCOMPARE(idOf(u"x.json"_s, bytesOf(fixture(u"pgadmin-servers.json"_s))), u"pgadmin"_s);
        QCOMPARE(idOf(u"x.json"_s, bytesOf(fixture(u"dbeaver/data-sources.json"_s))), u"dbeaver"_s);
        QCOMPARE(idOf(u"x.xml"_s, bytesOf(fixture(u"workbench-connections.xml"_s))),
                 u"workbench"_s);
        QCOMPARE(idOf(u"x"_s, "{\"format\": \"owlsql-sessions\", \"version\": 1}"), u"json"_s);
        QCOMPARE(idOf(u"x"_s, "db:5432:app:me:pw\n"), u"pgpass"_s);
        QCOMPARE(idOf(u"x"_s, "[client]\nuser=me\n"), u"mycnf"_s);
        QCOMPARE(idOf(u"notes.txt"_s, "just some text"), QString());
        QCOMPARE(idOf(u"x.json"_s, "{\"something\": 1}"), QString());
    }

    void heidiPasswords()
    {
        QCOMPARE(decodeHeidiPassword(u"773767763E784"_s), u"s3cr:t"_s);
        QCOMPARE(decodeHeidiPassword(u""_s), QString());
        QCOMPARE(decodeHeidiPassword(u"zz1"_s), QString());
    }

    void heidiSql()
    {
        const ImportBundle b = readFixture(u"heidisql-settings.txt"_s, u"heidisql"_s);
        QCOMPARE(b.sessions.size(), 5); // MS SQL skipped

        const ImportedSession *mysql = byName(b, u"local-mysql"_s);
        QVERIFY(mysql);
        QCOMPARE(mysql->info.driverId, u"mysql"_s);
        QCOMPARE(mysql->info.importedFrom, u"heidisql"_s);
        QCOMPARE(mysql->info.params.host, u"127.0.0.1"_s);
        QCOMPARE(mysql->info.params.port, 3306);
        QCOMPARE(mysql->info.params.user, u"root"_s);
        QCOMPARE(mysql->password, u"s3cr:t"_s);
        QVERIFY(mysql->info.params.password.isEmpty()); // never kept in the params
        QCOMPARE(mysql->info.secretMode(secret::Password), SecretMode::Keychain);
        QVERIFY(mysql->info.params.database.isEmpty()); // two databases: shown ones
        QCOMPARE(mysql->info.options.visibleDatabases, (QStringList{u"shop"_s, u"crm"_s}));
        QCOMPARE(mysql->info.notes, u"Line one\nline two"_s);
        QCOMPARE(mysql->info.params.ssl.mode, SslOptions::Mode::Disable);
        QCOMPARE(folderPath(b, mysql->info.folderId), u"Work"_s);

        const ImportedSession *tunnel = byName(b, u"acme-tunnel"_s);
        QVERIFY(tunnel);
        QCOMPARE(folderPath(b, tunnel->info.folderId), u"Work/Clients"_s);
        QCOMPARE(tunnel->password, u"tunnel"_s);
        // Its tunnel: no key file, so the (decoded) password.
        QVERIFY(tunnel->info.ssh.has_value());
        const SshOptions ssh = tunnel->info.ssh.value_or(SshOptions{});
        QCOMPARE(ssh.host, u"bastion.acme.test"_s);
        QCOMPARE(ssh.port, 2222);
        QCOMPARE(ssh.user, u"deploy"_s);
        QCOMPARE(ssh.auth, SshOptions::Auth::Password);
        QCOMPARE(tunnel->sshSecret, u"jump-pw"_s);
        QCOMPARE(tunnel->info.params.host, u"10.0.0.5"_s); // as the SSH server sees it
        QVERIFY(tunnel->warnings.isEmpty());

        // PuTTY's key format: imported, with how to convert it.
        const ImportedSession *putty = byName(b, u"pg-putty"_s);
        QVERIFY(putty);
        const SshOptions puttySsh = putty->info.ssh.value_or(SshOptions{});
        QCOMPARE(puttySsh.auth, SshOptions::Auth::Key);
        QCOMPARE(puttySsh.port, 22);
        QCOMPARE(puttySsh.keyFile, u"C:\\Users\\me\\acme.ppk"_s);
        QVERIFY(putty->sshSecret.isEmpty());
        QVERIFY(warned(b, u"pg-putty: The SSH key C:\\Users\\me\\acme.ppk is in PuTTY's format"_s));

        const ImportedSession *pg = byName(b, u"pg-prod"_s);
        QVERIFY(pg);
        QCOMPARE(pg->info.driverId, u"postgres"_s);
        QCOMPARE(pg->info.params.port, 5433);
        QCOMPARE(pg->info.params.database, u"appdb"_s);
        QVERIFY(pg->password.isEmpty()); // LoginPrompt: asked every time
        QCOMPARE(pg->info.secretMode(secret::Password), SecretMode::Ask);
        QCOMPARE(pg->info.params.ssl.mode, SslOptions::Mode::Require);
        QCOMPARE(pg->info.params.ssl.caFile, u"/nonexistent/ca.pem"_s);
        QVERIFY(pg->info.folderId.isEmpty());

        const ImportedSession *lite = byName(b, u"lite"_s);
        QVERIFY(lite);
        QCOMPARE(lite->info.driverId, u"sqlite"_s);
        QCOMPARE(lite->info.params.database, u"/data/shop.db"_s);
        QVERIFY(lite->info.params.host.isEmpty());

        QVERIFY(warned(b, u"mssql: Microsoft SQL Server isn't supported"_s));
        QCOMPARE(b.folders.size(), 2);
    }

    void pgAdmin()
    {
        const ImportBundle b = readFixture(u"pgadmin-servers.json"_s, u"pgadmin"_s);
        QCOMPARE(b.sessions.size(), 2);
        QCOMPARE(b.sessions.at(0).info.name, u"Local"_s); // "1", "2", "10": by number
        QVERIFY(warned(b, u"Service only: no host"_s));

        const ImportedSession *local = byName(b, u"Local"_s);
        QCOMPARE(local->info.driverId, u"postgres"_s);
        QCOMPARE(local->info.params.host, u"localhost"_s);
        QCOMPARE(local->info.params.port, 5432);
        QCOMPARE(local->info.params.database, u"postgres"_s);
        QCOMPARE(local->info.params.user, u"postgres"_s);
        QCOMPARE(local->info.params.ssl.mode, SslOptions::Mode::Prefer);
        QCOMPARE(local->info.notes, u"dev box"_s);
        // The PassFile isn't at its path on this computer, but next to servers.json.
        QCOMPARE(local->password, u"pw-from-passfile"_s);
        QCOMPARE(folderPath(b, local->info.folderId), u"Servers"_s);

        const ImportedSession *prod = byName(b, u"Prod EU"_s);
        QCOMPARE(prod->info.params.port, 6432);
        QCOMPARE(prod->info.params.ssl.mode, SslOptions::Mode::VerifyFull); // pgAdmin 7+ style
        QCOMPARE(prod->info.params.ssl.caFile, u"/certs/root.crt"_s);
        QCOMPARE(prod->info.params.connectTimeout, std::chrono::seconds(10));
        QCOMPARE(prod->info.options.visibleDatabases, (QStringList{u"app"_s, u"reports"_s}));
        QVERIFY(prod->password.isEmpty());
        QCOMPARE(folderPath(b, prod->info.folderId), u"Production"_s);
        const SshOptions ssh = prod->info.ssh.value_or(SshOptions{});
        QCOMPARE(ssh.host, u"bastion"_s);
        QCOMPARE(ssh.port, 2200);
        QCOMPARE(ssh.user, u"deploy"_s);
        QCOMPARE(ssh.auth, SshOptions::Auth::Key);
        QCOMPARE(ssh.keyFile, u"/nonexistent/id_ed25519"_s);
        QVERIFY(warned(b, u"Prod EU: SSH key file not found: /nonexistent/id_ed25519"_s));
        QVERIFY(!local->info.ssh);
    }

    void dbeaverCredentials()
    {
        const QByteArray plain
            = decryptDBeaverCredentials(bytesOf(fixture(u"dbeaver/credentials-config.json"_s)))
                  .value_or(QByteArray());
        QVERIFY(plain.startsWith("{\"postgres-jdbc-18a1-1\""));
        QVERIFY(!decryptDBeaverCredentials("too short"));
        QVERIFY(!decryptDBeaverCredentials(QByteArray(48, 'x'))); // not DBeaver's key: bad padding
    }

    void dbeaver()
    {
        const ImportBundle b = readFixture(u"dbeaver/data-sources.json"_s, u"dbeaver"_s);
        QCOMPARE(b.sessions.size(), 5); // Oracle skipped
        QVERIFY(warned(b, u"Oracle: oracle isn't supported"_s));

        const ImportedSession *pg = byName(b, u"Acme PG"_s);
        QVERIFY(pg);
        QCOMPARE(pg->info.driverId, u"postgres"_s);
        QCOMPARE(pg->info.params.host, u"pg.acme.test"_s);
        QCOMPARE(pg->info.params.port, 5432);
        QCOMPARE(pg->info.params.database, u"acme"_s);
        QCOMPARE(pg->info.params.user, u"acme_admin"_s); // from credentials-config.json
        QCOMPARE(pg->password, u"acme-pw"_s);
        QCOMPARE(pg->info.safetyLevel, SafetyLevel::Prod);
        QVERIFY(pg->info.options.readOnly);
        QCOMPARE(pg->info.notes, u"Acme's main DB"_s);
        QCOMPARE(pg->info.options.startupScript,
                 u"SET search_path TO sales;\nSET timezone TO 'UTC'"_s);
        QCOMPARE(pg->info.options.defaultDatabase, u"acme"_s);
        QCOMPARE(pg->info.options.defaultSchema, u"sales"_s);
        QCOMPARE(folderPath(b, pg->info.folderId), u"Clients/Acme"_s);

        // Configured by URL; the password isn't saved in DBeaver, so it isn't taken.
        const ImportedSession *mysql = byName(b, u"Local MySQL"_s);
        QVERIFY(mysql);
        QCOMPARE(mysql->info.driverId, u"mysql"_s);
        QCOMPARE(mysql->info.params.host, u"127.0.0.1"_s);
        QCOMPARE(mysql->info.params.port, 3307);
        QCOMPARE(mysql->info.params.database, u"shop"_s);
        QCOMPARE(mysql->info.params.user, u"root"_s);
        QVERIFY(mysql->password.isEmpty());
        QCOMPARE(mysql->info.safetyLevel, SafetyLevel::Dev);
        QVERIFY(mysql->info.folderId.isEmpty());

        const ImportedSession *maria = byName(b, u"Maria"_s);
        QCOMPARE(maria->info.driverId, u"mysql"_s);
        QCOMPARE(maria->info.safetyLevel, SafetyLevel::Staging);
        // Its tunnel: password login, user and password from credentials-config.json.
        const SshOptions ssh = maria->info.ssh.value_or(SshOptions{});
        QCOMPARE(ssh.host, u"jump.test"_s);
        QCOMPARE(ssh.port, 2222);
        QCOMPARE(ssh.user, u"jump"_s);
        QCOMPARE(ssh.auth, SshOptions::Auth::Password);
        QCOMPARE(maria->sshSecret, u"jump-pw"_s);
        QVERIFY(!pg->info.ssh);

        // An older file: the user in the handler; a key, its passphrase not saved.
        const ImportedSession *viaKey = byName(b, u"Acme PG via key"_s);
        QVERIFY(viaKey);
        const SshOptions key = viaKey->info.ssh.value_or(SshOptions{});
        QCOMPARE(key.host, u"bastion.acme.test"_s);
        QCOMPARE(key.port, 22);
        QCOMPARE(key.user, u"ops"_s);
        QCOMPARE(key.auth, SshOptions::Auth::Key);
        QCOMPARE(key.keyFile, u"/nonexistent/acme_key"_s);
        QVERIFY(viaKey->sshSecret.isEmpty());
        QVERIFY(warned(b, u"Acme PG via key: SSH key file not found"_s));

        const ImportedSession *lite = byName(b, u"Local file"_s);
        QCOMPARE(lite->info.driverId, u"sqlite"_s);
        QCOMPARE(lite->info.params.database, u"/data/local.db"_s);
    }

    void workbench()
    {
        const ImportBundle b = readFixture(u"workbench-connections.xml"_s, u"workbench"_s);
        QCOMPARE(b.sessions.size(), 3);

        const ImportedSession &local = b.sessions.at(0);
        QCOMPARE(local.info.name, u"Local instance 3306"_s);
        QCOMPARE(local.info.driverId, u"mysql"_s);
        QCOMPARE(local.info.params.host, u"127.0.0.1"_s);
        QCOMPARE(local.info.params.port, 3306);
        QCOMPARE(local.info.params.database, u"shop"_s);
        QCOMPARE(local.info.params.user, u"root"_s);
        QCOMPARE(local.info.params.ssl.mode, SslOptions::Mode::Require);
        QCOMPARE(local.info.params.ssl.caFile, u"/etc/ssl/ca.pem"_s);
        QCOMPARE(local.info.secretMode(secret::Password), SecretMode::Ask);

        const ImportedSession &orders = b.sessions.at(1);
        QCOMPARE(orders.info.name, u"Orders DB"_s);
        QCOMPARE(folderPath(b, orders.info.folderId), u"Production"_s);
        QCOMPARE(orders.info.params.host, u"10.0.0.5"_s);
        const SshOptions ssh = orders.info.ssh.value_or(SshOptions{});
        QCOMPARE(ssh.host, u"bastion"_s);
        QCOMPARE(ssh.port, 2022);
        QCOMPARE(ssh.user, u"ops"_s);
        QCOMPARE(ssh.auth, SshOptions::Auth::Password); // asked: it's in Workbench's keychain
        QVERIFY(orders.sshSecret.isEmpty());
        QVERIFY(orders.warnings.isEmpty());
        QVERIFY(!local.info.ssh);

        const ImportedSession &socket = b.sessions.at(2);
        QCOMPARE(socket.info.params.transport, ConnectionParams::Transport::Socket);
        QCOMPARE(socket.info.params.socketPath, u"/var/run/mysqld/mysqld.sock"_s);
        QCOMPARE(socket.info.params.ssl.mode, SslOptions::Mode::Disable);
    }

    void brokenFiles()
    {
        const ConnectionImporter *dbeaver = importerById(u"dbeaver"_s);
        QVERIFY(!dbeaver->read({}, "{not json"));
        QVERIFY(!dbeaver->read({}, "{\"connections\": {}}"));
        QVERIFY(!importerById(u"pgadmin"_s)->read({}, "{\"Servers\": {}}"));
        QVERIFY(!importerById(u"workbench"_s)->read({}, "<data><broken"));
        QVERIFY(!importerById(u"workbench"_s)->read({}, "<data/>"));
        QVERIFY(!importerById(u"heidisql"_s)->read({}, "nothing here"));
    }
};

QTEST_MAIN(TestImporters)
#include "tst_importers.moc"
