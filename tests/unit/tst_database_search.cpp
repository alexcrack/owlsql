// SPDX-License-Identifier: GPL-3.0-or-later
// Find in database (specs/find-in-database.md, slice a2) over a real SQLite session: tables
// with matches and the columns that matched, row counts and the limit, columns by kind, views,
// match modes and case, an error on one table not stopping the rest, Stop, the prod
// confirmation, and the filter that opens a result.
#include "appdatabase.h"
#include "databasesearch.h"
#include "owl/core/driverregistry.h"
#include "secretstore.h"
#include "session.h"
#include "sessionmanager.h"
#include "sessionstore.h"
#include "sqlitedriver.h"

#include <QSignalSpy>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QTest>

using namespace Qt::StringLiterals;
using namespace owl;
using namespace owl::app;

class TestDatabaseSearch : public QObject
{
    Q_OBJECT

    QTemporaryDir m_dir;
    QString m_dbFile;
    std::unique_ptr<AppDatabase> m_db;
    std::unique_ptr<SessionStore> m_store;
    DriverRegistry m_drivers;
    MemorySecretStore m_secrets;
    std::unique_ptr<SessionManager> m_manager;
    QString m_sessionId;
    QString m_prodId;

    void execInTarget(const QStringList &statements)
    {
        {
            QSqlDatabase db = QSqlDatabase::addDatabase(u"QSQLITE"_s, u"target"_s);
            db.setDatabaseName(m_dbFile);
            QVERIFY(db.open());
            QSqlQuery q(db);
            for (const QString &sql : statements)
                QVERIFY2(q.exec(sql), qPrintable(sql));
        }
        QSqlDatabase::removeDatabase(u"target"_s);
    }

    // The first value of `sql` on the target file, as text.
    QString targetValue(const QString &sql)
    {
        QString out;
        {
            QSqlDatabase db = QSqlDatabase::addDatabase(u"QSQLITE"_s, u"check"_s);
            db.setDatabaseName(m_dbFile);
            if (db.open()) {
                QSqlQuery q(sql, db);
                out = q.next() ? q.value(0).toString() : u"error: "_s + q.lastError().text();
            }
        }
        QSqlDatabase::removeDatabase(u"check"_s);
        return out;
    }

    QString saveSession(const QString &name, const QString &level)
    {
        QVariantMap d = m_manager->newDraft(u"sqlite"_s);
        d.insert(u"name"_s, name);
        d.insert(u"level"_s, level);
        QVariantMap values = d.value(u"values"_s).toMap();
        values.insert(u"database"_s, m_dbFile);
        d.insert(u"values"_s, values);
        return m_manager->save(d).value(u"id"_s).toString();
    }

    static bool done(const DatabaseSearch &search)
    {
        return QTest::qWaitFor([&] { return !search.isRunning(); });
    }

    // "table: columns rows[+]" or "table: error" per result.
    static QStringList results(const DatabaseSearch &search)
    {
        QStringList out;
        for (int r = 0; r < search.rowCount(); ++r) {
            const QModelIndex i = search.index(r);
            const QString error = i.data(DatabaseSearch::ErrorRole).toString();
            out << i.data(DatabaseSearch::TableRole).toString() + u": "_s
                    + (error.isEmpty()
                           ? i.data(DatabaseSearch::ColumnsRole).toStringList().join(u',') + u' '
                               + QString::number(i.data(DatabaseSearch::RowsRole).toInt())
                               + (i.data(DatabaseSearch::MoreRole).toBool() ? u"+"_s : QString())
                           : u"error"_s);
        }
        return out;
    }

