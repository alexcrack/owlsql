// SPDX-License-Identifier: GPL-3.0-or-later
// SessionManager (the Welcome tab's backend, M1.9b): drafts ⇄ sessions with password modes,
// validation, URL drafts, the list model, import preview / apply, export, Test, open / close.
#include "appdatabase.h"
#include "fakedriver.h"
#include "owl/core/driverregistry.h"
#include "pgdriver.h"
#include "secretstore.h"
#include "sessionlistmodel.h"
#include "sessionmanager.h"
#include "sessionstore.h"
#include "sqlitedriver.h"

#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

using namespace Qt::StringLiterals;
using namespace owl;
using namespace owl::app;

class TestSessionManager : public QObject
{
    Q_OBJECT

    QTemporaryDir m_dir;
    std::unique_ptr<AppDatabase> m_db;
    std::unique_ptr<SessionStore> m_store;
    DriverRegistry m_drivers;
    MemorySecretStore m_secrets;
    std::unique_ptr<SessionManager> m_manager;

    QVariantMap draftFor(const QString &driver, const QString &name, const QVariantMap &values)
    {
        QVariantMap d = m_manager->newDraft(driver);
        d.insert(u"name"_s, name);
        QVariantMap v = d.value(u"values"_s).toMap();
        v.insert(values);
        d.insert(u"values"_s, v);
        return d;
    }

    void readStored(const QString &id, QString &value, QLatin1StringView name = secret::Password)
    {
        value = u"<none>"_s;
        bool done = false;
        m_secrets.read(id, name, [&](const SecretStore::Outcome &o) {
            value = o.ok ? o.value : u"<none>"_s;
            done = true;
        });
        QVERIFY(QTest::qWaitFor([&] { return done; }));
    }

    SessionInfo stored(const QString &id) const
    {
        return m_store->session(id).value_or(SessionInfo{});
    }

