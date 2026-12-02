// SPDX-License-Identifier: GPL-3.0-or-later
// Table browsing for object tabs (M1.11a) over a real SQLite session: pages in primary-key order,
// the row count (page, count(*)), views without a key, errors, disconnecting, and the
// ResultModel's headers, copy text and selection stats.
#include "appdatabase.h"
#include "owl/core/driverregistry.h"
#include "resultmodel.h"
#include "secretstore.h"
#include "sessionmanager.h"
#include "sessionstore.h"
#include "sqlitedriver.h"
#include "tablebrowser.h"

#include <QSignalSpy>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QTest>

using namespace Qt::StringLiterals;
using namespace owl;
using namespace owl::app;

class TestTableBrowser : public QObject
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

    static QVariantList pathTo(const QString &kind, const QString &name)
    {
        const QString group = kind == u"view" ? u"views"_s : u"tables"_s;
        return ObjectPath{}
            .child({.kind = owl::kind::Database, .name = u"main"_s, .oid = {}})
            .child({.kind = owl::kind::Group, .name = group, .oid = {}})
            .child({.kind = kind, .name = name, .oid = {}})
            .toVariant();
    }

    static bool idle(TableBrowser &browser)
    {
        return QTest::qWaitFor([&] { return !browser.isLoading() && !browser.isCounting(); });
    }

    static QStringList column(const ResultModel *model, int c)
    {
        QStringList out;
        for (int r = 0; r < model->rowCount(); ++r)
            out << model->index(r, c).data().toString();
        return out;
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_drivers.add(std::make_shared<sqlite::SqliteDriver>()));
        m_dbFile = m_dir.filePath(u"shop.db"_s);
        QStringList sql{u"CREATE TABLE item (id INTEGER PRIMARY KEY, name TEXT, price REAL, "
                        u"note TEXT)"_s};
        // Inserted out of order: pages follow the primary key.
        for (int i = 25; i >= 1; --i)
            sql << u"INSERT INTO item VALUES (%1, 'item %1', %2, %3)"_s.arg(i).arg(i * 1.5).arg(
                i % 5 == 0 ? u"NULL"_s : u"'n%1'"_s.arg(i));
        sql << u"CREATE VIEW cheap AS SELECT name, price FROM item WHERE price < 6"_s;
        execInTarget(sql);

        m_db = std::make_unique<AppDatabase>(u"browser"_s);
        QString error;
        QVERIFY(m_db->open(m_dir.filePath(u"owlsql.db"_s), m_dir.filePath(u"backups"_s), &error));
        m_store = std::make_unique<SessionStore>(m_db->database());
        m_manager = std::make_unique<SessionManager>(m_store.get(), &m_drivers, &m_secrets);
        QVariantMap d = m_manager->newDraft(u"sqlite"_s);
        d.insert(u"name"_s, u"shop"_s);
        QVariantMap values = d.value(u"values"_s).toMap();
        values.insert(u"database"_s, m_dbFile);
        d.insert(u"values"_s, values);
        m_sessionId = m_manager->save(d).value(u"id"_s).toString();
        QVERIFY(!m_sessionId.isEmpty());
    }

    void init()
    {
        m_manager->open(m_sessionId);
        QTRY_COMPARE(m_manager->state(m_sessionId), u"connected"_s);
    }

    void cleanup() { m_manager->close(m_sessionId); }

    void pagesFollowThePrimaryKey()
    {
        TableBrowser browser(m_manager.get());
        browser.setPageSize(10);
        browser.setSessionId(m_sessionId);
        browser.setPath(pathTo(u"table"_s, u"item"_s));
        QVERIFY(browser.isLoading());
        QVERIFY(idle(browser));
        QCOMPARE(browser.error(), QString());
        QVERIFY(browser.sql().contains(u"ORDER BY \"id\" LIMIT 11"_s));

        const ResultModel *model = browser.model();
        QCOMPARE(model->columnCount(), 4);
        QCOMPARE(model->rowCount(), 10);
        QCOMPARE(column(model, 0).first(), u"1"_s);
        QCOMPARE(column(model, 0).last(), u"10"_s);
        QVERIFY(browser.hasMore());
        QCOMPARE(browser.totalRows(), -1); // SQLite has no estimate
        QCOMPARE(model->headerData(0, Qt::Horizontal, Qt::DisplayRole).toString(), u"id"_s);
        QVERIFY(model->headerData(0, Qt::Horizontal, ResultModel::PrimaryKeyRole).toBool());
        QVERIFY(!model->headerData(1, Qt::Horizontal, ResultModel::PrimaryKeyRole).toBool());
        QCOMPARE(model->headerData(0, Qt::Vertical, Qt::DisplayRole).toString(), u"1"_s);
        QVERIFY(model->index(0, 2).data(ResultModel::AlignRightRole).toBool());
        QCOMPARE(model->index(0, 2).data(ResultModel::CategoryRole).toString(), u"number"_s);
        QCOMPARE(model->index(4, 3).data().toString(), u"NULL"_s); // id 5
        QVERIFY(model->index(4, 3).data(ResultModel::IsNullRole).toBool());

        browser.nextPage();
        QVERIFY(idle(browser));
        QCOMPARE(browser.offset(), 10);
        QCOMPARE(column(model, 0).first(), u"11"_s);
        QCOMPARE(model->headerData(0, Qt::Vertical, Qt::DisplayRole).toString(), u"11"_s);

        browser.nextPage();
        QVERIFY(idle(browser));
        QCOMPARE(model->rowCount(), 5);
        QVERIFY(!browser.hasMore());
        QCOMPARE(browser.totalRows(), 25); // the last page tells
        QVERIFY(browser.totalExact());

        browser.firstPage();
        QVERIFY(idle(browser));
        QCOMPARE(browser.offset(), 0);
        browser.lastPage();
        QVERIFY(idle(browser));
        QCOMPARE(browser.offset(), 20);
        browser.previousPage();
        QVERIFY(idle(browser));
        QCOMPARE(browser.offset(), 10);
    }

    void countRows()
    {
        TableBrowser browser(m_manager.get());
        browser.setPageSize(10);
        browser.setSessionId(m_sessionId);
        browser.setPath(pathTo(u"table"_s, u"item"_s));
        QVERIFY(idle(browser));
        QCOMPARE(browser.totalRows(), -1);
        browser.countRows();
        QVERIFY(browser.isCounting());
        QVERIFY(idle(browser));
        QCOMPARE(browser.totalRows(), 25);
        QVERIFY(browser.totalExact());
    }

    void viewsHaveNoOrder()
    {
        TableBrowser browser(m_manager.get());
        browser.setSessionId(m_sessionId);
        browser.setPath(pathTo(u"view"_s, u"cheap"_s));
        QVERIFY(idle(browser));
        QCOMPARE(browser.error(), QString());
        QVERIFY(!browser.sql().contains(u"ORDER BY"_s));
        QCOMPARE(browser.model()->rowCount(), 3); // 1.5, 3.0, 4.5
        QCOMPARE(browser.totalRows(), 3);
    }

    void errorsAndDisconnecting()
    {
        TableBrowser browser(m_manager.get());
        browser.setSessionId(m_sessionId);
        browser.setPath(pathTo(u"table"_s, u"no_such_table"_s));
        QVERIFY(idle(browser));
        QVERIFY(browser.error().contains(u"no_such_table"_s));

        browser.setPath(pathTo(u"table"_s, u"item"_s));
        QVERIFY(idle(browser));
        QCOMPARE(browser.error(), QString());
        QCOMPARE(browser.model()->rowCount(), 25);
        QVERIFY(browser.isConnected());

        m_manager->close(m_sessionId);
        QVERIFY(!browser.isConnected());
        QVERIFY(!browser.error().isEmpty());
        QCOMPARE(browser.model()->rowCount(), 25); // the rows stay

        m_manager->open(m_sessionId); // reconnecting reloads
        QTRY_VERIFY(browser.isConnected());
        QVERIFY(idle(browser));
        QTRY_COMPARE(browser.error(), QString());
        QCOMPARE(browser.model()->rowCount(), 25);

        TableBrowser closed(m_manager.get());
        m_manager->close(m_sessionId);
        closed.setSessionId(m_sessionId);
        closed.setPath(pathTo(u"table"_s, u"item"_s));
        QVERIFY(!closed.error().isEmpty());
        QCOMPARE(closed.model()->columnCount(), 0);
    }

    void copyAndStats()
    {
        TableBrowser browser(m_manager.get());
        browser.setSessionId(m_sessionId);
        browser.setPath(pathTo(u"table"_s, u"item"_s));
        QVERIFY(idle(browser));
        const ResultModel *model = browser.model();

        // Rows 4-5 (ids 4, 5), columns name..note; NULL copies as empty.
        QModelIndexList cells;
        for (int r = 3; r <= 4; ++r) {
            for (int c = 1; c <= 3; ++c)
                cells << model->index(r, c);
        }
        QCOMPARE(model->copyText(cells), u"item 4\t6\tn4\nitem 5\t7.5\t"_s);
        // A ragged selection keeps its rectangle with empty gaps.
        QCOMPARE(model->copyText({model->index(0, 0), model->index(1, 1)}), u"1\t\n\titem 2"_s);

        const QVariantMap prices
            = model->stats({model->index(0, 2), model->index(1, 2), model->index(2, 2)});
        QCOMPARE(prices.value(u"count"_s).toInt(), 3);
        QVERIFY(prices.value(u"numeric"_s).toBool());
        QCOMPARE(prices.value(u"sum"_s).toString(), u"9"_s);
        QCOMPARE(prices.value(u"avg"_s).toString(), u"3"_s);
        QCOMPARE(prices.value(u"min"_s).toString(), u"1.5"_s);
        QCOMPARE(prices.value(u"max"_s).toString(), u"4.5"_s);
        const QVariantMap mixed = model->stats({model->index(0, 1), model->index(0, 2)});
        QVERIFY(!mixed.value(u"numeric"_s).toBool());

        QVERIFY(model->widthHint(1) >= 7); // "item 10"
    }

    void cleanupTestCase()
    {
        m_manager.reset();
        m_store.reset();
        m_db.reset();
    }
};

QTEST_MAIN(TestTableBrowser)
#include "tst_table_browser.moc"