    std::unique_ptr<DatabaseSearch> search(const QString &text, const QString &sessionId = {})
    {
        auto s = std::make_unique<DatabaseSearch>(m_manager.get());
        s->setSessionId(sessionId.isEmpty() ? m_sessionId : sessionId);
        s->setTabId(u"find-1"_s);
        s->setText(text);
        return s;
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_drivers.add(std::make_shared<sqlite::SqliteDriver>()));
        m_dbFile = m_dir.filePath(u"shop.db"_s);
        execInTarget({
            u"CREATE TABLE customers (id INTEGER PRIMARY KEY, email TEXT, notes TEXT, "
            u"score INTEGER, photo BLOB)"_s,
            u"INSERT INTO customers VALUES (1, 'alice@example.com', 'Alice pays late', 42, "
            u"X'00'), (2, 'bob@example.com', 'friend of ALICE', 7, NULL), "
            u"(3, 'carol@example.com', NULL, 420, NULL)"_s,
            u"CREATE TABLE orders (id INTEGER PRIMARY KEY, customer_email TEXT, total REAL)"_s,
            u"INSERT INTO orders VALUES (1, 'alice@example.com', 9.5), (2, 'x', 1)"_s,
            // Untyped: searched like text.
            u"CREATE TABLE logs (msg)"_s,
            u"WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 30) "
            u"INSERT INTO logs SELECT 'alice login ' || i FROM n"_s,
            // Nothing to search.
            u"CREATE TABLE images (b BLOB)"_s,
            u"CREATE VIEW v_alice AS SELECT email FROM customers WHERE email LIKE 'alice%'"_s,
            // Fails when read: abs() of the smallest integer overflows.
            u"CREATE VIEW boom AS SELECT notes FROM customers "
            u"WHERE abs(-9223372036854775807 - 1) > 0"_s,
        });

