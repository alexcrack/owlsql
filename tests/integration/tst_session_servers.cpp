// SPDX-License-Identifier: GPL-3.0-or-later
// Runtime sessions against real servers: the startup script runs on every physical connection,
// PostgreSQL gets one connection (and catalog) per browsed database, MySQL browses every database
// through the meta connection (decision 043).
#include "appdatabase.h"
#include "mysqldriver.h"
#include "objecttreemodel.h"
#include "owl/core/driverregistry.h"
#include "pgdriver.h"
#include "queryrunner.h"
#include "resultmodel.h"
#include "secretstore.h"
#include "session.h"
#include "sessionmanager.h"
#include "sessionstore.h"
#include "tablebrowser.h"
#include "testserver.h"

#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

using namespace Qt::StringLiterals;
using namespace owl;
using namespace owl::app;

namespace {

QModelIndex childNamed(const QAbstractItemModel &model, const QModelIndex &parent,
                       const QString &name)
{
    for (int r = 0; r < model.rowCount(parent); ++r) {
        const QModelIndex i = model.index(r, 0, parent);
        if (i.data(ObjectTreeModel::NameRole).toString() == name)
            return i;
    }
    return {};
}

// Expands a row as the view would and waits for its real children (not "Loading…").
bool expandAndWait(ObjectTreeModel &model, const QModelIndex &index)
{
    model.expand(index);
    return QTest::qWaitFor(
        [&] {
            return model.rowCount(index) > 0
                && model.index(0, 0, index).data(ObjectTreeModel::NodeTypeRole) != u"message"_s;
        },
        15000);
}

// The first value of a statement run through a worker (as the app runs queries).
Value firstValue(ConnectionWorker *worker, const QString &sql)
{
    Statement s;
    s.sql = sql;
    QueryJob *job = worker->execute(s);
    Value out;
    QObject::connect(job, &QueryJob::rowsReady, job, [&out](const RowBatch &b) {
        if (b.rowCount() > 0 && out.isNull())
            out = b.at(0, 0);
    });
    if (!QTest::qWaitFor([job] { return job->isDone(); }, 10000))
        qWarning("statement did not finish: %s", qPrintable(sql));
    if (job->state() == QueryJob::State::Failed)
        qWarning("%s: %s", qPrintable(sql), qPrintable(job->error().toString()));
    return out;
}

SessionInfo sessionFor(const test::TestServer &server, const QString &script)
{
    SessionInfo info;
    info.id = newId();
    info.name = u"test"_s;
    info.driverId = server.params.driverId;
    info.params = server.params;
    info.params.password.clear();
    info.options.startupScript = script;
    info.secretModes.insert(secret::Password, SecretMode::Keychain);
    return info;
}

} // namespace

class TestSessionServers : public QObject
{
    Q_OBJECT

    test::TestServer m_pg = test::testServer("OWL_TEST_PG_URL", u"postgres"_s);
    test::TestServer m_mysql = test::testServer("OWL_TEST_MYSQL_URL", u"mysql"_s);
    postgres::PgDriver m_pgDriver;
    mysql::MySqlDriver m_mysqlDriver;
    MemorySecretStore m_secrets;

    static void need(const test::TestServer &server)
    {
        if (!server.error.isEmpty())
            QFAIL(qPrintable(server.error));
        if (!server.skipReason.isEmpty())
            QSKIP(qPrintable(server.skipReason));
    }

    void exec(IConnection &conn, const QString &sql)
    {
        Statement s;
        s.sql = sql;
        auto c = conn.execute(s, {});
        QVERIFY2(c, qPrintable(sql + u": "_s + (c ? QString() : c.error().toString())));
        (*c)->close();
    }