    QString storedPassword(const QString &id)
    {
        QString value;
        readStored(id, value);
        return value;
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_drivers.add(std::make_shared<sqlite::SqliteDriver>()));
        QVERIFY(m_drivers.add(std::make_shared<postgres::PgDriver>()));
        QVERIFY(m_drivers.add(std::make_shared<test::FakeDriver>()));
    }

    void init()
    {
        static int n = 0;
        m_db = std::make_unique<AppDatabase>(u"manager-%1"_s.arg(++n));
        QString error;
        QVERIFY(m_db->open(m_dir.filePath(u"m%1.db"_s.arg(n)), m_dir.filePath(u"b"_s), &error));
        m_store = std::make_unique<SessionStore>(m_db->database());
        m_manager = std::make_unique<SessionManager>(m_store.get(), &m_drivers, &m_secrets);
    }

    void cleanup()
    {
        m_manager.reset();
        m_store.reset();
        m_db.reset();
    }

    void draftsRoundTripWithPasswords()
    {
        QCOMPARE(m_manager->drivers().first().toMap().value(u"id"_s).toString(), u"postgres"_s);
        const QVariantList form = m_manager->form(u"fake"_s);
        QCOMPARE(form.size(), 2);
        QCOMPARE(form.at(1).toMap().value(u"type"_s).toString(), u"integer"_s);

        QVariantMap d = draftFor(u"fake"_s, u"dev box"_s, {{u"host"_s, u"db.local"_s}});
        d.insert(u"level"_s, u"staging"_s);
        d.insert(u"startupScript"_s, u"update 1"_s);
        // The fake form has no password field: the mode is "none".
        const QVariantMap r = m_manager->save(d);
        QVERIFY2(r.value(u"ok"_s).toBool(), qPrintable(r.value(u"error"_s).toString()));
        const QString id = r.value(u"id"_s).toString();
        const QVariantMap back = m_manager->draft(id);
        QCOMPARE(back.value(u"name"_s).toString(), u"dev box"_s);
        QCOMPARE(back.value(u"level"_s).toString(), u"staging"_s);
        QCOMPARE(back.value(u"startupScript"_s).toString(), u"update 1"_s);
        QCOMPARE(back.value(u"values"_s).toMap().value(u"host"_s).toString(), u"db.local"_s);
        QCOMPARE(stored(id).secretMode(secret::Password), SecretMode::None);
        QCOMPARE(m_manager->model()->rowCount(), 1);
    }

    void validation()
    {
        QVariantMap d = m_manager->newDraft(u"fake"_s);
        const QVariantMap errors = m_manager->validate(d);
        QVERIFY(errors.contains(u"name"_s));
        QVERIFY(errors.contains(u"host"_s));
        QVERIFY(!m_manager->save(d).value(u"ok"_s).toBool());
        QCOMPARE(m_store->sessions().size(), 0);

        d = draftFor(u"fake"_s, u"x"_s, {{u"host"_s, u"h"_s}, {u"option.speed"_s, 99}});
        QVERIFY(m_manager->validate(d).contains(u"option.speed"_s));
    }

    // The SSH tab (ssh-tunnels.md §5): draft.ssh ⇄ SessionInfo::ssh, validation, "via".
    void sshDrafts()
    {
        QVariantMap d = draftFor(u"fake"_s, u"tunneled"_s, {{u"host"_s, u"db.internal"_s}});
        QVERIFY(
            !m_manager->newDraft(u"fake"_s).value(u"ssh"_s).toMap().value(u"enabled"_s).toBool());
        d.insert(u"ssh"_s, QVariantMap{{u"enabled"_s, true}, {u"auth"_s, u"key"_s}});
        QVariantMap errors = m_manager->validate(d);
        QVERIFY(errors.contains(u"ssh.host"_s));
        QVERIFY(errors.contains(u"ssh.keyFile"_s));

        d.insert(u"ssh"_s,
                 QVariantMap{{u"enabled"_s, true},
                             {u"host"_s, u" bastion "_s},
                             {u"port"_s, 2222},
                             {u"user"_s, u"deploy"_s},
                             {u"auth"_s, u"key"_s},
                             {u"keyFile"_s, u"~/.ssh/id_ed25519"_s}});
        QVERIFY(m_manager->validate(d).isEmpty());

        // Jump hosts and ~/.ssh/config (§3.1, §3.2): kept, and checked.
        QVariantMap jumps = d.value(u"ssh"_s).toMap();
        jumps.insert(u"proxyJump"_s, u"ops@jump:2200, bad host"_s);
        jumps.insert(u"useSshConfig"_s, true);
        d.insert(u"ssh"_s, jumps);
        QVERIFY(m_manager->validate(d)
                    .value(u"ssh.proxyJump"_s)
                    .toString()
                    .contains(u"\"bad host\""_s));
        jumps.insert(u"proxyJump"_s, u"ops@jump:2200"_s);
        d.insert(u"ssh"_s, jumps);
        QVERIFY(m_manager->validate(d).isEmpty());
        const QString id = m_manager->save(d).value(u"id"_s).toString();
        QVERIFY(stored(id).ssh.has_value());
        QCOMPARE(stored(id).ssh.value_or(SshOptions{}).proxyJump, u"ops@jump:2200"_s);
        QVERIFY(stored(id).ssh.value_or(SshOptions{}).useSshConfig);
        QCOMPARE(m_manager->draft(id).value(u"ssh"_s).toMap().value(u"proxyJump"_s).toString(),
                 u"ops@jump:2200"_s);
        const SshOptions ssh = stored(id).ssh.value_or(SshOptions{});
        QCOMPARE(ssh.host, u"bastion"_s);
        QCOMPARE(ssh.port, 2222);
        QCOMPARE(ssh.auth, SshOptions::Auth::Key);
        const QVariantMap back = m_manager->draft(id).value(u"ssh"_s).toMap();
        QVERIFY(back.value(u"enabled"_s).toBool());
        QCOMPARE(back.value(u"keyFile"_s).toString(), u"~/.ssh/id_ed25519"_s);
        QCOMPARE(m_manager->info(id).value(u"via"_s).toString(), u"bastion"_s);
        SessionListModel *model = m_manager->model();
        QVERIFY(model->data(model->index(model->rowOf(id)), SessionListModel::SubtitleRole)
                    .toString()
                    .endsWith(u" via bastion"_s));

        // Turned off: the column goes back to NULL.
        QVariantMap off = m_manager->draft(id);
        off.insert(u"ssh"_s, QVariantMap{{u"enabled"_s, false}, {u"host"_s, u"bastion"_s}});
        QVERIFY(m_manager->save(off).value(u"ok"_s).toBool());
        QCOMPARE(stored(id).ssh, std::nullopt);
        QVERIFY(m_manager->info(id).value(u"via"_s).toString().isEmpty());
    }

    // The SSH login's secret follows the same rules as the database password: saved in the
    // keychain or asked, and gone when the login method no longer takes it.
    void sshSecrets()
    {
        QVariantMap d = draftFor(u"fake"_s, u"ssh-secrets"_s, {{u"host"_s, u"db.internal"_s}});
        QVariantMap ssh{{u"enabled"_s, true},
                        {u"host"_s, u"bastion"_s},
                        {u"auth"_s, u"password"_s},
                        {u"secret"_s, u"ssh-pw"_s},
                        {u"saveSecret"_s, true}};
        d.insert(u"ssh"_s, ssh);
        const QString id = m_manager->save(d).value(u"id"_s).toString();
        QVERIFY(!id.isEmpty());
        QCOMPARE(stored(id).secretMode(secret::SshPassword), SecretMode::Keychain);
        QString value;
        readStored(id, value, secret::SshPassword);
        QCOMPARE(value, u"ssh-pw"_s);
        QVariantMap back = m_manager->draft(id).value(u"ssh"_s).toMap();
        QVERIFY(back.value(u"hasStoredSecret"_s).toBool());
        QVERIFY(back.value(u"secret"_s).toString().isEmpty()); // never filled in

        // Saved again with the field blank: kept.
        QVariantMap again = m_manager->draft(id);
        QVERIFY(m_manager->save(again).value(u"ok"_s).toBool());
        readStored(id, value, secret::SshPassword);
        QCOMPARE(value, u"ssh-pw"_s);

        // A key whose passphrase isn't saved (asked if the key needs one): the password goes.
        QVariantMap key = m_manager->draft(id);
        ssh = key.value(u"ssh"_s).toMap();
        ssh.insert(u"auth"_s, u"key"_s);
        ssh.insert(u"keyFile"_s, u"~/.ssh/id_ed25519"_s);
        ssh.insert(u"saveSecret"_s, false);
        key.insert(u"ssh"_s, ssh);
        QVERIFY(m_manager->save(key).value(u"ok"_s).toBool());
        QVERIFY(!stored(id).secretModes.contains(secret::SshKeyPassphrase));
        QVERIFY(!stored(id).secretModes.contains(secret::SshPassword));
        readStored(id, value, secret::SshPassword);
        QCOMPARE(value, u"<none>"_s);

        // The agent takes none.
        QVariantMap agent = m_manager->draft(id);
        ssh = agent.value(u"ssh"_s).toMap();
        ssh.insert(u"auth"_s, u"agent"_s);
        agent.insert(u"ssh"_s, ssh);
        QVERIFY(m_manager->save(agent).value(u"ok"_s).toBool());
        QVERIFY(!stored(id).secretModes.contains(secret::SshKeyPassphrase));
    }

    // The SSH password asked with a title naming the server (the fake driver has no password of
    // its own: nothing else is asked).
    void asksForTheSshPassword()
    {
        QVariantMap d = draftFor(u"fake"_s, u"ask-ssh"_s, {{u"host"_s, u"db.internal"_s}});
        d.insert(u"savePassword"_s, false);
        d.insert(u"ssh"_s,
                 QVariantMap{{u"enabled"_s, true},
                             {u"host"_s, u"127.0.0.1"_s},
                             {u"port"_s, 1},
                             {u"user"_s, u"deploy"_s},
                             {u"auth"_s, u"password"_s},
                             {u"saveSecret"_s, false}});
        const QString id = m_manager->save(d).value(u"id"_s).toString();
        QSignalSpy asked(m_manager.get(), &SessionManager::passwordRequested);
        QSignalSpy failed(m_manager.get(), &SessionManager::sessionFailed);
        m_manager->open(id);
        QTRY_COMPARE(asked.size(), 1);
        QCOMPARE(asked.at(0).at(2).toString(), u"SSH password for deploy@127.0.0.1"_s);
        QCOMPARE(m_manager->state(id), u"needsPassword"_s);
        m_manager->providePassword(id, u"ssh-pw"_s, false);
        QVERIFY(failed.wait(20'000)); // nothing listens on port 1
        QCOMPARE(asked.size(), 1);
        QVERIFY(failed.first().at(1).toString().contains(u"SSH: cannot connect"_s));
        m_manager->close(id);
    }

    // Test goes through the tunnel and names the SSH step that failed.
    void testThroughAnUnreachableSshServer()
    {
        QSignalSpy finished(m_manager.get(), &SessionManager::testFinished);
        QVariantMap d = draftFor(u"fake"_s, u"tunneled"_s, {{u"host"_s, u"db.internal"_s}});
        d.insert(u"ssh"_s,
                 QVariantMap{{u"enabled"_s, true},
                             {u"host"_s, u"127.0.0.1"_s},
                             {u"port"_s, 1},
                             {u"auth"_s, u"agent"_s}});
        m_manager->test(d);
        QVERIFY(finished.wait(20'000));
        QVERIFY(!finished.first().at(0).toBool());
        QVERIFY2(
            finished.first().at(1).toString().contains(u"SSH: cannot connect to 127.0.0.1:1"_s),
            qPrintable(finished.first().at(1).toString()));
    }

    void urlDraft()
    {
        const QVariantMap d = m_manager->draftFromUrl(u"fake://me:pw@db.local/app"_s);
        QCOMPARE(d.value(u"driverId"_s).toString(), u"fake"_s);
        QCOMPARE(d.value(u"name"_s).toString(), u"me@db.local/app"_s);
        QCOMPARE(d.value(u"values"_s).toMap().value(u"host"_s).toString(), u"db.local"_s);
        QVERIFY(m_manager->draftFromUrl(u"nonsense"_s).contains(u"error"_s));
    }

    void foldersAndModel()
    {
        const QString work = m_manager->addFolder(u"Work"_s);
        QVERIFY(!work.isEmpty());
        QVariantMap d = draftFor(u"fake"_s, u"inside"_s, {{u"host"_s, u"h"_s}});
        d.insert(u"folderId"_s, work);
        const QString inside = m_manager->save(d).value(u"id"_s).toString();
        m_manager->save(draftFor(u"fake"_s, u"outside"_s, {{u"host"_s, u"h"_s}}));

        SessionListModel *model = m_manager->model();
        QCOMPARE(model->rowCount(), 3); // Work, inside, outside
        QCOMPARE(model->data(model->index(0), SessionListModel::KindRole).toString(), u"folder"_s);
        QCOMPARE(model->data(model->index(0), SessionListModel::ChildCountRole).toInt(), 1);
        QCOMPARE(model->data(model->index(1), SessionListModel::DepthRole).toInt(), 1);
        QCOMPARE(model->data(model->index(1), SessionListModel::TagRole).toString(), u"green"_s);

        m_manager->setFolderExpanded(work, false);
        QCOMPARE(model->rowCount(), 2);
        QCOMPARE(model->rowOf(inside), -1);

        model->setFilter(u"insi"_s);
        QCOMPARE(model->rowCount(), 1);
        QVERIFY(model->data(model->index(0), SessionListModel::SubtitleRole)
                    .toString()
                    .startsWith(u"Work · "_s));
        model->setFilter({});

        QVERIFY(m_manager->renameFolder(work, u"Job"_s));
        QCOMPARE(m_manager->folders().first().toMap().value(u"name"_s).toString(), u"Job"_s);
        QVERIFY(m_manager->removeFolder(work));
        QCOMPARE(model->rowCount(), 2);
    }

    void importAndExport()
    {
        m_manager->save(draftFor(u"fake"_s, u"one"_s, {{u"host"_s, u"h"_s}}));
        const QString file = m_dir.filePath(u"out.owlsql-sessions.json"_s);
        const QVariantMap exported = m_manager->exportTo(QUrl::fromLocalFile(file));
        QCOMPARE(exported.value(u"exported"_s).toInt(), 1);

        const QVariantMap preview = m_manager->inspectImport(QUrl::fromLocalFile(file));
        QVERIFY(preview.value(u"ok"_s).toBool());
        QCOMPARE(preview.value(u"source"_s).toString(), u"json"_s);
        const QVariantList rows = preview.value(u"rows"_s).toList();
        QCOMPARE(rows.size(), 1);
        const QVariantMap row = rows.first().toMap();
        QCOMPARE(row.value(u"name"_s).toString(), u"one"_s);
        QCOMPARE(row.value(u"status"_s).toString(), u"exists"_s);
        QCOMPARE(row.value(u"existingName"_s).toString(), u"one"_s);
        QCOMPARE(row.value(u"policy"_s).toString(), u"replace"_s); // the same id: an update
        const QVariantMap keepBoth{{u"0"_s, u"keepBoth"_s}};
        QCOMPARE(m_manager->applyImport({0}, keepBoth, {}, {}).value(u"imported"_s).toInt(), 1);
        QCOMPARE(m_store->sessions().size(), 2);
        QVERIFY(!m_manager->applyImport({0}, keepBoth, {}, {}).value(u"ok"_s).toBool()); // consumed

        // Two rows; only the second is checked, into a new top-level folder.
        QFile pgpass(m_dir.filePath(u"pgpass"_s));
        QVERIFY(pgpass.open(QIODevice::WriteOnly));
        pgpass.write("db:5432:app:me:pw\nother:5432:crm:me:pw\n");
        pgpass.close();
        const QVariantMap p = m_manager->inspectImport(QUrl::fromLocalFile(pgpass.fileName()));
        QCOMPARE(p.value(u"source"_s).toString(), u"pgpass"_s);
        const QVariantList pgRows = p.value(u"rows"_s).toList();
        QCOMPARE(pgRows.size(), 2);
        QCOMPARE(pgRows.at(1).toMap().value(u"endpoint"_s).toString(), u"other:5432/crm"_s);
        QCOMPARE(pgRows.at(1).toMap().value(u"status"_s).toString(), u"new"_s);
        QVERIFY(pgRows.at(1).toMap().value(u"hasPassword"_s).toBool());
        const QVariantMap done = m_manager->applyImport({1}, {}, {}, u".pgpass"_s);
        QVERIFY(done.value(u"ok"_s).toBool());
        QCOMPARE(done.value(u"imported"_s).toInt(), 1);
        QCOMPARE(done.value(u"folderName"_s).toString(), u".pgpass"_s);
        QCOMPARE(m_store->sessions().size(), 3);
        const QString id = done.value(u"ids"_s).toStringList().value(0);
        const std::optional<SessionInfo> session = m_store->session(id);
        QVERIFY(session.has_value());
        const std::optional<FolderInfo> folder
            = session ? m_store->folder(session->folderId) : std::nullopt;
        QCOMPARE(folder ? folder->name : QString(), u".pgpass"_s);

        // Again: the second row exists now (Skip by default, no id); the folder is reused.
        const QVariantMap again = m_manager->inspectImport(QUrl::fromLocalFile(pgpass.fileName()));
        const QVariantMap second = again.value(u"rows"_s).toList().at(1).toMap();
        QCOMPARE(second.value(u"status"_s).toString(), u"exists"_s);
        QCOMPARE(second.value(u"policy"_s).toString(), u"skip"_s);
        const QVariantMap skip{{u"1"_s, u"skip"_s}};
        const QVariantMap none = m_manager->applyImport({0, 1}, skip, {}, u".pgpass"_s);
        QCOMPARE(none.value(u"imported"_s).toInt(), 1);
        QCOMPARE(none.value(u"skipped"_s).toInt(), 1);
        QCOMPARE(m_store->folders().size(), 1);
        QCOMPARE(m_store->sessions().size(), 4);

        QVERIFY(!m_manager->inspectImport(QUrl::fromLocalFile(m_dir.filePath(u"missing"_s)))
                     .value(u"ok"_s)
                     .toBool());
    }

    void importSources()
    {
        const QVariantList sources = m_manager->importSources();
        QVERIFY(sources.size() >= 7); // every format at least once
        QStringList ids;
        bool notFound = false;
        for (const QVariant &v : sources) {
            const QVariantMap s = v.toMap();
            ids << s.value(u"id"_s).toString();
            QVERIFY(!s.value(u"name"_s).toString().isEmpty());
            QCOMPARE(s.value(u"filters"_s).toStringList().size(), 2);
            if (s.value(u"path"_s).toString().isEmpty())
                notFound = true;
            else
                QVERIFY(!notFound); // found files come first
        }
        for (const QString &id : {u"json"_s, u"heidisql"_s, u"pgadmin"_s, u"dbeaver"_s,
                                  u"workbench"_s, u"pgpass"_s, u"mycnf"_s})
            QVERIFY2(ids.contains(id), qPrintable(id));
    }

    void testConnection()
    {
        QSignalSpy finished(m_manager.get(), &SessionManager::testFinished);
        m_manager->test(draftFor(u"sqlite"_s, u"mem"_s, {{u"database"_s, u":memory:"_s}}));
        QVERIFY(m_manager->isTesting());
        QVERIFY(finished.wait());
        QVERIFY(finished.first().at(0).toBool());
        QVERIFY(finished.first().at(1).toString().contains(u"SQLite"_s));
        QVERIFY(!m_manager->isTesting());

        m_manager->test(draftFor(u"fake"_s, u"bad"_s, {{u"host"_s, u"fail"_s}}));
        QVERIFY(finished.wait());
        QVERIFY(!finished.last().at(0).toBool());
    }

    void openAndClose()
    {
        QVariantMap d = draftFor(u"sqlite"_s, u"mem"_s, {{u"database"_s, u":memory:"_s}});
        d.insert(u"level"_s, u"prod"_s);
        const QString id = m_manager->save(d).value(u"id"_s).toString();
        QSignalSpy states(m_manager.get(), &SessionManager::sessionStateChanged);
        m_manager->open(id);
        QCOMPARE(m_manager->openSessions(), QStringList{id});
        QCOMPARE(m_manager->activeSession(), id);
        QTRY_COMPARE(m_manager->state(id), u"connected"_s);
        const QVariantMap info = m_manager->activeInfo();
        QCOMPARE(info.value(u"level"_s).toString(), u"prod"_s);
        QCOMPARE(info.value(u"tag"_s).toString(), u"red"_s);
        QCOMPARE(info.value(u"product"_s).toString(), u"SQLite"_s);
        QVERIFY(stored(id).lastUsedAt.isValid());
        QVERIFY(!states.isEmpty());

        m_manager->close(id);
        QVERIFY(m_manager->openSessions().isEmpty());
        QVERIFY(m_manager->activeSession().isEmpty());
        QVERIFY(m_manager->state(id).isEmpty());

        // A failing open reports why.
        const QString broken
            = m_manager->save(draftFor(u"fake"_s, u"refused"_s, {{u"host"_s, u"auth"_s}}))
                  .value(u"id"_s)
                  .toString();
        QSignalSpy failed(m_manager.get(), &SessionManager::sessionFailed);
        m_manager->open(broken);
        QVERIFY(failed.wait());
        QCOMPARE(m_manager->state(broken), u"failed"_s);
        QVERIFY(m_manager->info(broken).value(u"error"_s).toString().contains(u"password"_s));

        QVERIFY(m_manager->remove(broken)); // removing an open session closes it
        QVERIFY(m_manager->openSessions().isEmpty());
    }

    void passwordsGoToTheKeychain()
    {
        QVariantMap d
            = draftFor(u"postgres"_s, u"pg"_s,
                       {{u"host"_s, u"db"_s}, {u"user"_s, u"me"_s}, {u"password"_s, u"s3cret"_s}});
        QVERIFY(d.value(u"savePassword"_s).toBool()); // a keychain is available
        const QString id = m_manager->save(d).value(u"id"_s).toString();
        QVERIFY(!id.isEmpty());
        QCOMPARE(storedPassword(id), u"s3cret"_s);
        QVERIFY(stored(id).params.password.isEmpty());
        QVariantMap back = m_manager->draft(id);
        QVERIFY(back.value(u"hasStoredPassword"_s).toBool());
        QVERIFY(back.value(u"values"_s).toMap().value(u"password"_s).toString().isEmpty());

        // Saving with the field left blank keeps the stored password.
        QVERIFY(m_manager->save(back).value(u"ok"_s).toBool());
        QCOMPARE(storedPassword(id), u"s3cret"_s);

        // Not saving passwords: asked on connect, and the stored one is removed.
        back.insert(u"savePassword"_s, false);
        QVERIFY(m_manager->save(back).value(u"ok"_s).toBool());
        QCOMPARE(stored(id).secretMode(secret::Password), SecretMode::Ask);
        QCOMPARE(storedPassword(id), u"<none>"_s);
    }
};

QTEST_GUILESS_MAIN(TestSessionManager)
#include "tst_session_manager.moc"
