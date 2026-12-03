// SPDX-License-Identifier: GPL-3.0-or-later
// Table browsing for object tabs (M1.11a) over a real SQLite session: pages in primary-key order,
// the row count (page, count(*)), views without a key, errors, disconnecting, and the
// ResultModel's headers, copy text and selection stats; filtering, sorting, quick-filter
// conditions, Copy as… formats and column order / visibility (M1.11b).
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
#include <QSqlRecord>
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

    QStringList targetRows(const QString &sql)
    {
        QStringList out;
        {
            QSqlDatabase db = QSqlDatabase::addDatabase(u"QSQLITE"_s, u"check"_s);
            db.setDatabaseName(m_dbFile);
            if (db.open()) {
                QSqlQuery q(sql, db);
                while (q.next()) {
                    QStringList row;
                    for (int c = 0; c < q.record().count(); ++c)
                        row << (q.isNull(c) ? u"NULL"_s : q.value(c).toString());
                    out << row.join(u'|');
                }
            }
        }
        QSqlDatabase::removeDatabase(u"check"_s);
        return out;
    }

    static QModelIndexList rowIndexes(const ResultModel &model, int row)
    {
        return {model.index(row, 0)};
    }

    static QStringList column(const ResultModel *model, int c)
    {
        QStringList out;
        for (int r = 0; r < model->rowCount(); ++r)
            out << model->index(r, c).data().toString();
        return out;
    }