        m_db = std::make_unique<AppDatabase>(u"search"_s);
        QString error;
        QVERIFY(m_db->open(m_dir.filePath(u"owlsql.db"_s), m_dir.filePath(u"backups"_s), &error));
        m_store = std::make_unique<SessionStore>(m_db->database());
        m_manager = std::make_unique<SessionManager>(m_store.get(), &m_drivers, &m_secrets);
        m_sessionId = saveSession(u"shop"_s, u"dev"_s);
        m_prodId = saveSession(u"shop prod"_s, u"prod"_s);
        QVERIFY(!m_sessionId.isEmpty());
        QVERIFY(!m_prodId.isEmpty());
    }

    void init()
    {
        m_manager->open(m_sessionId);
        QTRY_COMPARE(m_manager->state(m_sessionId), u"connected"_s);
    }

    void cleanup()
    {
        m_manager->close(m_sessionId);
        m_manager->close(m_prodId);
    }

    // Text columns by default: tables with matches in name order, the columns that matched, the
    // rows; tables without searchable columns skipped, views left out.
    void findsTablesWithMatches()
    {
        const auto s = search(u"alice"_s);
        s->start();
        QVERIFY(s->isRunning());
        QVERIFY(done(*s));
        QCOMPARE(s->state(), DatabaseSearch::State::Finished);
        QCOMPARE(s->error(), QString());
        QCOMPARE(results(*s),
                 (QStringList{u"customers: email,notes 2"_s, u"logs: msg 30"_s,
                              u"orders: customer_email 1"_s}));
        QCOMPARE(s->tablesTotal(), 3);
        QCOMPARE(s->tablesDone(), 3);
        QCOMPARE(s->tablesMatched(), 3);
        QCOMPARE(s->tablesSkipped(), 1); // images
        QCOMPARE(s->index(0).data(DatabaseSearch::KindRole).toString(), QString(kind::Table));
        QCOMPARE(s->index(0).data(DatabaseSearch::PathRole).toList(),
                 ObjectPath{}
                     .child({.kind = kind::Database, .name = u"main"_s, .oid = {}})
                     .child({.kind = kind::Group, .name = group::Tables, .oid = {}})
                     .child({.kind = kind::Table, .name = u"customers"_s, .oid = {}})
                     .toVariant());
        QVERIFY(s->elapsedMs() >= 0);
    }

    void rowLimit()
    {
        const auto s = search(u"alice"_s);
        s->setRowsPerTable(10);
        s->start();
        QVERIFY(done(*s));
        QCOMPARE(results(*s),
                 (QStringList{u"customers: email,notes 2"_s, u"logs: msg 10+"_s,
                              u"orders: customer_email 1"_s}));
    }

    void matchModes()
    {
        const auto s = search(u"Alice"_s);
        s->setMatchCase(true);
        s->start();
        QVERIFY(done(*s));
        QCOMPARE(results(*s), QStringList{u"customers: notes 1"_s});

        s->setMatchCase(false);
        s->setText(u"BOB@example.com"_s);
        s->setMatchMode(DatabaseSearch::Match::Exact);
        s->start();
        QVERIFY(done(*s));
        QCOMPARE(results(*s), QStringList{u"customers: email 1"_s});

        s->setText(u"alice login 1"_s);
        s->setMatchMode(DatabaseSearch::Match::StartsWith);
        s->start();
        QVERIFY(done(*s));
        QCOMPARE(results(*s), QStringList{u"logs: msg 11"_s}); // 1, 10–19

        // '%' and '_' are characters, not wildcards.
        s->setText(u"%"_s);
        s->setMatchMode(DatabaseSearch::Match::Contains);
        s->start();
        QVERIFY(done(*s));
        QCOMPARE(results(*s), QStringList{});
    }

    // Numbers only with allTypes; BLOBs never.
    void allTypes()
    {
        const auto s = search(u"42"_s);
        s->start();
        QVERIFY(done(*s));
        QCOMPARE(results(*s), QStringList{});
        s->setAllTypes(true);
        s->start();
        QVERIFY(done(*s));
        QCOMPARE(results(*s), QStringList{u"customers: score 2"_s});
        QCOMPARE(s->tablesSkipped(), 1); // images: its BLOB is never searched
    }

    // Views when asked; a table whose statement fails is listed with its error and the search
    // goes on.
    void viewsAndErrors()
    {
        const auto s = search(u"alice"_s);
        s->setIncludeViews(true);
        s->start();
        QVERIFY(done(*s));
        QCOMPARE(s->state(), DatabaseSearch::State::Finished);
        QCOMPARE(results(*s),
                 (QStringList{u"boom: error"_s, u"customers: email,notes 2"_s, u"logs: msg 30"_s,
                              u"orders: customer_email 1"_s, u"v_alice: email 1"_s}));
        QVERIFY(!s->index(0).data(DatabaseSearch::ErrorRole).toString().isEmpty());
        QCOMPARE(s->tablesDone(), 5);
        QCOMPARE(s->tablesMatched(), 4);
        QCOMPARE(s->index(4).data(DatabaseSearch::KindRole).toString(), QString(kind::View));
    }

    // Opening a result: the table's path and the matching columns' conditions, ORed — they
    // find the same rows.
    void openResult()
    {
        const auto s = search(u"alice"_s);
        s->start();
        QVERIFY(done(*s));
        const QVariantMap customers = s->openResult(0);
        QCOMPARE(customers.value(u"title"_s).toString(), u"customers"_s);
        QCOMPARE(customers.value(u"icon"_s).toString(), iconFor(kind::Table));
        QCOMPARE(customers.value(u"path"_s).toList(),
                 s->index(0).data(DatabaseSearch::PathRole).toList());
        const QString filter = customers.value(u"filter"_s).toString();
        QCOMPARE(filter,
                 u"(\"email\" LIKE '%alice%' ESCAPE '!') OR "
                 u"(\"notes\" LIKE '%alice%' ESCAPE '!')"_s);
        QCOMPARE(targetValue(u"SELECT count(*) FROM customers WHERE "_s + filter), u"2"_s);
        // One column: no brackets.
        QCOMPARE(s->openResult(2).value(u"filter"_s).toString(),
                 u"\"customer_email\" LIKE '%alice%' ESCAPE '!'"_s);
        QVERIFY(s->openResult(3).isEmpty());
        QVERIFY(s->openResult(-1).isEmpty());
    }

    // The form is read when a search starts: changing it later doesn't change the results.
    void formReadAtStart()
    {
        const auto s = search(u"alice"_s);
        s->setRowsPerTable(10);
        s->start();
        s->setRowsPerTable(100);
        s->setText(u"zzz"_s);
        QVERIFY(done(*s));
        QCOMPARE(results(*s).at(1), u"logs: msg 10+"_s);
        QCOMPARE(s->openResult(2).value(u"filter"_s).toString(),
                 u"\"customer_email\" LIKE '%alice%' ESCAPE '!'"_s);
    }

    void stop()
    {
        const auto s = search(u"alice"_s);
        QSignalSpy progress(s.get(), &DatabaseSearch::progressChanged);
        s->start();
        QVERIFY(s->isRunning());
        s->stop();
        QVERIFY(!s->isRunning());
        QCOMPARE(s->state(), DatabaseSearch::State::Stopped);
        QTest::qWait(100); // a listing still on its way is dropped
        QCOMPARE(s->state(), DatabaseSearch::State::Stopped);
        QCOMPARE(s->rowCount(), 0);
        QVERIFY(progress.count() >= 2);

        // A new search after Stop runs normally.
        s->start();
        QVERIFY(done(*s));
        QCOMPARE(s->rowCount(), 3);
    }

    void cannotStart()
    {
        const auto empty = search(QString());
        empty->start();
        QCOMPARE(empty->state(), DatabaseSearch::State::Failed);
        QVERIFY(!empty->error().isEmpty());

        m_manager->close(m_sessionId);
        const auto closed = search(u"alice"_s);
        closed->start();
        QCOMPARE(closed->state(), DatabaseSearch::State::Failed);
        QVERIFY(!closed->error().isEmpty());

        const auto none = std::make_unique<DatabaseSearch>(static_cast<SessionManager *>(nullptr));
        none->setText(u"alice"_s);
        none->start();
        QCOMPARE(none->state(), DatabaseSearch::State::Failed);
    }

    // The session closing under a search ends it with an error.
    void disconnected()
    {
        const auto s = search(u"alice"_s);
        s->start();
        m_manager->close(m_sessionId);
        QVERIFY(done(*s));
        QCOMPARE(s->state(), DatabaseSearch::State::Failed);
        QVERIFY(!s->error().isEmpty());
    }

    // A prod session's search waits after the listing, with the number of tables to search.
    void prodAsksFirst()
    {
        m_manager->open(m_prodId);
        QTRY_COMPARE(m_manager->state(m_prodId), u"connected"_s);
        const auto s = search(u"alice"_s, m_prodId);
        QSignalSpy asked(s.get(), &DatabaseSearch::confirmationNeeded);
        s->start();
        QTRY_COMPARE(asked.count(), 1);
        QCOMPARE(asked.first().first().toInt(), 3);
        QCOMPARE(s->state(), DatabaseSearch::State::Confirming);
        QVERIFY(s->isRunning());
        QTest::qWait(50);
        QCOMPARE(s->tablesDone(), 0);
        s->confirm();
        QVERIFY(done(*s));
        QCOMPARE(s->rowCount(), 3);

        s->start();
        QTRY_COMPARE(asked.count(), 2);
        s->stop();
        QCOMPARE(s->state(), DatabaseSearch::State::Stopped);
        QCOMPARE(s->rowCount(), 0);
        s->confirm(); // nothing to confirm any more
        QCOMPARE(s->state(), DatabaseSearch::State::Stopped);
    }

    // A search uses the tab's own connection, closed by release().
    // A tree path's database ("main") is not a file to open: SQLite's tab connection stays on
    // the session's file.
    void singleDatabaseIgnoresDatabase()
    {
        const auto s = search(u"alice"_s);
        s->setDatabase(u"main"_s);
        s->start();
        QVERIFY(done(*s));
        QCOMPARE(s->state(), DatabaseSearch::State::Finished);
        QCOMPARE(s->tablesMatched(), 3);
    }

    void ownConnection()
    {
        const auto s = search(u"alice"_s);
        s->start();
        QVERIFY(done(*s));
        Session *session = m_manager->session(m_sessionId);
        QVERIFY(session);
        QVERIFY(session->tabWorker(u"find-1"_s));
        s->release();
        QVERIFY(!session->tabWorker(u"find-1"_s));
    }
};

QTEST_GUILESS_MAIN(TestDatabaseSearch)
#include "tst_database_search.moc"