    // The sidebar tree over a saved session: databases at the top, another database's objects
    // through the catalog the session routes it to.
    void browseTree(const test::TestServer &server, const std::shared_ptr<IDriver> &driver)
    {
        {
            std::unique_ptr<IConnection> admin = driver->createConnection();
            QVERIFY(admin->open(server.params));
            exec(*admin, u"DROP DATABASE IF EXISTS owl_tree_db"_s);
            exec(*admin, u"CREATE DATABASE owl_tree_db"_s);
        }
        {
            ConnectionParams params = server.params;
            params.database = u"owl_tree_db"_s;
            std::unique_ptr<IConnection> conn = driver->createConnection();
            QVERIFY(conn->open(params));
            exec(*conn, u"CREATE TABLE tree_t (id INTEGER PRIMARY KEY, label VARCHAR(20))"_s);
            exec(*conn, u"INSERT INTO tree_t VALUES (3, 'c'), (1, 'a'), (2, NULL)"_s);
        }

        QTemporaryDir dir;
        AppDatabase db(u"tree-servers"_s);
        QString error;
        QVERIFY(db.open(dir.filePath(u"owlsql.db"_s), dir.filePath(u"backups"_s), &error));
        SessionStore store(db.database());
        DriverRegistry drivers;
        QVERIFY(drivers.add(driver));
        SessionManager manager(&store, &drivers, &m_secrets);
        const SessionInfo info = sessionFor(server, {});
        m_secrets.write(info.id, secret::Password, server.params.password);
        QVERIFY(store.saveSession(info));

        ObjectTreeModel model(&store, &manager, nullptr);
        const QModelIndex session = model.index(0, 0);
        QVERIFY(expandAndWait(model, session));
        QVERIFY(childNamed(model, session, server.params.database).isValid());
        QModelIndex parent = childNamed(model, session, u"owl_tree_db"_s);
        QVERIFY(parent.isValid());
        QVERIFY(expandAndWait(model, parent));
        if (const QModelIndex schema = childNamed(model, parent, u"public"_s); schema.isValid()) {
            parent = schema; // PostgreSQL: database → schema → groups
            QVERIFY(expandAndWait(model, parent));
        }
        const QModelIndex tables = childNamed(model, parent, u"Tables"_s);
        QVERIFY(tables.isValid());
        QVERIFY(expandAndWait(model, tables));
        const QModelIndex table = childNamed(model, tables, u"tree_t"_s);
        QVERIFY(table.isValid());

        // Browsing it in a tab: the database's own connection, pages in key order.
        TableBrowser browser(&manager);
        browser.setPageSize(2);
        browser.setSessionId(info.id);
        browser.setPath(model.pathOf(table).toVariant());
        const auto idle = [&] {
            return QTest::qWaitFor([&] { return !browser.isLoading() && !browser.isCounting(); },
                                   15000);
        };
        QVERIFY(idle());
        QVERIFY2(browser.error().isEmpty(), qPrintable(browser.error() + u" — "_s + browser.sql()));
        QCOMPARE(browser.model()->rowCount(), 2);
        QCOMPARE(browser.model()->index(0, 0).data().toString(), u"1"_s);
        QCOMPARE(browser.model()->index(1, 1).data().toString(), u"NULL"_s);
        QVERIFY(browser.hasMore());
        browser.countRows();
        QVERIFY(idle());
        QCOMPARE(browser.totalRows(), 3);
        browser.nextPage();
        QVERIFY(idle());
        QCOMPARE(browser.model()->index(0, 1).data().toString(), u"c"_s);

        // Filtered and sorted on the server, conditions in the dialect's quoting (M1.11b).
        browser.firstPage();
        QVERIFY(idle());
        browser.addCondition(browser.cellCondition(1, 1, u"ne"_s)); // NULL → IS NOT NULL
        QVERIFY(idle());
        QVERIFY2(browser.error().isEmpty(), qPrintable(browser.error() + u" — "_s + browser.sql()));
        QCOMPARE(browser.model()->rowCount(), 2);
        browser.toggleSort(browser.model()->columnName(1), false);
        browser.toggleSort(browser.model()->columnName(1), false); // descending
        QVERIFY(idle());
        QVERIFY2(browser.error().isEmpty(), qPrintable(browser.error() + u" — "_s + browser.sql()));
        QCOMPARE(browser.model()->index(0, 1).data().toString(), u"c"_s);
        browser.addCondition(
            browser.condition(browser.model()->columnName(1), u"contains"_s, u"a"_s));
        QVERIFY(idle());
        QVERIFY2(browser.error().isEmpty(), qPrintable(browser.error() + u" — "_s + browser.sql()));
        QCOMPARE(browser.model()->rowCount(), 1);
        browser.countRows();
        QVERIFY(idle());
        QCOMPARE(browser.totalRows(), 1);

        // A query tab's statements on its own connection (M1.12a); errors carry their place.
        QueryRunner runner(&manager);
        runner.setSessionId(info.id);
        runner.setTabId(u"tab-1"_s);
        runner.setDatabase(u"owl_tree_db"_s);
        QSignalSpy finished(&runner, &QueryRunner::finished);
        runner.run(
            {QVariantMap{{u"sql"_s, u"SELECT label FROM tree_t ORDER BY id"_s}, {u"start"_s, 0}},
             QVariantMap{{u"sql"_s, u"UPDATE tree_t SET label = label WHERE id > 1"_s},
                         {u"start"_s, 40}},
             QVariantMap{{u"sql"_s, u"SELECT nope FROM tree_t"_s}, {u"start"_s, 90}}});
        QVERIFY(finished.wait(15000));
        const QVariantList results = runner.results();
        QCOMPARE(results.size(), 3);
        QCOMPARE(results.at(0).toMap().value(u"rows"_s).toLongLong(), 3);
        QCOMPARE(results.at(1).toMap().value(u"state"_s).toString(), u"done"_s);
        QVERIFY(results.at(1).toMap().value(u"affected"_s).toLongLong() >= 0);
        QCOMPARE(results.at(2).toMap().value(u"state"_s).toString(), u"failed"_s);
        QVERIFY(results.at(2).toMap().value(u"error"_s).toString().contains(u"nope"_s));
        if (info.driverId == u"postgres") // "column nope does not exist" at offset 7
            QCOMPARE(results.at(2).toMap().value(u"errorPosition"_s).toInt(), 97);
        QCOMPARE(runner.resultModel(runner.lastResult())->rowCount(), 3);
        runner.release();

        manager.close(info.id);
        QCOMPARE(model.rowCount(session), 0);
        QTest::qWait(200); // let the server see the connections close
        std::unique_ptr<IConnection> admin = driver->createConnection();
        QVERIFY(admin->open(server.params));
        exec(*admin, u"DROP DATABASE IF EXISTS owl_tree_db"_s);
    }

private slots:
    void objectTreeBrowsesPostgres()
    {
        need(m_pg);
        browseTree(m_pg, std::make_shared<postgres::PgDriver>());
    }

