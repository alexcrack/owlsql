// SPDX-License-Identifier: GPL-3.0-or-later
// Table browsing for object tabs (M1.11a) over a real SQLite session: pages in primary-key order,
// the row count (page, count(*)), views without a key, errors, disconnecting, and the
// ResultModel's headers, copy text and selection stats; filtering, sorting, quick-filter
// conditions, Copy as… formats and column order / visibility (M1.11b).
#include "appdatabase.h"
#include "objectaction.h"
#include "objecteditor.h"
#include "owl/core/driverregistry.h"
#include "resultmodel.h"
#include "secretstore.h"
#include "sessionmanager.h"
#include "sessionstore.h"
#include "sqlitedriver.h"
#include "tablebrowser.h"
#include "tablestructure.h"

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
    void colorFamilies_data()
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

    void colorFamilies()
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
            << u"CREATE TABLE ukey (code TEXT NOT NULL, v INTEGER, UNIQUE (code))"_s
            // M2.1b-2: a value larger than the grid preview (64 KB), and JSON.
            << u"CREATE TABLE big (id INTEGER PRIMARY KEY, body TEXT, doc JSON)"_s
            << u"INSERT INTO big VALUES (1, 'short', '{\"b\":1,\"a\":[1,2]}'), "
               u"(2, printf('%.*c', 100000, 'x'), NULL)"_s
            // M2.1b-4: bytes, one larger than the preview.
            << u"CREATE TABLE blobs (id INTEGER PRIMARY KEY, data BLOB)"_s
            << u"INSERT INTO blobs VALUES (1, X'00FF'), (2, zeroblob(100000)), (3, NULL)"_s
            // M2.2: foreign keys, one of them on two columns.
            << u"CREATE TABLE category (id INTEGER PRIMARY KEY, code TEXT, title TEXT UNIQUE)"_s
            << u"WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n WHERE i < 119) "
               u"INSERT INTO category SELECT i, 'c' || i, 'Category ' || i FROM n"_s
            << u"INSERT INTO category VALUES (120, 'odd', 'Tools_100%')"_s
            << u"CREATE TABLE pair (x INTEGER, y TEXT, PRIMARY KEY (x, y))"_s
            << u"INSERT INTO pair VALUES (1, 'p')"_s
            << u"CREATE TABLE gadget (id INTEGER PRIMARY KEY, name TEXT, "
               u"category_id INTEGER REFERENCES category (id), x INTEGER, y TEXT, "
               u"FOREIGN KEY (x, y) REFERENCES pair (x, y))"_s
            << u"INSERT INTO gadget VALUES (1, 'g1', 3, 1, 'p'), (2, 'g2', NULL, NULL, NULL)"_s;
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

    // A structure tab's definition (decision 212): columns with their keys, indexes, foreign keys,
    // the CREATE text; a view has columns only; reloading after DDL shows the change.
    void structure()
    {
        TableStructure structure(m_manager.get());
        structure.setSessionId(m_sessionId);
        structure.setPath(pathTo(u"table"_s, u"gadget"_s));
        structure.componentComplete();
        QTRY_VERIFY(structure.isLoaded());
        QTRY_VERIFY(!structure.ddl().isEmpty());
        QCOMPARE(structure.error(), QString());
        QCOMPARE(structure.table().value(u"name"_s).toString(), u"gadget"_s);
        QCOMPARE(structure.driverId(), u"sqlite"_s);
        const QVariantList columns = structure.columns();
        QCOMPARE(columns.size(), 5);
        QCOMPARE(columns.at(0).toMap().value(u"name"_s).toString(), u"id"_s);
        QCOMPARE(columns.at(0).toMap().value(u"primaryKey"_s).toInt(), 1);
        QVERIFY(!columns.at(0).toMap().value(u"foreignKey"_s).toBool());
        QCOMPARE(columns.at(2).toMap().value(u"name"_s).toString(), u"category_id"_s);
        QCOMPARE(columns.at(2).toMap().value(u"primaryKey"_s).toInt(), 0);
        QVERIFY(columns.at(2).toMap().value(u"foreignKey"_s).toBool());
        QCOMPARE(structure.foreignKeys().size(), 2);
        QVERIFY(structure.ddl().contains(u"CREATE TABLE"_s));
        const QVariantList indexes = structure.indexes();
        QVERIFY(!indexes.isEmpty());
        QCOMPARE(indexes.first().toMap().value(u"kind"_s).toString(), u"primary"_s);

        // The composite key keeps its order.
        TableStructure pair(m_manager.get());
        pair.setSessionId(m_sessionId);
        pair.setPath(pathTo(u"table"_s, u"pair"_s));
        pair.componentComplete();
        QTRY_VERIFY(pair.isLoaded());
        QCOMPARE(pair.columns().at(1).toMap().value(u"primaryKey"_s).toInt(), 2);

        TableStructure view(m_manager.get());
        view.setSessionId(m_sessionId);
        view.setPath(pathTo(u"view"_s, u"cheap"_s));
        view.componentComplete();
        QTRY_VERIFY(view.isLoaded());
        QCOMPARE(view.table().value(u"kind"_s).toString(), u"view"_s);
        QCOMPARE(view.columns().size(), 2);
        QVERIFY(view.indexes().isEmpty());

        // DDL elsewhere (here: straight into the file) shows after a reload.
        execInTarget({u"CREATE INDEX gadget_name ON gadget (name)"_s});
        QSignalSpy changed(&structure, &TableStructure::definitionChanged);
        structure.reload();
        QTRY_VERIFY(!changed.isEmpty());
        QTRY_VERIFY(!structure.isLoading());
        bool found = false;
        for (const QVariant &index : structure.indexes())
            found = found || index.toMap().value(u"name"_s).toString() == u"gadget_name"_s;
        QVERIFY(found);
        execInTarget({u"DROP INDEX gadget_name"_s});

        // Disconnected: what was loaded stays.
        m_manager->close(m_sessionId);
        QTRY_VERIFY(!structure.isConnected());
        QVERIFY(structure.isLoaded());
    }

    // Structure editing state (decision 212): staged rows keep the name they had; SQLite has no
    // editing yet (slice d), so nothing is planned and the tab says why.
    void structureEdits()
    {
        TableStructure structure(m_manager.get());
        structure.setSessionId(m_sessionId);
        structure.setPath(pathTo(u"table"_s, u"gadget"_s));
        structure.componentComplete();
        QTRY_VERIFY(structure.isLoaded());
        QCOMPARE(structure.lockReason(), QString()); // the rebuild covers SQLite (decision 215)
        QVERIFY(structure.canReorder());
        QVERIFY(!structure.editFeatures().value(u"comments"_s).toBool());
        QCOMPARE(structure.changeCount(), 0);
        QCOMPARE(structure.tableName(), u"gadget"_s);

        const auto row = [&structure](int i) {
            return structure.columns().at(i).toMap();
        };
        QVERIFY(structure.setColumnValue(1, u"name"_s, u"title"_s));
        QCOMPARE(row(1).value(u"name"_s).toString(), u"title"_s);
        QCOMPARE(row(1).value(u"origin"_s).toString(), u"name"_s);
        QCOMPARE(row(1).value(u"state"_s).toString(), u"edited"_s);
        QCOMPARE(row(1).value(u"changed"_s).toStringList(), QStringList{u"name"_s});
        QCOMPARE(structure.changeCount(), 1);
        QVERIFY(!structure.setColumnValue(1, u"autoIncrement"_s, true)); // new columns only
        QVERIFY(!structure.setColumnValue(99, u"name"_s, u"x"_s));

        // Removing an existing column marks it, and takes the foreign key on it along (decision
        // 214); removing it again restores both.
        const auto fkOn = [&structure](const QString &column) {
            for (const QVariant &fk : structure.foreignKeys()) {
                if (fk.toMap().value(u"columns"_s).toStringList().contains(column))
                    return fk.toMap();
            }
            return QVariantMap();
        };
        structure.removeColumn(2);
        QCOMPARE(row(2).value(u"state"_s).toString(), u"removed"_s);
        QVERIFY(!structure.setColumnValue(2, u"type"_s, u"TEXT"_s));
        QCOMPARE(fkOn(u"category_id"_s).value(u"state"_s).toString(), u"removed"_s);
        QCOMPARE(fkOn(u"category_id"_s).value(u"goesWith"_s).toString(), u"category_id"_s);
        QCOMPARE(structure.changeCount(), 3);
        QVERIFY(structure.change().after.foreignKeys.size() < structure.foreignKeys().size());
        structure.removeColumn(2);
        QCOMPARE(row(2).value(u"state"_s).toString(), QString());
        QCOMPARE(fkOn(u"category_id"_s).value(u"state"_s).toString(), QString());

        // A renamed column stays in its keys: the key isn't edited by it.
        QVERIFY(structure.setColumnValue(2, u"name"_s, u"cat"_s));
        QCOMPARE(fkOn(u"cat"_s).value(u"state"_s).toString(), QString());
        QCOMPARE(structure.columns().at(2).toMap().value(u"foreignKey"_s).toBool(), true);
        structure.revertColumn(2);
        QVERIFY(!fkOn(u"category_id"_s).isEmpty());

        // New columns go after the row given, or at the end; any column moves.
        const int first = structure.addColumn();
        QCOMPARE(first, 5);
        const int second = structure.addColumn();
        QCOMPARE(second, 6);
        QCOMPARE(row(5).value(u"state"_s).toString(), u"new"_s);
        QCOMPARE(row(5).value(u"name"_s).toString(), u"column_1"_s);
        QVERIFY(structure.setColumnValue(5, u"autoIncrement"_s, true));
        QVERIFY(structure.canMove(5, -1));
        QVERIFY(structure.canMove(6, -1));
        QVERIFY(structure.moveColumn(6, -1));
        QCOMPARE(row(5).value(u"name"_s).toString(), u"column_2"_s);
        QCOMPARE(structure.changeCount(), 3);

        // The change as the dialect gets it.
        const TableChange change = structure.change();
        QCOMPARE(change.after.columns.size(), 7);
        QCOMPARE(change.origins.at(1), u"name"_s);
        QCOMPARE(change.after.columns.at(1).name, u"title"_s);
        QVERIFY(change.origins.at(5).isEmpty());

        structure.setTableName(u"widget"_s);
        structure.setTableComment(u"Things"_s);
        QCOMPARE(structure.changeCount(), 5);
        QVERIFY(structure.statements().isEmpty()); // SQLite has no comments
        QVERIFY(structure.previewError().contains(u"comments"_s));
        structure.setTableComment(QString());
        QCOMPARE(structure.changeCount(), 4);
        QVERIFY(structure.previewError().contains(u"INTEGER PRIMARY KEY"_s)); // autoIncrement
        QVERIFY(structure.setColumnValue(6, u"autoIncrement"_s, false));
        // Columns added at the end and a rename: plain ALTER TABLEs.
        QVERIFY2(!structure.statements().isEmpty(), qPrintable(structure.previewError()));
        QCOMPARE(structure.statements().last(),
                 uR"(ALTER TABLE "main"."gadget" RENAME TO "widget")"_s);
        QVERIFY(!structure.changesSettings());
        // A new column first: rebuilt, the PRAGMAs lead the preview.
        QVERIFY(structure.moveColumn(5, -5));
        QCOMPARE(structure.statements().first(), u"PRAGMA foreign_keys = OFF"_s);
        QVERIFY(structure.changesSettings());
        QVERIFY(structure.isTransactional());
        QVERIFY(structure.moveColumn(0, 5));
        structure.removeColumn(6); // new: gone
        QCOMPARE(structure.columns().size(), 6);
        structure.revertColumn(1);
        QCOMPARE(row(1).value(u"name"_s).toString(), u"name"_s);

        // Keys, foreign keys and checks are edited too.
        QCOMPARE(structure.sectionLock(u"indexes"_s), QString());
        QVERIFY(structure.addItem(u"indexes"_s, u"index"_s) >= 0);
        QCOMPARE(structure.indexes().first().toMap().value(u"kind"_s).toString(), u"primary"_s);

        structure.discard();
        QCOMPARE(structure.changeCount(), 0);
        QCOMPARE(structure.columns().size(), 5);
        QCOMPARE(structure.tableName(), u"gadget"_s);

        // Applied: a type change and a new check rebuild the table, a failing one rolls back.
        execInTarget({u"CREATE TABLE reshaped (id INTEGER PRIMARY KEY, qty TEXT, note TEXT)"_s,
                      u"CREATE INDEX reshaped_qty ON reshaped (qty)"_s,
                      u"INSERT INTO reshaped VALUES (1, '5', 'a'), (2, '7', NULL)"_s});
        TableStructure reshaped(m_manager.get());
        reshaped.setSessionId(m_sessionId);
        reshaped.setPath(pathTo(u"table"_s, u"reshaped"_s));
        reshaped.componentComplete();
        QTRY_VERIFY(reshaped.isLoaded());
        QVERIFY(reshaped.setColumnValue(1, u"type"_s, u"INTEGER"_s));
        QVERIFY(reshaped.setColumnValue(2, u"nullable"_s, false)); // row 2 has NULL
        QVERIFY(reshaped.statements().size() > 4);
        reshaped.apply();
        QTRY_VERIFY(!reshaped.isApplying());
        QVERIFY(reshaped.applyError().contains(u"NOT NULL"_s));
        QCOMPARE(reshaped.changeCount(), 2); // still staged

        QVERIFY(reshaped.setColumnValue(2, u"nullable"_s, true));
        const int check = reshaped.addItem(u"checks"_s);
        QVERIFY(check >= 0);
        QVERIFY(reshaped.setItemValue(u"checks"_s, check, u"expression"_s, u"qty > 0"_s));
        QSignalSpy reloaded(&reshaped, &TableStructure::definitionChanged);
        reshaped.apply();
        QTRY_VERIFY(!reshaped.isApplying());
        QVERIFY2(reshaped.applyError().isEmpty(), qPrintable(reshaped.applyError()));
        QTRY_VERIFY(reloaded.count() >= 1); // the server's own definition, reloaded
        QTRY_COMPARE(reshaped.columns().at(1).toMap().value(u"type"_s).toString(), u"INTEGER"_s);
        QCOMPARE(reshaped.changeCount(), 0);
        QCOMPARE(reshaped.checks().size(), 1);
        QCOMPARE(reshaped.indexes().size(), 2); // the primary key and reshaped_qty, recreated
        {
            QSqlDatabase db = QSqlDatabase::addDatabase(u"QSQLITE"_s, u"check"_s);
            db.setDatabaseName(m_dbFile);
            QVERIFY(db.open());
            QSqlQuery q(u"SELECT group_concat(typeof(qty)) FROM reshaped"_s, db);
            QVERIFY(q.next());
            QCOMPARE(q.value(0).toString(), u"integer,integer"_s);
        }
        QSqlDatabase::removeDatabase(u"check"_s);

        // Views are never edited.
        TableStructure view(m_manager.get());
        view.setSessionId(m_sessionId);
        view.setPath(pathTo(u"view"_s, u"cheap"_s));
        view.componentComplete();
        QTRY_VERIFY(view.isLoaded());
        QVERIFY(view.lockReason().contains(u"Only tables"_s));
    }

    // New Table… (decision 216): a table path without a name edits an empty definition; Apply
    // creates it, and the tab carries on as the table's own.
    void newTable()
    {
        QVariantList path = pathTo(u"table"_s, QString());
        QVariantMap last = path.last().toMap();
        last.insert(u"oid"_s, u"new-1"_s);
        path.last() = last;
        TableStructure created(m_manager.get());
        created.setSessionId(m_sessionId);
        created.setPath(path);
        created.componentComplete();
        QVERIFY(created.isCreating());
        QVERIFY(created.isLoaded());
        QCOMPARE(created.lockReason(), QString());
        QCOMPARE(created.changeCount(), 0);
        QCOMPARE(created.columns().size(), 0);

        const int id = created.addColumn();
        QVERIFY(created.setColumnValue(id, u"name"_s, u"id"_s));
        QVERIFY(created.setColumnValue(id, u"type"_s, u"INTEGER"_s));
        QVERIFY(created.setColumnValue(id, u"autoIncrement"_s, true));
        const int label = created.addColumn();
        QVERIFY(created.setColumnValue(label, u"name"_s, u"label"_s));
        QVERIFY(created.setColumnValue(label, u"nullable"_s, false));
        const int key = created.addItem(u"indexes"_s, u"primary"_s);
        QVERIFY(key >= 0);
        QVERIFY(created.setItemValue(u"indexes"_s, key, u"columns"_s, u"id"_s));
        const int index = created.addItem(u"indexes"_s, u"index"_s);
        QVERIFY(created.setItemValue(u"indexes"_s, index, u"columns"_s, u"label"_s));
        const int check = created.addItem(u"checks"_s);
        QVERIFY(created.setItemValue(u"checks"_s, check, u"expression"_s, u"label <> ''"_s));
        QVERIFY(created.previewError().contains(u"name"_s)); // the table has none yet

        created.setTableName(u"fresh"_s);
        // Names made from the table's follow it.
        QCOMPARE(created.checks().first().toMap().value(u"name"_s).toString(), u"fresh_check1"_s);
        QVERIFY2(!created.statements().isEmpty(), qPrintable(created.previewError()));
        QCOMPARE(created.statements().first(), uR"(CREATE TABLE "main"."fresh" (
    "id" INTEGER PRIMARY KEY AUTOINCREMENT,
    "label" text NOT NULL,
    CONSTRAINT "fresh_check1" CHECK (label <> '')
))"_s);
        QCOMPARE(created.statements().size(), 2); // and the index
        QVERIFY(!created.changesSettings());

        QSignalSpy applied(&created, &TableStructure::applied);
        created.apply();
        QTRY_VERIFY(!created.isApplying());
        QVERIFY2(created.applyError().isEmpty(), qPrintable(created.applyError()));
        QCOMPARE(applied.count(), 1);
        QVERIFY(!created.isCreating());
        const QVariantMap now = applied.first().first().toList().last().toMap();
        QCOMPARE(now.value(u"name"_s).toString(), u"fresh"_s);
        QCOMPARE(now.value(u"oid"_s).toString(), QString());
        // The server's own definition replaces the applied one.
        QTRY_VERIFY(created.ddl().contains(u"CREATE TABLE"_s));
        QCOMPARE(created.changeCount(), 0);
        QCOMPARE(created.columns().size(), 2);
        QCOMPARE(created.checks().size(), 1);
        QCOMPARE(created.indexes().size(), 2);
        QCOMPARE(targetRows(u"SELECT name FROM sqlite_schema WHERE tbl_name = 'fresh' "
                            u"AND type = 'index'"_s),
                 QStringList{u"fresh_idx1"_s});
    }

    // A view in its object editor (decision 254): read with its CREATE text; an edit makes the
    // statements, which the DDL tab shows; typing into the DDL takes over until back to the form;
    // apply runs it and reads the view again; a new view is created and the editor follows it.
    void objectEditor()
    {
        ObjectEditor editor(m_manager.get());
        editor.setSessionId(m_sessionId);
        editor.setPath(pathTo(u"view"_s, u"cheap"_s));
        editor.componentComplete();
        QTRY_VERIFY(editor.isLoaded());
        QCOMPARE(editor.error(), QString());
        QCOMPARE(editor.kind(), u"view"_s);
        QVERIFY(!editor.isCreating());
        QCOMPARE(editor.lockReason(), QString());
        QCOMPARE(editor.original().value(u"query"_s).toString(),
                 u"SELECT name, price FROM item WHERE price < 6"_s);
        QCOMPARE(editor.columns().size(), 2);
        QVERIFY(editor.ddl().startsWith(u"CREATE VIEW cheap"_s));
        QCOMPARE(editor.changeCount(), 0);
        QVERIFY(editor.statements().isEmpty());
        QVERIFY(!editor.features().value(u"viewComments"_s).toBool());
        QVERIFY(!editor.set(u"comment"_s, u"no comments in SQLite"_s));

        QVERIFY(editor.set(u"query"_s, u"SELECT name, price FROM item WHERE price < 7"_s));
        QCOMPARE(editor.changed(), QStringList{u"query"_s});
        QCOMPARE(editor.statements().size(), 2); // drop and create
        QVERIFY(editor.ddl().startsWith(u"DROP VIEW \"main\".\"cheap\";\n\nCREATE VIEW"_s));
        QVERIFY(editor.isTransactional());

        // Typed into the DDL: it takes over; back to the form brings the statements again.
        const QString typed = u"DROP VIEW cheap; CREATE VIEW cheap AS SELECT name, price FROM "
                              "item WHERE price < 8;"_s;
        editor.setDdl(typed);
        QVERIFY(editor.isHandEdited());
        QCOMPARE(editor.ddl(), typed);
        QCOMPARE(editor.statements().size(), 2);
        QCOMPARE(editor.statements().last(),
                 u"CREATE VIEW cheap AS SELECT name, price FROM item WHERE price < 8"_s);
        QVERIFY(!editor.set(u"name"_s, u"x"_s)); // the form waits for back to the form
        editor.backToForm();
        QVERIFY(!editor.isHandEdited());
        QCOMPARE(editor.changed(), QStringList{u"query"_s});

        QSignalSpy applied(&editor, &ObjectEditor::applied);
        editor.apply();
        QTRY_VERIFY(!editor.isApplying());
        QVERIFY2(editor.applyError().isEmpty(), qPrintable(editor.applyError()));
        QCOMPARE(applied.count(), 1);
        QTRY_VERIFY(editor.ddl().contains(u"price < 7"_s));
        QCOMPARE(editor.changeCount(), 0);

        // A hand-typed script that fails names its statement and keeps the edit.
        editor.setDdl(u"DROP VIEW cheap; CREATE VIEW cheap AS SELEC 1"_s);
        editor.apply();
        QTRY_VERIFY(!editor.isApplying());
        QVERIFY(!editor.applyError().isEmpty());
        QVERIFY(editor.failedStatement().startsWith(u"CREATE VIEW cheap"_s));
        QVERIFY(editor.isHandEdited());
        QCOMPARE(targetRows(u"SELECT name FROM sqlite_schema WHERE name = 'cheap'"_s),
                 QStringList{u"cheap"_s}); // rolled back
        editor.discard();
        QVERIFY(!editor.isHandEdited());

        // A new view.
        ObjectEditor created(m_manager.get());
        created.setSessionId(m_sessionId);
        created.setPath(pathTo(u"view"_s, QString()));
        created.componentComplete();
        QVERIFY(created.isCreating());
        QVERIFY(created.isLoaded());
        QCOMPARE(created.values().value(u"schema"_s).toString(), u"main"_s);
        QVERIFY(created.set(u"query"_s, u"SELECT 1 AS one"_s));
        QVERIFY(created.previewError().contains(u"name"_s));
        QVERIFY(created.set(u"name"_s, u"fresh_view"_s));
        QCOMPARE(created.statements(),
                 QStringList{u"CREATE VIEW \"main\".\"fresh_view\" AS\nSELECT 1 AS one"_s});
        QSignalSpy createdSpy(&created, &ObjectEditor::applied);
        created.apply();
        QTRY_VERIFY(!created.isApplying());
        QVERIFY2(created.applyError().isEmpty(), qPrintable(created.applyError()));
        QCOMPARE(createdSpy.count(), 1);
        QVERIFY(!created.isCreating());
        QTRY_VERIFY(created.ddl().startsWith(u"CREATE VIEW"_s));
        QCOMPARE(created.columns().size(), 1);
        execInTarget({u"DROP VIEW fresh_view"_s});

        // Not a view: says so.
        ObjectEditor table(m_manager.get());
        table.setSessionId(m_sessionId);
        table.setPath(pathTo(u"table"_s, u"item"_s));
        table.componentComplete();
        QVERIFY(!table.error().isEmpty());
        QVERIFY(!table.isLoaded());
    }

    // Drop… and Rename… (database-objects.md §1): the statement first, then run; a renamed
    // SQLite view is dropped and created under the new name.
    void objectAction()
    {
        execInTarget({u"CREATE VIEW doomed AS SELECT name FROM item"_s});

        ObjectAction rename(m_manager.get());
        rename.prepare(m_sessionId, pathTo(u"view"_s, u"doomed"_s), u"rename"_s);
        QVERIFY(!rename.canCascade());
        QTRY_VERIFY(!rename.isLoading());
        QCOMPARE(rename.lockReason(), QString());
        QCOMPARE(rename.newName(), u"doomed"_s);
        QVERIFY(rename.statements().isEmpty()); // the same name: nothing to do
        rename.setNewName(u" saved "_s);
        QCOMPARE(rename.newName(), u"saved"_s);
        QCOMPARE(rename.statements().size(), 2);
        QVERIFY(rename.statements().first().startsWith(u"DROP VIEW"_s));
        QVERIFY(rename.isTransactional());
        QSignalSpy renamed(&rename, &ObjectAction::done);
        rename.run();
        QTRY_COMPARE(renamed.count(), 1);
        QCOMPARE(rename.error(), QString());
        QCOMPARE(ObjectPath::fromVariant(renamed.first().first().toList()).last().name, u"saved"_s);
        QCOMPARE(targetRows(u"SELECT name FROM sqlite_schema WHERE type = 'view' AND name IN "
                            "('doomed', 'saved')"_s),
                 QStringList{u"saved"_s});

        ObjectAction drop(m_manager.get());
        drop.prepare(m_sessionId, pathTo(u"view"_s, u"saved"_s), u"drop"_s);
        QCOMPARE(drop.lockReason(), QString());
        QVERIFY(!drop.canCascade()); // SQLite has no DROP … CASCADE
        QCOMPARE(drop.statements(), QStringList{u"DROP VIEW \"main\".\"saved\""_s});
        QCOMPARE(drop.destructive().size(), 1);
        QSignalSpy dropped(&drop, &ObjectAction::done);
        drop.run();
        QTRY_COMPARE(dropped.count(), 1);
        QVERIFY(targetRows(u"SELECT name FROM sqlite_schema WHERE name = 'saved'"_s).isEmpty());

        // Failing: the error stays, nothing is done.
        drop.prepare(m_sessionId, pathTo(u"view"_s, u"saved"_s), u"drop"_s);
        drop.run();
        QTRY_VERIFY(!drop.isRunning());
        QVERIFY(!drop.error().isEmpty());
        QCOMPARE(dropped.count(), 1);

        // Tables aren't renamed here.
        ObjectAction table(m_manager.get());
        table.prepare(m_sessionId, pathTo(u"table"_s, u"item"_s), u"rename"_s);
        QVERIFY(!table.lockReason().isEmpty());
        QVERIFY(table.statements().isEmpty());
    }

    // A SQLite trigger through the object editor and Rename… / Drop… (decision 259): created
    // from the database's group, its table picked; changed (dropped and created in one
    // transaction); renamed; dropped. No events in SQLite.
    void triggers()
    {
        const ObjectPath group
            = ObjectPath{}
                  .child({.kind = owl::kind::Database, .name = u"main"_s, .oid = {}})
                  .child({.kind = owl::kind::Group, .name = owl::group::Triggers, .oid = {}});
        ObjectEditor created(m_manager.get());
        created.setSessionId(m_sessionId);
        created.setPath(
            group.child({.kind = owl::kind::Trigger, .name = {}, .oid = {}}).toVariant());
        created.componentComplete();
        QTRY_VERIFY(created.isLoaded());
        QVERIFY(created.isCreating());
        QCOMPARE(created.lockReason(), QString());
        QTRY_VERIFY(created.tables().contains(u"item"_s));
        QVERIFY(created.tables().contains(u"cheap"_s)); // INSTEAD OF on views
        QVERIFY(created.features().value(u"triggerWhen"_s).toBool());
        QVERIFY(!created.features().value(u"events"_s).toBool());
        QVERIFY(!created.set(u"function"_s, u"f"_s)); // PostgreSQL's
        QVERIFY(!created.set(u"forEachRow"_s, false));
        QVERIFY(created.set(u"name"_s, u"item_note"_s));
        QVERIFY(created.set(u"table"_s, u"item"_s));
        QVERIFY(created.set(u"timing"_s, u"after"_s));
        QVERIFY(created.set(u"events"_s, QStringList{u"UPDATE"_s}));
        QVERIFY(created.set(u"updateColumns"_s, QStringList{u"price"_s}));
        QVERIFY(created.set(u"when"_s, u"new.price > 100"_s));
        QVERIFY(created.set(u"body"_s, u"UPDATE item SET note = 'pricey' WHERE id = new.id"_s));
        QVERIFY2(created.previewError().isEmpty(), qPrintable(created.previewError()));
        QCOMPARE(created.statements().size(), 1);
        QSignalSpy createdSpy(&created, &ObjectEditor::applied);
        created.apply();
        QTRY_VERIFY(!created.isApplying());
        QVERIFY2(created.applyError().isEmpty(), qPrintable(created.applyError()));
        QCOMPARE(createdSpy.count(), 1);
        QTRY_VERIFY(!created.isCreating() && !created.isLoading());
        QCOMPARE(created.original().value(u"timing"_s).toString(), u"AFTER"_s);
        QCOMPARE(created.original().value(u"when"_s).toString(), u"new.price > 100"_s);
        QCOMPARE(created.changeCount(), 0);

        // The trigger works, then changes: dropped and created again.
        execInTarget({u"UPDATE item SET price = 150 WHERE id = 7"_s});
        QCOMPARE(targetRows(u"SELECT note FROM item WHERE id = 7"_s), QStringList{u"pricey"_s});
        QVERIFY(created.set(u"when"_s, u"new.price > 200"_s));
        QCOMPARE(created.statements().size(), 2);
        QVERIFY(created.isTransactional());
        QVERIFY(created.destructive().isEmpty());
        created.apply();
        QTRY_VERIFY(!created.isApplying());
        QVERIFY2(created.applyError().isEmpty(), qPrintable(created.applyError()));
        QTRY_COMPARE(created.original().value(u"when"_s).toString(), u"new.price > 200"_s);

        const ObjectPath path = ObjectPath::fromVariant(created.path());
        ObjectAction rename(m_manager.get());
        rename.prepare(m_sessionId, path.toVariant(), u"rename"_s);
        QTRY_VERIFY(!rename.isLoading());
        QCOMPARE(rename.lockReason(), QString());
        rename.setNewName(u"item_pricey"_s);
        QCOMPARE(rename.statements().size(), 2);
        QSignalSpy renamed(&rename, &ObjectAction::done);
        rename.run();
        QTRY_COMPARE(renamed.count(), 1);
        QCOMPARE(rename.error(), QString());
        QCOMPARE(targetRows(u"SELECT name FROM sqlite_schema WHERE type = 'trigger'"_s),
                 QStringList{u"item_pricey"_s});

        ObjectAction drop(m_manager.get());
        drop.prepare(m_sessionId,
                     ObjectPath::fromVariant(renamed.first().first().toList()).toVariant(),
                     u"drop"_s);
        QCOMPARE(drop.statements(), QStringList{u"DROP TRIGGER \"main\".\"item_pricey\""_s});
        QSignalSpy dropped(&drop, &ObjectAction::done);
        drop.run();
        QTRY_COMPARE(dropped.count(), 1);
        QVERIFY(targetRows(u"SELECT name FROM sqlite_schema WHERE type = 'trigger'"_s).isEmpty());
        execInTarget({u"UPDATE item SET price = 10.5, note = 'n7' WHERE id = 7"_s});

        // SQLite has no events.
        ObjectEditor event(m_manager.get());
        event.setSessionId(m_sessionId);
        event.setPath(ObjectPath{}
                          .child({.kind = owl::kind::Database, .name = u"main"_s, .oid = {}})
                          .child({.kind = owl::kind::Group, .name = owl::group::Events, .oid = {}})
                          .child({.kind = owl::kind::Event, .name = {}, .oid = {}})
                          .toVariant());
        event.componentComplete();
        QVERIFY(!event.lockReason().isEmpty() || !event.error().isEmpty());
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
        QCOMPARE(browser.totalRows(), 5); // count(*) honors the filter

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
        ResultModel::EditColumn keyColumn;
        keyColumn.noCopy = true;
        model.setEditing({0}, {{0, keyColumn}});
        QVERIFY(model.isEditable());
        QVERIFY(model.isCellEditable(0, 1));
        QVERIFY(model.isCellEditable(0, 2)); // binary: 0x hex or a file (2.1b-4)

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

    // Cell editors (M2.1b): the editor per column, input checks, Now, booleans, paste.
    static void typedModel(ResultModel &model)
    {
        const auto column = [](const QString &name, ValueKind kind, const QString &type = {}) {
            ColumnInfo c;
            c.name = name;
            c.kind = kind;
            c.nativeType = type;
            return c;
        };
        model.reset({column(u"id"_s, ValueKind::Int), column(u"name"_s, ValueKind::Text),
                     column(u"flag"_s, ValueKind::Bool), column(u"day"_s, ValueKind::Date),
                     column(u"at"_s, ValueKind::TimestampTz), column(u"size"_s, ValueKind::Text),
                     column(u"tags"_s, ValueKind::Text),
                     column(u"tiny"_s, ValueKind::Int, u"tinyint(1)"_s)});
        QList<Value> cells;
        for (int r = 1; r <= 3; ++r)
            cells << Value::fromInt(r) << Value::text(u"n%1"_s.arg(r)) << Value::fromBool(r == 1)
                  << Value::date(QDate(2026, 1, r)) << Value::null() << Value::text(u"small"_s)
                  << Value::text(u"a"_s) << Value::fromInt(1);
        model.append({.firstRow = 0, .columnCount = 8, .cells = cells});
        ResultModel::EditColumn key;
        key.noCopy = true;
        key.notNull = true;
        ResultModel::EditColumn size;
        size.choices = {u"small"_s, u"large"_s};
        size.notNull = true;
        ResultModel::EditColumn tags;
        tags.choices = {u"a"_s, u"b"_s, u"c"_s};
        tags.multiple = true;
        model.setEditing({0}, {{0, key}, {5, size}, {6, tags}});
    }

    void cellEditors()
    {
        ResultModel model;
        typedModel(model);
        const auto type = [&model](int c) {
            return model.editorFor(c).value(u"type"_s).toString();
        };
        QCOMPARE(type(0), u"text"_s);
        QCOMPARE(type(2), u"bool"_s);
        QCOMPARE(type(3), u"date"_s);
        QCOMPARE(type(4), u"datetime"_s);
        QVERIFY(model.editorFor(4).value(u"timeZone"_s).toBool());
        QCOMPARE(type(5), u"enum"_s);
        QCOMPARE(model.editorFor(5).value(u"values"_s).toStringList(),
                 (QStringList{u"small"_s, u"large"_s}));
        QVERIFY(!model.editorFor(5).value(u"nullable"_s).toBool());
        QCOMPARE(type(6), u"set"_s);
        QCOMPARE(type(7), u"bool"_s); // MySQL BOOL = TINYINT(1)

        // SQLite: DATE / DATETIME have NUMERIC affinity; the declared type decides.
        ResultModel sqlite;
        ColumnInfo id;
        id.name = u"id"_s;
        id.kind = ValueKind::Int;
        ColumnInfo day;
        day.name = u"day"_s;
        day.kind = ValueKind::Decimal;
        day.nativeType = u"DATE"_s;
        ColumnInfo at = day;
        at.name = u"at"_s;
        at.nativeType = u"DATETIME"_s;
        sqlite.reset({id, day, at});
        sqlite.append({.firstRow = 0,
                       .columnCount = 3,
                       .cells = {Value::fromInt(1), Value::text(u"2026-01-01"_s), Value::null()}});
        sqlite.setEditing({0});
        QCOMPARE(sqlite.editorFor(1).value(u"type"_s).toString(), u"date"_s);
        QCOMPARE(sqlite.editorFor(2).value(u"type"_s).toString(), u"datetime"_s);
        QCOMPARE(sqlite.inputError(1, u"2026-07-04"_s), QString());
        QVERIFY(!sqlite.inputError(1, u"7/4/2026"_s).isEmpty());
        QVERIFY(sqlite.setText(0, 2, u"2026-07-04 10:00"_s));
    }

    void inputErrors_data()
    {
        QTest::addColumn<int>("column");
        QTest::addColumn<QString>("text");
        QTest::addColumn<bool>("ok");
        const auto row = [](const char *name, int column, const QString &text, bool ok) {
            QTest::newRow(name) << column << text << ok;
        };
        row("int", 0, u"-42"_s, true);
        row("int with spaces", 0, u" 7 "_s, true);
        row("not int", 0, u"4.5"_s, false);
        row("int overflow", 0, u"99999999999999999999"_s, false);
        row("text anything", 1, u"x'; --"_s, true);
        row("bool yes", 2, u"yes"_s, true);
        row("bool maybe", 2, u"maybe"_s, false);
        row("date", 3, u"2026-02-28"_s, true);
        row("date invalid day", 3, u"2026-02-30"_s, false);
        row("mysql zero date", 3, u"0000-00-00"_s, true);
        row("date infinity", 3, u"infinity"_s, true);
        row("date words", 3, u"tomorrow"_s, false);
        row("timestamp", 4, u"2026-12-03 16:38:12"_s, true);
        row("timestamp T zone", 4, u"2026-12-03T16:38:12.123456+03:00"_s, true);
        row("timestamp date only", 4, u"2026-12-03"_s, true);
        row("timestamp bad time", 4, u"2026-12-03 25:61"_s, false);
        row("enum member", 5, u"large"_s, true);
        row("enum other", 5, u"huge"_s, false);
        row("set members", 6, u"a,c"_s, true);
        row("set empty", 6, QString(), true);
        row("set other", 6, u"a,d"_s, false);
        row("tinyint bool", 7, u"0"_s, true);
    }

    void inputErrors()
    {
        QFETCH(int, column);
        QFETCH(QString, text);
        QFETCH(bool, ok);
        ResultModel model;
        typedModel(model);
        const QString error = model.inputError(column, text);
        QVERIFY2(error.isEmpty() == ok, qPrintable(error));
        // setText refuses what inputError rejects.
        QCOMPARE(model.setText(1, column, text), ok);
    }

    void nowAndTypedDates()
    {
        ResultModel model;
        typedModel(model);
        for (const int c : {3, 4})
            QVERIFY2(model.inputError(c, model.nowText(c)).isEmpty(), qPrintable(model.nowText(c)));
        QVERIFY(model.nowText(4).contains(u'+') || model.nowText(4).contains(u'-'));
        // Typing the date it already has stages nothing.
        QVERIFY(model.setText(0, 3, u"2026-01-01"_s));
        QCOMPARE(model.changeCount(), 0);
        QVERIFY(model.setText(0, 3, u"2026-01-05"_s));
        QCOMPARE(model.changeCount(), 1);
        QVERIFY(model.setText(0, 3, u"2026-01-01"_s)); // back: un-staged
        QCOMPARE(model.changeCount(), 0);
    }

    void cycleBool()
    {
        ResultModel model;
        typedModel(model);
        model.cycleBool(0, 2); // true → false
        QCOMPARE(model.value(0, 2), Value::fromBool(false));
        model.cycleBool(0, 2); // → NULL (nullable)
        QVERIFY(model.value(0, 2).isNull());
        model.cycleBool(0, 2); // → true: back to the original
        QCOMPARE(model.changeCount(), 0);
        model.cycleBool(0, 7); // MySQL: 1 → 0
        QCOMPARE(model.value(0, 7), Value::fromInt(0));
        model.cycleBool(0, 1); // not a boolean column
        QCOMPARE(model.value(0, 1).toText(), u"n1"_s);
    }

    void parseTsv()
    {
        QCOMPARE(ResultModel::parseTsv(u"a\tb\nc\td\n"_s),
                 (QList<QStringList>{{u"a"_s, u"b"_s}, {u"c"_s, u"d"_s}}));
        QCOMPARE(ResultModel::parseTsv(u"x"_s), (QList<QStringList>{{u"x"_s}}));
        QCOMPARE(ResultModel::parseTsv(u"\"two\nlines\"\t\"say \"\"hi\"\"\"\r\n\tlast"_s),
                 (QList<QStringList>{{u"two\nlines"_s, u"say \"hi\""_s}, {QString(), u"last"_s}}));
        QCOMPARE(ResultModel::parseTsv(QString()), QList<QStringList>());
    }

    void pasteBlocksAndFill()
    {
        ResultModel model;
        typedModel(model);
        // A 2×3 block from (row 1, name): text, bool, date; the bad date is skipped.
        QVariantMap r
            = model.pasteText({model.index(1, 1)}, u"p1\tno\t2026-05-01\np2\t\tnot a date\n"_s);
        QCOMPARE(r.value(u"cells"_s).toInt(), 5);
        QCOMPARE(r.value(u"skipped"_s).toInt(), 1);
        QCOMPARE(model.value(1, 1).toText(), u"p1"_s);
        QCOMPARE(model.value(1, 2), Value::fromBool(false));
        QCOMPARE(model.index(1, 3).data().toString(), u"2026-05-01"_s);
        QCOMPARE(model.value(2, 1).toText(), u"p2"_s);
        QVERIFY(model.value(2, 2).isNull()); // empty = NULL where allowed
        QCOMPARE(model.index(2, 3).data().toString(), u"2026-01-03"_s);
        model.undo(); // one step
        QCOMPARE(model.changeCount(), 0);

        // Past the last row: the rest is skipped, no rows are added.
        r = model.pasteText({model.index(2, 1)}, u"x\ny\nz"_s);
        QCOMPARE(r.value(u"cells"_s).toInt(), 1);
        QCOMPARE(r.value(u"skipped"_s).toInt(), 2);
        QCOMPARE(model.rowCount(), 3);
        model.discardChanges();

        // One value fills every selected cell; the enum refuses what it doesn't have.
        r = model.pasteText({model.index(0, 5), model.index(1, 5), model.index(2, 5)}, u"large"_s);
        QCOMPARE(r.value(u"cells"_s).toInt(), 3);
        QCOMPARE(model.value(2, 5).toText(), u"large"_s);
        r = model.pasteText({model.index(0, 5), model.index(1, 5)}, u"huge\n"_s);
        QCOMPARE(r.value(u"cells"_s).toInt(), 0);
        QCOMPARE(r.value(u"skipped"_s).toInt(), 2);
        // Empty into a NOT NULL enum: skipped, not NULL.
        r = model.pasteText({model.index(0, 5)}, u"\n"_s);
        QCOMPARE(r.value(u"cells"_s).toInt(), 0);
    }

    // The value editor (M2.1b-2): JSON formatting that keeps key order.
    void reformatJson()
    {
        QCOMPARE(ResultModel::reformatJson(
                     u"{\"b\":1,\"a\":[1, {\"x\": \"{,}\"}],\"e\":{},\"f\":[]}"_s, false),
                 u"{\n  \"b\": 1,\n  \"a\": [\n    1,\n    {\n      \"x\": \"{,}\"\n    }\n  ],\n"
                 u"  \"e\": {},\n  \"f\": []\n}"_s);
        QCOMPARE(ResultModel::reformatJson(u"{\n  \"b\": 1,\n  \"s\": \"a \\\" b\"\n}"_s, true),
                 u"{\"b\":1,\"s\":\"a \\\" b\"}"_s);
        QCOMPARE(ResultModel::reformatJson(u"42"_s, false), u"42"_s);
        QCOMPARE(ResultModel::reformatJson(u"{oops"_s, false), u"{oops"_s); // invalid: as is
    }

    void fullValues()
    {
        TableBrowser browser(m_manager.get());
        browser.setSessionId(m_sessionId);
        browser.setPath(pathTo(u"table"_s, u"big"_s));
        QVERIFY(idle(browser));
        ResultModel *model = browser.model();
        QTRY_VERIFY(model->isEditable());
        QCOMPARE(model->cellState(0, 2).value(u"language"_s).toString(), u"json"_s);
        QCOMPARE(model->cellState(0, 1).value(u"language"_s).toString(), QString());

        // Row 2's body is cut short for the grid: not editable until fetched whole.
        QVERIFY(model->cellState(1, 1).value(u"truncated"_s).toBool());
        QCOMPARE(model->cellState(1, 1).value(u"fullSize"_s).toLongLong(), 100000);
        QVERIFY(!model->isCellEditable(1, 1));
        QSignalSpy loaded(&browser, &TableBrowser::fullValueLoaded);
        QVERIFY(browser.loadFullValue(1, 1));
        QVERIFY(loaded.wait(5000));
        QCOMPARE(loaded.at(0).at(0).toInt(), 1);
        QVERIFY(!model->cellState(1, 1).value(u"truncated"_s).toBool());
        QCOMPARE(model->editText(1, 1).size(), 100000);
        QVERIFY(model->isCellEditable(1, 1));
        QCOMPARE(model->changeCount(), 0); // loading is not a change

        // Edited and applied whole.
        QVERIFY(model->setText(1, 1, model->editText(1, 1) + u"y"_s));
        QSignalSpy applied(&browser, &TableBrowser::applied);
        browser.apply();
        QTRY_COMPARE(applied.count(), 1);
        QCOMPARE(targetRows(u"SELECT length(body) FROM big WHERE id = 2"_s),
                 QStringList{u"100001"_s});

        // No key to fetch by: an inserted row.
        QVERIFY(idle(browser));
        const int row = model->insertRow();
        QVERIFY(!browser.loadFullValue(row, 1));
        model->discardChanges();
    }

    // The binary editor (M2.1b-4): bytes typed as 0x hex or set whole (a file), applied as
    // the dialect's byte literal; a value cut short is fetched whole first.
    void binaryValues()
    {
        TableBrowser browser(m_manager.get());
        browser.setSessionId(m_sessionId);
        browser.setPath(pathTo(u"table"_s, u"blobs"_s));
        QVERIFY(idle(browser));
        ResultModel *model = browser.model();
        QTRY_VERIFY(model->isEditable());
        QCOMPARE(model->editorFor(1).value(u"type"_s).toString(), u"binary"_s);
        QVERIFY(model->cellState(0, 1).value(u"binary"_s).toBool());
        QVERIFY(!model->cellState(0, 0).value(u"binary"_s).toBool());
        QCOMPARE(model->bytesAt(0, 1), QByteArray::fromHex("00ff"));
        QCOMPARE(model->editText(0, 1), u"0x00ff"_s);

        QVERIFY(model->inputError(1, u"0x0102"_s).isEmpty());
        QVERIFY(model->inputError(1, u"\\x0a0B"_s).isEmpty());
        QVERIFY(model->inputError(1, u"0x"_s).isEmpty()); // empty bytes
        QVERIFY(!model->inputError(1, u"0x123"_s).isEmpty());
        QVERIFY(!model->inputError(1, u"0xzz"_s).isEmpty());
        QVERIFY(!model->inputError(1, u"hello"_s).isEmpty());
        QVERIFY(model->setText(0, 1, u"0x00FF"_s)); // the same bytes: no change
        QCOMPARE(model->changeCount(), 0);

        QVERIFY(model->setText(0, 1, u"0xCAFE"_s));
        QVERIFY(model->setBytes(2, 1, QByteArray("\x01\x02\x03", 3)));
        QCOMPARE(model->changeCount(), 2);
        QCOMPARE(model->bytesAt(2, 1), QByteArray("\x01\x02\x03", 3));

        // Cut short for the grid: read-only until fetched whole.
        QVERIFY(model->cellState(1, 1).value(u"truncated"_s).toBool());
        QVERIFY(!model->isCellEditable(1, 1));
        QSignalSpy loaded(&browser, &TableBrowser::fullValueLoaded);
        QVERIFY(browser.loadFullValue(1, 1));
        QVERIFY(loaded.wait(5000));
        QCOMPARE(model->bytesAt(1, 1).size(), 100000);
        QByteArray changed = model->bytesAt(1, 1);
        changed[99999] = 'z';
        QVERIFY(model->setBytes(1, 1, changed));

        QSignalSpy applied(&browser, &TableBrowser::applied);
        browser.apply();
        QTRY_COMPARE(applied.count(), 1);
        QCOMPARE(targetRows(u"SELECT hex(data) FROM blobs WHERE id IN (1, 3) ORDER BY id"_s),
                 (QStringList{u"CAFE"_s, u"010203"_s}));
        QCOMPARE(targetRows(u"SELECT length(data) || ':' || hex(substr(data, 99999)) FROM blobs "
                            u"WHERE id = 2"_s),
                 QStringList{u"100000:007A"_s});
    }

    // Foreign keys (M2.2, specs/data-grid.md §7): the jump's target and filter, the lookup
    // picker's pages and search.
    void foreignKeys()
    {
        TableBrowser browser(m_manager.get());
        browser.setSessionId(m_sessionId);
        browser.setPath(pathTo(u"table"_s, u"gadget"_s));
        QVERIFY(idle(browser));
        ResultModel *model = browser.model();
        QTRY_VERIFY(model->isEditable());
        QStringList fkColumns = browser.foreignKeyColumns();
        fkColumns.sort();
        QCOMPARE(fkColumns, (QStringList{u"category_id"_s, u"x"_s, u"y"_s}));
        const int category = model->columnOf(u"category_id"_s);
        QCOMPARE(model->editorFor(category).value(u"type"_s).toString(), u"fk"_s);
        // Two columns: jumps, but no picker.
        QCOMPARE(model->editorFor(model->columnOf(u"x"_s)).value(u"type"_s).toString(), u"text"_s);

        QVariantMap ref = browser.referenceOf(0, category);
        QCOMPARE(ref.value(u"title"_s).toString(), u"category"_s);
        QCOMPARE(ref.value(u"filter"_s).toString(), u"\"id\" = 3"_s);
        QCOMPARE(ObjectPath::fromVariant(ref.value(u"path"_s)),
                 ObjectPath::fromVariant(pathTo(u"table"_s, u"category"_s)));
        ref = browser.referenceOf(0, model->columnOf(u"y"_s));
        QCOMPARE(ref.value(u"filter"_s).toString(), u"\"x\" = 1 AND \"y\" = 'p'"_s);
        QCOMPARE(ref.value(u"title"_s).toString(), u"pair"_s);
        QVERIFY(browser.referenceOf(1, category).isEmpty()); // NULL: nowhere to go
        QVERIFY(browser.referenceOf(0, model->columnOf(u"name"_s)).isEmpty());
        // A staged value is where it points now.
        QVERIFY(model->setText(0, category, u"7"_s));
        QCOMPARE(browser.referenceOf(0, category).value(u"filter"_s).toString(), u"\"id\" = 7"_s);
        model->discardChanges();

        QSignalSpy loaded(&browser, &TableBrowser::lookupLoaded);
        QSignalSpy failed(&browser, &TableBrowser::lookupFailed);
        const auto page = [&](const QString &search, int offset) {
            loaded.clear();
            if (!browser.lookup(category, search, offset) || !loaded.wait(5000))
                return QVariantList{};
            return loaded.at(0).at(2).toList();
        };
        QVariantList rows = page({}, 0);
        QCOMPARE(rows.size(), TableBrowser::LookupPageSize);
        QVERIFY(loaded.at(0).at(3).toBool()); // more
        QCOMPARE(loaded.at(0).at(4).toString(), u"title"_s); // unique text column
        QCOMPARE(rows.first().toMap().value(u"key"_s).toString(), u"1"_s);
        QCOMPARE(rows.first().toMap().value(u"label"_s).toString(), u"Category 1"_s);
        rows = page({}, 100);
        QCOMPARE(rows.size(), 20);
        QVERIFY(!loaded.at(0).at(3).toBool());
        QCOMPARE(loaded.at(0).at(1).toInt(), 100);

        // Anywhere in the label, any case; the key from its value.
        rows = page(u"CATEGORY 11"_s, 0);
        QCOMPARE(rows.size(), 11); // 11, 110…119
        rows = page(u"42"_s, 0);
        QCOMPARE(rows.size(), 1);
        QCOMPARE(rows.first().toMap().value(u"key"_s).toString(), u"42"_s);
        // What is typed is a search, not a pattern.
        rows = page(u"_100%"_s, 0);
        QCOMPARE(rows.size(), 1);
        QCOMPARE(rows.first().toMap().value(u"label"_s).toString(), u"Tools_100%"_s);
        QCOMPARE(page(u"no such thing"_s, 0).size(), 0);
        QCOMPARE(failed.count(), 0);
        QVERIFY(!browser.lookup(model->columnOf(u"x"_s), {}, 0)); // two columns
    }

    void displayColumn()
    {
        TableDef t;
        const auto column = [](const QString &name, ValueKind kind) {
            ColumnDef c;
            c.name = name;
            c.kind = kind;
            return c;
        };
        t.columns = {column(u"id"_s, ValueKind::Int), column(u"notes"_s, ValueKind::Text),
                     column(u"Title"_s, ValueKind::Text), column(u"email"_s, ValueKind::Text)};
        QCOMPARE(TableBrowser::displayColumnOf(t, {u"id"_s}), u"Title"_s); // by name, in order
        IndexDef unique;
        unique.columns = {u"email"_s};
        unique.unique = true;
        t.indexes = {unique};
        QCOMPARE(TableBrowser::displayColumnOf(t, {u"id"_s}), u"email"_s); // unique alone
        t.indexes.clear();
        t.columns = {column(u"code"_s, ValueKind::Text), column(u"n"_s, ValueKind::Int),
                     column(u"remark"_s, ValueKind::Text)};
        QCOMPARE(TableBrowser::displayColumnOf(t, {u"code"_s}), u"remark"_s); // not the key
        t.columns = {column(u"id"_s, ValueKind::Int)};
        QCOMPARE(TableBrowser::displayColumnOf(t, {u"id"_s}), QString());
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