private slots:
    void colourFamilies_data()
    {
        QTest::addColumn<int>("kind");
        QTest::addColumn<QString>("nativeType");
        QTest::addColumn<QString>("family");
        const auto row
            = [](const char *name, ValueKind kind, const QString &type, const QString &family) {
                  QTest::newRow(name) << int(kind) << type << family;
              };
        row("int", ValueKind::Int, u"int4"_s, u"integer"_s);
        row("unsigned", ValueKind::UInt, u"bigint unsigned"_s, u"integer"_s);
        row("double", ValueKind::Double, u"float8"_s, u"real"_s);
        row("decimal", ValueKind::Decimal, u"numeric(10,2)"_s, u"real"_s);
        row("varchar", ValueKind::Text, u"varchar(255)"_s, u"text"_s);
        row("mysql enum", ValueKind::Text, u"enum"_s, u"text"_s);
        row("bytea", ValueKind::Bytes, u"bytea"_s, u"binary"_s);
        row("date", ValueKind::Date, u"date"_s, u"datetime"_s);
        row("interval", ValueKind::Interval, u"interval"_s, u"datetime"_s);
        row("timestamptz", ValueKind::TimestampTz, u"timestamptz"_s, u"datetime"_s);
        row("bool", ValueKind::Bool, u"bool"_s, u"boolean"_s);
        row("jsonb", ValueKind::Json, u"jsonb"_s, u"json"_s);
        row("array", ValueKind::Array, u"_int4"_s, u"json"_s);
        row("uuid", ValueKind::Uuid, u"uuid"_s, u"uuid"_s);
        row("mariadb uuid", ValueKind::Text, u"uuid"_s, u"uuid"_s);
        row("pg point", ValueKind::Unknown, u"point"_s, u"spatial"_s);
        row("postgis", ValueKind::Unknown, u"public.geometry(Point,4326)"_s, u"spatial"_s);
        row("mysql geometry", ValueKind::Bytes, u"geometry"_s, u"spatial"_s);
        row("sqlite decl", ValueKind::Bytes, u"MULTIPOLYGON"_s, u"spatial"_s);
        row("inet", ValueKind::Unknown, u"inet"_s, u"network"_s);
        row("mariadb inet6", ValueKind::Text, u"inet6"_s, u"network"_s);
        row("money", ValueKind::Unknown, u"money"_s, u"other"_s);
    }

    void colourFamilies()
    {
        QFETCH(int, kind);
        QFETCH(QString, nativeType);
        QFETCH(QString, family);
        ColumnInfo c;
        c.kind = static_cast<ValueKind>(kind);
        c.nativeType = nativeType;
        QCOMPARE(ResultModel::familyOf(c), family);
    }

    void untypedColumnsUseTheValueKind()
    {
        ResultModel model;
        ColumnInfo untyped;
        untyped.name = u"x"_s; // SQLite expression: no declared type
        ColumnInfo typed;
        typed.name = u"t"_s;
        typed.kind = ValueKind::Text;
        model.reset({untyped, typed});
        model.append({.firstRow = 0,
                      .columnCount = 2,
                      .cells = {Value::fromDouble(1.5), Value::fromInt(1), Value::fromInt(2),
                                Value::text(u"a"_s), Value::null(), Value::text(u"b"_s)}});
        const auto family = [&model](int row, int column) {
            return model.index(row, column).data(ResultModel::FamilyRole).toString();
        };
        QCOMPARE(family(0, 0), u"real"_s);
        QCOMPARE(family(1, 0), u"integer"_s);
        QCOMPARE(family(2, 0), u"other"_s); // NULL
        QCOMPARE(family(0, 1), u"text"_s); // declared: the column's family for every value
    }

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
        // Grid editing (M2.1a): its own tables, the other tests keep their 25 items.
        sql << u"CREATE TABLE edits (id INTEGER PRIMARY KEY, name TEXT NOT NULL, "
               u"qty INTEGER DEFAULT 5)"_s
            << u"INSERT INTO edits VALUES (1, 'one', 1), (2, 'two', 2), (3, 'three', 3)"_s
            << u"CREATE TABLE nokey (a INTEGER, b TEXT)"_s
            << u"CREATE TABLE ukey (code TEXT NOT NULL, v INTEGER, UNIQUE (code))"_s;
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
        QVERIFY(!model->index(0, 2).data(ResultModel::FamilyRole).toString().isEmpty());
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

    void filterAndSort()
    {
        TableBrowser browser(m_manager.get());
        browser.setPageSize(10);
        browser.setSessionId(m_sessionId);
        browser.setPath(pathTo(u"table"_s, u"item"_s));
        QVERIFY(idle(browser));
        const ResultModel *model = browser.model();

        QSignalSpy queryChanged(&browser, &TableBrowser::queryChanged);
        browser.setWhere(u"  price > 30  "_s);
        QCOMPARE(browser.where(), u"price > 30"_s);
        QCOMPARE(queryChanged.count(), 1);
        QVERIFY(idle(browser));
        QVERIFY(browser.sql().contains(u"WHERE price > 30 ORDER BY \"id\""_s));
        QCOMPARE(column(model, 0), (QStringList{u"21"_s, u"22"_s, u"23"_s, u"24"_s, u"25"_s}));
        QCOMPARE(browser.totalRows(), 5);
        browser.countRows();
        QVERIFY(idle(browser));
        QCOMPARE(browser.totalRows(), 5); // count(*) honours the filter

        // Header clicks: asc → desc → off; Shift adds keys; the key breaks ties.
        browser.toggleSort(u"note"_s, false);
        QVERIFY(idle(browser));
        QVERIFY(browser.sql().contains(u"ORDER BY \"note\", \"id\""_s));
        browser.toggleSort(u"note"_s, false);
        QVERIFY(idle(browser));
        QVERIFY(browser.sql().contains(u"ORDER BY \"note\" DESC, \"id\""_s));
        browser.toggleSort(u"price"_s, true);
        QVERIFY(idle(browser));
        QVERIFY(browser.sql().contains(u"ORDER BY \"note\" DESC, \"price\", \"id\""_s));
        QCOMPARE(browser.sort().size(), 2);
        browser.toggleSort(u"price"_s, false); // plain click: only this column, next state
        QVERIFY(idle(browser));
        QVERIFY(browser.sql().contains(u"ORDER BY \"price\" DESC, \"id\""_s));
        QCOMPARE(column(model, 0).first(), u"25"_s);
        browser.toggleSort(u"price"_s, false);
        QVERIFY(idle(browser));
        QVERIFY(browser.sort().isEmpty());
        QVERIFY(browser.sql().endsWith(u"ORDER BY \"id\" LIMIT 11"_s));

        browser.setWhere(u"no_such_column = 1"_s);
        QVERIFY(idle(browser));
        QVERIFY(browser.error().contains(u"no_such_column"_s));
        browser.setWhere({});
        QVERIFY(idle(browser));
        QCOMPARE(browser.error(), QString());
        QCOMPARE(model->rowCount(), 10);
    }

    void conditions()
    {
        TableBrowser browser(m_manager.get());
        browser.setSessionId(m_sessionId);
        browser.setPath(pathTo(u"table"_s, u"item"_s));
        QVERIFY(idle(browser));
        const ResultModel *model = browser.model();

        const auto ids = [](const QVariantList &ops) {
            QStringList out;
            for (const QVariant &op : ops)
                out << op.toMap().value(u"id"_s).toString();
            return out;
        };
        QVERIFY(ids(browser.operatorsFor(u"price"_s)).contains(u"between"_s));
        QVERIFY(!ids(browser.operatorsFor(u"price"_s)).contains(u"contains"_s));
        QVERIFY(ids(browser.operatorsFor(u"name"_s)).contains(u"contains"_s));
        QVERIFY(ids(browser.operatorsFor(u"name"_s)).contains(u"isNull"_s));

        QCOMPARE(browser.condition(u"price"_s, u"ge"_s, u" 10 "_s), u"\"price\" >= 10"_s);
        QCOMPARE(browser.condition(u"price"_s, u"eq"_s, u"ten"_s), u"\"price\" = 'ten'"_s);
        QCOMPARE(browser.condition(u"name"_s, u"eq"_s, u"5"_s), u"\"name\" = '5'"_s);
        QCOMPARE(browser.condition(u"name"_s, u"contains"_s, u"it's"_s),
                 u"\"name\" LIKE '%it''s%'"_s);
        QCOMPARE(browser.condition(u"name"_s, u"startsWith"_s, u"item"_s),
                 u"\"name\" LIKE 'item%'"_s);
        QCOMPARE(browser.condition(u"price"_s, u"between"_s, u"1"_s, u"5"_s),
                 u"\"price\" BETWEEN 1 AND 5"_s);
        QCOMPARE(browser.condition(u"price"_s, u"between"_s, u"1"_s), QString());
        QCOMPARE(browser.condition(u"id"_s, u"in"_s, u"1, 2,,3"_s), u"\"id\" IN (1, 2, 3)"_s);
        QCOMPARE(browser.condition(u"note"_s, u"isNull"_s), u"\"note\" IS NULL"_s);
        QCOMPARE(browser.condition(u"note"_s, u"contains"_s), QString());

        // Quick filters from cells: row 5 (id 5) has a NULL note.
        QCOMPARE(browser.cellCondition(0, 1, u"eq"_s), u"\"name\" = 'item 1'"_s);
        QCOMPARE(browser.cellCondition(0, 0, u"ne"_s), u"\"id\" <> 1"_s);
        QCOMPARE(browser.cellCondition(4, 3, u"eq"_s), u"\"note\" IS NULL"_s);
        QCOMPARE(browser.cellCondition(4, 3, u"ne"_s), u"\"note\" IS NOT NULL"_s);
        QCOMPARE(browser.cellCondition(99, 0, u"eq"_s), QString());

        browser.addCondition(browser.cellCondition(4, 3, u"ne"_s));
        QCOMPARE(browser.where(), u"\"note\" IS NOT NULL"_s);
        QVERIFY(idle(browser));
        QCOMPARE(model->rowCount(), 20);
        browser.setWhere(u"id < 3 OR id > 23"_s);
        browser.addCondition(u"price > 2"_s);
        QCOMPARE(browser.where(), u"(id < 3 OR id > 23) AND price > 2"_s);
        QVERIFY(idle(browser));
        QCOMPARE(column(model, 0), (QStringList{u"2"_s, u"24"_s, u"25"_s}));
    }

    void copyAs()
    {
        TableBrowser browser(m_manager.get());
        browser.setSessionId(m_sessionId);
        browser.setPath(pathTo(u"table"_s, u"item"_s));
        QVERIFY(idle(browser));
        const ResultModel *model = browser.model();

        QModelIndexList cells; // ids 4, 5: name, price, note (NULL for 5)
        for (int r = 3; r <= 4; ++r) {
            for (int c = 1; c <= 3; ++c)
                cells << model->index(r, c);
        }
        QCOMPARE(browser.formatAs(cells, u"tsvHeader"_s),
                 u"name\tprice\tnote\nitem 4\t6\tn4\nitem 5\t7.5\t"_s);
        QCOMPARE(browser.formatAs(cells, u"csv"_s),
                 u"name,price,note\r\nitem 4,6,n4\r\nitem 5,7.5,"_s);
        QCOMPARE(browser.formatAs(cells, u"json"_s),
                 u"[\n  {\"name\": \"item 4\", \"price\": 6, \"note\": \"n4\"},\n"
                 u"  {\"name\": \"item 5\", \"price\": 7.5, \"note\": null}\n]"_s);
        QCOMPARE(browser.formatAs(cells, u"markdown"_s),
                 u"| name | price | note |\n| --- | ---: | --- |\n| item 4 | 6 | n4 |\n"
                 u"| item 5 | 7.5 | NULL |"_s);
        QCOMPARE(browser.formatAs(cells, u"insert"_s),
                 u"INSERT INTO \"main\".\"item\" (\"name\", \"price\", \"note\") VALUES "
                 u"('item 4', 6, 'n4');\n"
                 u"INSERT INTO \"main\".\"item\" (\"name\", \"price\", \"note\") VALUES "
                 u"('item 5', 7.5, NULL);"_s);
        QCOMPARE(browser.formatAs({model->index(0, 0), model->index(1, 0), model->index(2, 0)},
                                  u"inList"_s),
                 u"\"id\" IN (1, 2, 3)"_s);
        QCOMPARE(browser.formatAs(cells, u"nonsense"_s), QString());
        QVERIFY(browser.copyAs(cells, u"csv"_s));

        // RFC 4180 quoting.
        execInTarget({u"CREATE TABLE quoted (id INTEGER PRIMARY KEY, t TEXT)"_s,
                      u"INSERT INTO quoted VALUES (1, 'a,\"b\"')"_s});
        TableBrowser quoted(m_manager.get());
        quoted.setSessionId(m_sessionId);
        quoted.setPath(pathTo(u"table"_s, u"quoted"_s));
        QVERIFY(idle(quoted));
        QCOMPARE(quoted.formatAs({quoted.model()->index(0, 1)}, u"csv"_s),
                 u"t\r\n\"a,\"\"b\"\"\""_s);
        QCOMPARE(quoted.formatAs({quoted.model()->index(0, 1)}, u"json"_s),
                 u"[\n  {\"t\": \"a,\\\"b\\\"\"}\n]"_s);
    }

    void columnState()
    {
        TableBrowser browser(m_manager.get());
        browser.setPageSize(10);
        browser.setSessionId(m_sessionId);
        browser.setPath(pathTo(u"table"_s, u"item"_s));
        QVERIFY(idle(browser));
        ResultModel *model = browser.model();
        const auto headers = [model] {
            QStringList out;
            for (int c = 0; c < model->columnCount(); ++c)
                out << model->headerData(c, Qt::Horizontal, Qt::DisplayRole).toString();
            return out;
        };
        QCOMPARE(headers(), (QStringList{u"id"_s, u"name"_s, u"price"_s, u"note"_s}));

        QSignalSpy changed(model, &ResultModel::columnStateChanged);
        model->setColumnVisible(u"name"_s, false);
        QCOMPARE(changed.count(), 1);
        QCOMPARE(headers(), (QStringList{u"id"_s, u"price"_s, u"note"_s}));
        QCOMPARE(model->index(0, 1).data().toString(), u"1.5"_s);
        QVERIFY(model->index(0, 1).data(ResultModel::AlignRightRole).toBool());
        QCOMPARE(model->columnOf(u"name"_s), -1);
        QCOMPARE(model->columnOf(u"note"_s), 2);
        model->moveColumn(u"note"_s, -3);
        QCOMPARE(headers(), (QStringList{u"note"_s, u"id"_s, u"price"_s}));
        model->moveShownColumn(2, 1); // across the hidden "name"
        QCOMPARE(headers(), (QStringList{u"note"_s, u"price"_s, u"id"_s}));
        model->moveShownColumn(1, 2);
        QVERIFY(model->headerData(1, Qt::Horizontal, ResultModel::PrimaryKeyRole).toBool());
        QCOMPARE(model->copyText({model->index(0, 0), model->index(0, 1), model->index(0, 2)}),
                 u"n1\t1\t1.5"_s);

        const QVariantList all = model->allColumns(); // hidden ones too, in order
        QCOMPARE(all.size(), 4);
        QCOMPARE(all.at(0).toMap().value(u"name"_s).toString(), u"note"_s);
        QCOMPARE(all.at(3).toMap().value(u"name"_s).toString(), u"name"_s);
        QVERIFY(!all.at(3).toMap().value(u"visible"_s).toBool());

        // The state survives pages; quick filters use the shown columns' names.
        browser.nextPage();
        QVERIFY(idle(browser));
        QCOMPARE(headers(), (QStringList{u"note"_s, u"id"_s, u"price"_s}));
        QCOMPARE(browser.cellCondition(0, 1, u"eq"_s), u"\"id\" = 11"_s);

        // Restored state; unknown names are kept, everything hidden falls back to all.
        const QVariantMap saved = model->columnState();
        model->resetColumns();
        QCOMPARE(headers(), (QStringList{u"id"_s, u"name"_s, u"price"_s, u"note"_s}));
        model->setColumnState(saved);
        QCOMPARE(headers(), (QStringList{u"note"_s, u"id"_s, u"price"_s}));
        model->setColumnState(
            {{u"order"_s, QStringList{u"gone"_s, u"price"_s}},
             {u"hidden"_s, QStringList{u"id"_s, u"name"_s, u"price"_s, u"note"_s}}});
        QCOMPARE(model->columnCount(), 4);
        QCOMPARE(model->columnState().value(u"order"_s).toStringList().first(), u"price"_s);
        QVERIFY(model->columnState().value(u"order"_s).toStringList().contains(u"gone"_s));
    }

    // Staging (specs/data-grid.md §5): edits overlay the rows until applied or discarded.
    void stagingAndUndo()
    {
        ResultModel model;
        ColumnInfo id;
        id.name = u"id"_s;
        id.kind = ValueKind::Int;
        ColumnInfo name;
        name.name = u"name"_s;
        name.kind = ValueKind::Text;
        ColumnInfo blob;
        blob.name = u"data"_s;
        blob.kind = ValueKind::Bytes;
        model.reset({id, name, blob});
        model.append({.firstRow = 0,
                      .columnCount = 3,
                      .cells = {Value::fromInt(1), Value::text(u"a"_s), Value::null(),
                                Value::fromInt(2), Value::text(u"b"_s), Value::null()}});
        QVERIFY(!model.isEditable());
        QVERIFY(!model.setText(0, 1, u"x"_s));
        model.setEditing({0}, {}, {0});
        QVERIFY(model.isEditable());
        QVERIFY(model.isCellEditable(0, 1));
        QVERIFY(!model.isCellEditable(0, 2)); // binary: 2.1b

        QSignalSpy changed(&model, &ResultModel::changesChanged);
        QVERIFY(model.setText(0, 1, u"x"_s));
        QCOMPARE(model.changeCount(), 1);
        QVERIFY(changed.count() > 0);
        QCOMPARE(model.index(0, 1).data().toString(), u"x"_s);
        QCOMPARE(model.index(0, 1).data(ResultModel::EditStateRole).toString(), u"edited"_s);
        QCOMPARE(model.index(0, 0).data(ResultModel::EditStateRole).toString(), QString());
        QVERIFY(model.setText(0, 1, u"a"_s)); // back to the original: un-staged
        QCOMPARE(model.changeCount(), 0);
        QVERIFY(model.setText(0, 0, u"10"_s));
        QCOMPARE(model.value(0, 0).kind(), ValueKind::Int);

        const int inserted = model.insertRow();
        QCOMPARE(inserted, 2);
        QCOMPARE(model.rowCount(), 3);
        QCOMPARE(model.headerData(2, Qt::Vertical, Qt::DisplayRole).toString(), u"+"_s);
        QVERIFY(model.index(2, 1).data(ResultModel::IsDefaultRole).toBool());
        QCOMPARE(model.index(2, 1).data().toString(), u"DEFAULT"_s);
        QVERIFY(model.setText(2, 1, u"new"_s));
        model.deleteRows(rowIndexes(model, 1));
        QCOMPARE(model.index(1, 1).data(ResultModel::EditStateRole).toString(), u"deleted"_s);
        QCOMPARE(model.changeCount(), 3);

        ObjectPath table = ObjectPath{}.child({.kind = kind::Table, .name = u"t"_s, .oid = {}});
        QList<int> rows;
        const QList<RowChange> changes = model.changes(table, &rows);
        QCOMPARE(changes.size(), 3);
        QCOMPARE(rows, (QList<int>{0, 1, 2}));
        QCOMPARE(changes.at(0).kind, RowChange::Kind::Update);
        QCOMPARE(changes.at(0).key, (QList<RowChange::Column>{{u"id"_s, Value::fromInt(1)}}));
        QCOMPARE(changes.at(0).values, (QList<RowChange::Column>{{u"id"_s, Value::fromInt(10)}}));
        QCOMPARE(changes.at(1).kind, RowChange::Kind::Delete);
        QCOMPARE(changes.at(1).key, (QList<RowChange::Column>{{u"id"_s, Value::fromInt(2)}}));
        QCOMPARE(changes.at(2).kind, RowChange::Kind::Insert);
        QCOMPARE(changes.at(2).values,
                 (QList<RowChange::Column>{{u"name"_s, Value::text(u"new"_s)}}));

        // Duplicate leaves out the key (noCopy).
        QCOMPARE(model.duplicateRows(rowIndexes(model, 0)), 3);
        QVERIFY(model.index(3, 0).data(ResultModel::IsDefaultRole).toBool());
        QCOMPARE(model.index(3, 1).data().toString(), u"a"_s);

        model.undo(); // the duplicate
        QCOMPARE(model.rowCount(), 3);
        model.undo(); // the delete
        QCOMPARE(model.index(1, 1).data(ResultModel::EditStateRole).toString(), QString());
        QVERIFY(model.canRedo());
        model.redo();
        QCOMPARE(model.index(1, 1).data(ResultModel::EditStateRole).toString(), u"deleted"_s);
        model.deleteRows(rowIndexes(model, 1)); // toggles back
        QCOMPARE(model.index(1, 1).data(ResultModel::EditStateRole).toString(), QString());

        model.setNull({model.index(0, 1)});
        QVERIFY(model.index(0, 1).data(ResultModel::IsNullRole).toBool());
        model.revertRows(rowIndexes(model, 0));
        QCOMPARE(model.index(0, 1).data().toString(), u"a"_s);
        QCOMPARE(model.index(0, 0).data().toString(), u"1"_s);

        model.discardChanges();
        QCOMPARE(model.changeCount(), 0);
        QCOMPARE(model.rowCount(), 2);
        QVERIFY(model.isEditable());
    }

    void readOnlyReasons()
    {
        const auto reason = [this](const QString &kind, const QString &name) {
            TableBrowser browser(m_manager.get());
            browser.setSessionId(m_sessionId);
            browser.setPath(pathTo(kind, name));
            if (!idle(browser))
                return u"(timeout)"_s;
            QTest::qWait(50); // the table definition
            return browser.readOnlyReason();
        };
        QCOMPARE(reason(u"table"_s, u"edits"_s), QString());
        QCOMPARE(reason(u"table"_s, u"ukey"_s), QString()); // unique NOT NULL key
        QVERIFY(!reason(u"table"_s, u"nokey"_s).isEmpty());
        QVERIFY(!reason(u"view"_s, u"cheap"_s).isEmpty());
    }

    // Apply: one transaction; a statement that fails (or matches no row) rolls all back.
    void applyAndRollback()
    {
        TableBrowser browser(m_manager.get());
        browser.setSessionId(m_sessionId);
        browser.setPath(pathTo(u"table"_s, u"edits"_s));
        QVERIFY(idle(browser));
        ResultModel *model = browser.model();
        QTRY_VERIFY(model->isEditable());
        QCOMPARE(model->rowCount(), 3);

        QVERIFY(model->setText(0, 1, u"uno"_s));
        model->deleteRows({model->index(1, 0)});
        const int row = model->insertRow();
        QVERIFY(model->setText(row, 1, u"four"_s));
        QCOMPARE(browser.changeSql(),
                 (QStringList{u"UPDATE \"main\".\"edits\" SET \"name\" = 'uno' WHERE \"id\" = 1"_s,
                              u"DELETE FROM \"main\".\"edits\" WHERE \"id\" = 2"_s,
                              u"INSERT INTO \"main\".\"edits\" (\"name\") VALUES ('four')"_s}));

        QSignalSpy applied(&browser, &TableBrowser::applied);
        browser.apply();
        QVERIFY(browser.isApplying());
        QTRY_COMPARE(applied.count(), 1);
        QCOMPARE(applied.at(0).at(0).toInt(), 3);
        QCOMPARE(browser.applyError(), QString());
        QCOMPARE(targetRows(u"SELECT id, name, qty FROM edits ORDER BY id"_s),
                 (QStringList{u"1|uno|1"_s, u"3|three|3"_s, u"4|four|5"_s}));
        QVERIFY(idle(browser)); // reloaded: the default and the new key from the server
        QCOMPARE(model->changeCount(), 0);
        QCOMPARE(column(model, 2), (QStringList{u"1"_s, u"3"_s, u"5"_s}));

        // Row 3 goes away behind our back: its UPDATE matches nothing, the INSERT before it
        // is rolled back and the changes stay staged.
        model->insertRow();
        QVERIFY(model->setText(3, 1, u"five"_s));
        QVERIFY(model->setText(1, 1, u"tres"_s));
        execInTarget({u"DELETE FROM edits WHERE id = 3"_s});
        browser.apply();
        QTRY_VERIFY(!browser.isApplying());
        QVERIFY(!browser.applyError().isEmpty());
        QVERIFY(
            !model->headerData(1, Qt::Vertical, ResultModel::RowErrorRole).toString().isEmpty());
        QCOMPARE(model->changeCount(), 2);
        QCOMPARE(targetRows(u"SELECT id, name FROM edits ORDER BY id"_s),
                 (QStringList{u"1|uno"_s, u"4|four"_s}));

        // Paging with staged changes asks first; cancelling stays on the page.
        QSignalSpy pending(&browser, &TableBrowser::changesPending);
        browser.setWhere(u"id > 1"_s);
        QCOMPARE(pending.count(), 1);
        browser.cancelPending();
        QCOMPARE(browser.where(), QString());
        QCOMPARE(model->changeCount(), 2);
        // Discarding runs the deferred action.
        browser.setWhere(u"id > 1"_s);
        QCOMPARE(pending.count(), 2);
        browser.discardChanges();
        QVERIFY(idle(browser));
        QCOMPARE(browser.where(), u"id > 1"_s);
        QCOMPARE(model->changeCount(), 0);
        QCOMPARE(browser.applyError(), QString());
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