    void objectTreeBrowsesMySql()
    {
        need(m_mysql);
        browseTree(m_mysql, std::make_shared<mysql::MySqlDriver>());
    }

    void postgresDatabasesGetTheirOwnConnection()
    {
        need(m_pg);
        {
            std::unique_ptr<IConnection> admin = m_pgDriver.createConnection();
            QVERIFY(admin->open(m_pg.params));
            exec(*admin, u"DROP DATABASE IF EXISTS owl_session_db"_s);
            exec(*admin, u"CREATE DATABASE owl_session_db"_s);
        }
        const SessionInfo info = sessionFor(m_pg,
                                            u"SET search_path TO pg_catalog, public;"
                                            u"SET application_name = 'owl-startup'"_s);
        m_secrets.write(info.id, secret::Password, m_pg.params.password);
        Session session(info, &m_pgDriver, &m_secrets);
        QSignalSpy connected(&session, &Session::connected);
        session.connectToServer();
        QVERIFY(connected.wait(15000));
        QVERIFY(session.usesDatabaseConnections());
        QCOMPARE(firstValue(session.metaWorker(), u"SHOW application_name"_s).toText(),
                 u"owl-startup"_s);

        // The meta catalog cannot browse another database; the session routes it.
        CatalogCache *other = session.catalogFor(u"owl_session_db"_s);
        QVERIFY(other);
        QVERIFY(other != session.catalog());
        QCOMPARE(session.catalogFor(m_pg.params.database), session.catalog());
        const ObjectPath db
            = ObjectPath{}.child({.kind = kind::Database, .name = u"owl_session_db"_s, .oid = {}});
        QSignalSpy loaded(other, &CatalogCache::loaded);
        other->loadChildren(db);
        QVERIFY(loaded.wait(15000));
        bool hasPublic = false;
        for (const ObjectNode &n : other->children(db).value_or(QList<ObjectNode>{}))
            hasPublic = hasPublic || n.ref.name == u"public";
        QVERIFY(hasPublic);

        ConnectionWorker *worker = session.workerFor(u"owl_session_db"_s);
        QCOMPARE(firstValue(worker, u"SELECT current_database()"_s).toText(), u"owl_session_db"_s);
        QCOMPARE(firstValue(worker, u"SHOW application_name"_s).toText(), u"owl-startup"_s);

        session.disconnectFromServer();
        QTest::qWait(200); // let the servers see the connections close
        std::unique_ptr<IConnection> admin = m_pgDriver.createConnection();
        QVERIFY(admin->open(m_pg.params));
        exec(*admin, u"DROP DATABASE IF EXISTS owl_session_db"_s);
    }

    void postgresWrongPasswordFails()
    {
        need(m_pg);
        const SessionInfo info = sessionFor(m_pg, {});
        m_secrets.write(info.id, secret::Password, u"definitely-wrong"_s);
        Session session(info, &m_pgDriver, &m_secrets);
        QSignalSpy failed(&session, &Session::failed);
        session.connectToServer();
        QVERIFY(failed.wait(15000));
        QCOMPARE(session.lastError().category, DbError::Category::Auth);
    }

    void mysqlBrowsesEveryDatabaseThroughMeta()
    {
        need(m_mysql);
        const SessionInfo info = sessionFor(m_mysql, u"SET @owl_startup = 42"_s);
        m_secrets.write(info.id, secret::Password, m_mysql.params.password);
        Session session(info, &m_mysqlDriver, &m_secrets);
        QSignalSpy connected(&session, &Session::connected);
        session.connectToServer();
        QVERIFY(connected.wait(15000));
        QVERIFY(!session.usesDatabaseConnections());
        QCOMPARE(session.catalogFor(u"mysql"_s), session.catalog());
        QCOMPARE(firstValue(session.metaWorker(), u"SELECT @owl_startup"_s).toInt(), 42);
    }
};

QTEST_GUILESS_MAIN(TestSessionServers)
#include "tst_session_servers.moc"
