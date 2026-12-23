// SPDX-License-Identifier: GPL-3.0-or-later
// The SQLite catalog on an in-memory fixture schema: tree levels, TableDef (keys, uniques, foreign
// keys, indexes incl. partial / expression ones, triggers, generated columns), DDL; the structure
// editor's plans (decision 215) run against it: native ALTERs and the rebuild.
#include "sqlitecreatetable.h"
#include "sqlitedialect.h"
#include "sqlitedriver.h"

#include <QTest>

using namespace Qt::StringLiterals;
using namespace owl;

namespace {

ObjectRef ref(QLatin1StringView k, const QString &name)
{
    return {.kind = k, .name = name, .oid = {}};
}

QStringList names(const Result<QList<ObjectNode>> &nodes)
{
    QStringList out;
    if (nodes) {
        for (const ObjectNode &n : *nodes)
            out << n.ref.name;
    }
    return out;
}

} // namespace

class TestSqliteCatalog : public QObject
{
    Q_OBJECT

    sqlite::SqliteDriver m_driver;
    std::unique_ptr<IConnection> m_conn;

    void exec(const QString &sql)
    {
        Statement s;
        s.sql = sql;
        Result<std::unique_ptr<IResultCursor>> c = m_conn->execute(s, {});
        QVERIFY2(c, qPrintable(c ? QString() : c.error().toString()));
        (*c)->close();
    }

    // The first value of the first row, as text.
    QString value(const QString &sql)
    {
        Statement s;
        s.sql = sql;
        Result<std::unique_ptr<IResultCursor>> c = m_conn->execute(s, {});
        if (!c)
            return u"error: "_s + c.error().message;
        Result<RowBatch> batch = (*c)->fetch(1);
        (*c)->close();
        if (!batch || batch->rowCount() == 0)
            return {};
        const Value &v = batch->at(0, 0);
        return v.kind() == ValueKind::Int ? QString::number(v.toInt()) : v.toText();
    }

    // Runs a plan as TableStructure::apply() does: settings set and restored around one
    // transaction, a failIfRows step failing with its note. Returns the error.
    QString run(const DdlPlan &plan)
    {
        QString error;
        const auto exec = [&](const QString &sql, bool *rows = nullptr) {
            Statement s;
            s.sql = sql;
            Result<std::unique_ptr<IResultCursor>> c = m_conn->execute(s, {});
            if (!c) {
                error = c.error().message;
                return false;
            }
            if (rows) {
                Result<RowBatch> batch = (*c)->fetch(1);
                *rows = batch && batch->rowCount() > 0;
            }
            (*c)->close();
            return true;
        };
        QStringList restores;
        for (const DdlSetting &setting : plan.settings) {
            restores.prepend(setting.restore.arg(value(setting.read)));
            exec(setting.set);
        }
        bool ok = exec(u"BEGIN"_s);
        for (const DdlStep &step : plan.steps) {
            bool rows = false;
            ok = ok && exec(step.sql, step.failIfRows ? &rows : nullptr);
            if (ok && rows) {
                error = step.note;
                ok = false;
            }
        }
        exec(ok ? u"COMMIT"_s : u"ROLLBACK"_s);
        for (const QString &restore : restores)
            exec(restore);
        return error;
    }

    TableDef table(const QString &name)
    {
        const Result<TableDef> def = m_conn->catalog().table(tablePath(name));
        if (!def)
            qWarning() << def.error().toString();
        return def ? *def : TableDef{};
    }

    static QStringList sql(const Result<DdlPlan> &plan)
    {
        QStringList out;
        if (plan) {
            for (const DdlStep &step : plan->steps)
                out << step.sql;
        }
        return out;
    }

    ObjectPath mainPath() const { return ObjectPath{}.child(ref(kind::Database, u"main"_s)); }
    ObjectPath tablePath(const QString &name) const
    {
        return mainPath().child(ref(kind::Group, group::Tables)).child(ref(kind::Table, name));
    }

private slots:
    void initTestCase()
    {
        m_conn = m_driver.createConnection();
        ConnectionParams p;
        p.database = u":memory:"_s;
        QVERIFY(m_conn->open(p));
        exec(u"PRAGMA foreign_keys = ON"_s);
        exec(u"CREATE TABLE customer (id INTEGER PRIMARY KEY, email TEXT NOT NULL UNIQUE, "
             u"name TEXT DEFAULT 'anon', CHECK (length(email) > 3))"_s);
        exec(u"CREATE TABLE orders (customer_id INTEGER NOT NULL REFERENCES customer(id) "
             u"ON DELETE CASCADE, line INTEGER NOT NULL, amount REAL, "
             u"total REAL GENERATED ALWAYS AS (amount * 1.2) VIRTUAL, "
             u"PRIMARY KEY (customer_id, line)) WITHOUT ROWID"_s);
        exec(u"CREATE INDEX orders_big ON orders (amount) WHERE amount > 100"_s);
        exec(u"CREATE INDEX customer_lower ON customer (lower(name))"_s);
        exec(u"CREATE TRIGGER customer_audit AFTER UPDATE ON customer BEGIN SELECT 1; END"_s);
        exec(
            u"CREATE VIEW big_orders AS SELECT customer_id, amount FROM orders WHERE amount > 100"_s);
        exec(u"ATTACH ':memory:' AS other"_s);
        exec(u"CREATE TABLE other.t (x)"_s);
    }

    void cleanupTestCase() { m_conn->close(); }

    void tree()
    {
        ICatalog &c = m_conn->catalog();
        const Result<QList<ObjectNode>> dbs = c.children({});
        QCOMPARE(names(dbs), (QStringList{u"main"_s, u"other"_s})); // temp is empty: hidden
        QCOMPARE(dbs->first().icon, u"database"_s);
        QCOMPARE(names(c.children(mainPath())),
                 (QStringList{u"tables"_s, u"views"_s, u"indexes"_s, u"triggers"_s}));
        QCOMPARE(names(c.children(mainPath().child(ref(kind::Group, group::Tables)))),
                 (QStringList{u"customer"_s, u"orders"_s}));
        QCOMPARE(names(c.children(mainPath().child(ref(kind::Group, group::Views)))),
                 QStringList{u"big_orders"_s});
        const Result<QList<ObjectNode>> indexes
            = c.children(mainPath().child(ref(kind::Group, group::Indexes)));
        QVERIFY(names(indexes).contains(u"orders_big"_s));
        QVERIFY(names(indexes).contains(u"sqlite_autoindex_customer_1"_s)); // UNIQUE (email)

        const ObjectPath customer = tablePath(u"customer"_s);
        QCOMPARE(names(c.children(customer)),
                 (QStringList{u"columns"_s, u"indexes"_s, u"constraints"_s, u"triggers"_s}));
        const Result<QList<ObjectNode>> columns
            = c.children(customer.child(ref(kind::Group, group::Columns)));
        QCOMPARE(names(columns), (QStringList{u"id"_s, u"email"_s, u"name"_s}));
        QCOMPARE(columns->first().icon, u"key"_s);
        QCOMPARE(columns->at(1).badges.value(u"type"_s).toString(), u"TEXT"_s);
        QCOMPARE(names(c.children(customer.child(ref(kind::Group, group::Triggers)))),
                 QStringList{u"customer_audit"_s});
        const Result<QList<ObjectNode>> constraints
            = c.children(tablePath(u"orders"_s).child(ref(kind::Group, group::Constraints)));
        QCOMPARE(constraints->size(), 2); // PRIMARY KEY + the foreign key
        QCOMPARE(constraints->at(1).icon, u"link"_s);
        QCOMPARE(constraints->at(1).displayName, u"(customer_id) → customer(id)"_s);

        QVERIFY(!c.children(mainPath().child(ref(kind::Group, u"nonsense"_s))));
    }

    void tableDefinition()
    {
        const Result<TableDef> customer = m_conn->catalog().table(tablePath(u"customer"_s));
        QVERIFY2(customer, qPrintable(customer ? QString() : customer.error().toString()));
        QCOMPARE(customer->kind, QString(kind::Table));
        QCOMPARE(customer->primaryKey, QStringList{u"id"_s});
        QVERIFY(customer->column(u"id")->autoIncrement); // INTEGER PRIMARY KEY = rowid
        QCOMPARE(customer->column(u"id")->kind, ValueKind::Int);
        QVERIFY(!customer->column(u"email")->nullable);
        QCOMPARE(customer->column(u"name")->defaultExpr, u"'anon'"_s);
        QCOMPARE(customer->uniques.size(), 1);
        QCOMPARE(customer->uniques.first().columns, QStringList{u"email"_s});
        const auto lower
            = std::find_if(customer->indexes.cbegin(), customer->indexes.cend(),
                           [](const IndexDef &i) { return i.name == u"customer_lower"; });
        QVERIFY(lower != customer->indexes.cend());
        QCOMPARE(lower->columns, QStringList{u"<expression>"_s});
        QVERIFY(lower->definition.startsWith(u"CREATE INDEX customer_lower"_s));
        QCOMPARE(customer->triggers.size(), 1);
        QCOMPARE(customer->triggers.first().timing, u"AFTER"_s);
        QCOMPARE(customer->triggers.first().events, QStringList{u"UPDATE"_s});

        const Result<TableDef> orders = m_conn->catalog().table(tablePath(u"orders"_s));
        QVERIFY(orders);
        QCOMPARE(orders->primaryKey, (QStringList{u"customer_id"_s, u"line"_s}));
        QVERIFY(orders->options.value(u"withoutRowid"_s).toBool());
        QVERIFY(!orders->column(u"line")->autoIncrement);
        QCOMPARE(orders->column(u"total")->generatedExpr, u"amount * 1.2"_s);
        QVERIFY(!orders->column(u"total")->generatedStored);
        QCOMPARE(orders->foreignKeys.size(), 1);
        const ForeignKeyDef &fk = orders->foreignKeys.first();
        QCOMPARE(fk.refTable, u"customer"_s);
        QCOMPARE(fk.columns, QStringList{u"customer_id"_s});
        QCOMPARE(fk.refColumns, QStringList{u"id"_s});
        QCOMPARE(fk.onDelete, u"CASCADE"_s);
        const auto big = std::find_if(orders->indexes.cbegin(), orders->indexes.cend(),
                                      [](const IndexDef &i) { return i.name == u"orders_big"; });
        QCOMPARE(big->predicate, u"amount > 100"_s);

        const ObjectPath view = mainPath()
                                    .child(ref(kind::Group, group::Views))
                                    .child(ref(kind::View, u"big_orders"_s));
        const Result<TableDef> v = m_conn->catalog().table(view);
        QCOMPARE(v->kind, QString(kind::View));
        QCOMPARE(v->columns.size(), 2);

        QVERIFY(!m_conn->catalog().table(tablePath(u"missing"_s)));
    }

    void ddl()
    {
        const Result<QString> customer = m_conn->catalog().ddl(tablePath(u"customer"_s));
        QVERIFY(customer);
        QVERIFY(customer->startsWith(u"CREATE TABLE customer"_s));
        QVERIFY(customer->contains(u"CHECK (length(email) > 3)"_s)); // only visible here
        QVERIFY(customer->contains(u"CREATE INDEX customer_lower"_s));
        QVERIFY(customer->contains(u"CREATE TRIGGER customer_audit"_s));
        const Result<QString> view
            = m_conn->catalog().ddl(mainPath()
                                        .child(ref(kind::Group, group::Views))
                                        .child(ref(kind::View, u"big_orders"_s)));
        QVERIFY(view->startsWith(u"CREATE VIEW big_orders"_s));
        QVERIFY(!m_conn->catalog().ddl(mainPath()));
    }

    // Types to pick from (decision 217): the affinities first; SQLite has one kind of index.
    void editChoices()
    {
        const Result<EditChoices> choices = m_conn->catalog().editChoices(mainPath());
        QVERIFY(choices);
        QCOMPARE(choices->types.mid(0, 5),
                 (QStringList{u"INTEGER"_s, u"TEXT"_s, u"REAL"_s, u"BLOB"_s, u"NUMERIC"_s}));
        QVERIFY(choices->indexMethods.isEmpty());
    }

    // Finding objects by name for the command palette (decision 221): tables and views of every
    // attached database, merged best first, sqlite_* left out.
    void search()
    {
        ICatalog &c = m_conn->catalog();
        const auto found = [&c](const QString &typed, int limit) {
            QStringList out;
            const Result<QList<FoundObject>> r = c.search(typed, limit);
            if (!r)
                return QStringList{r.error().toString()};
            for (const FoundObject &f : *r)
                out << f.path.find(kind::Database) + u'.' + f.path.last().name;
            return out;
        };
        QCOMPARE(found(u"ord"_s, 50), (QStringList{u"main.orders"_s, u"main.big_orders"_s}));
        QCOMPARE(found(u"t"_s, 50), (QStringList{u"other.t"_s, u"main.customer"_s}));
        QCOMPARE(found(u"t"_s, 1), QStringList{u"other.t"_s});
        QCOMPARE(found(u"b o"_s, 50), QStringList{u"main.big_orders"_s}); // spaces don't count
        QCOMPARE(found(u"sqlite"_s, 50), QStringList{});

        const Result<QList<FoundObject>> view = c.search(u"big_orders"_s, 5);
        QVERIFY(view && view->size() == 1);
        QCOMPARE(view->first().path,
                 mainPath()
                     .child(ref(kind::Group, group::Views))
                     .child(ref(kind::View, u"big_orders"_s)));
        QCOMPARE(view->first().icon, iconFor(kind::View));
    }

    // What the PRAGMAs leave out comes from the CREATE TABLE text.
    void createTableText()
    {
        exec(u"CREATE TABLE parsed (id INTEGER PRIMARY KEY AUTOINCREMENT, "
             u"code TEXT COLLATE NOCASE CHECK (code <> ''), "
             u"twice INTEGER GENERATED ALWAYS AS (id * 2) STORED, "
             u"half REAL AS (id / 2.0), "
             u"CONSTRAINT short_code CHECK (length(code) < 10))"_s);
        const TableDef t = table(u"parsed"_s);
        QVERIFY(t.options.value(u"definitionParsed"_s).toBool());
        QCOMPARE(t.options.value(u"autoincrement"_s).toString(), u"id"_s);
        QCOMPARE(t.column(u"code")->collation, u"NOCASE"_s);
        QCOMPARE(t.column(u"twice")->generatedExpr, u"id * 2"_s);
        QVERIFY(t.column(u"twice")->generatedStored);
        QCOMPARE(t.column(u"half")->generatedExpr, u"id / 2.0"_s);
        QVERIFY(!t.column(u"half")->generatedStored);
        QCOMPARE(t.checks.size(), 2);
        QCOMPARE(t.checks.at(0).name, u"parsed_check1"_s);
        QCOMPARE(t.checks.at(0).expression, u"code <> ''"_s);
        QCOMPARE(t.options.value(u"unnamedChecks"_s).toStringList(),
                 QStringList{u"parsed_check1"_s});
        QCOMPARE(t.checks.at(1).name, u"short_code"_s);
        QCOMPARE(t.checks.at(1).expression, u"length(code) < 10"_s);
    }

    // Renames, a nullable column added, a plain one dropped, an index: plain ALTER TABLEs.
    void nativeChanges()
    {
        exec(u"CREATE TABLE native_t (id INTEGER PRIMARY KEY, name TEXT, note TEXT)"_s);
        exec(u"INSERT INTO native_t (name, note) VALUES ('a', 'x'), ('b', 'y')"_s);
        const sqlite::SqliteDialect dialect;
        const TableDef before = table(u"native_t"_s);
        QVERIFY(sql(dialect.tableChanges(TableChange::unchanged(before))).isEmpty());

        TableChange change = TableChange::unchanged(before);
        change.after.name = u"native_t2"_s;
        change.after.columns[1].name = u"title"_s;
        change.after.columns.removeAt(2);
        change.origins.removeAt(2);
        ColumnDef added;
        added.name = u"rank"_s;
        added.type = u"INTEGER"_s;
        added.defaultExpr = u"5"_s;
        added.nullable = false;
        change.after.columns.append(added);
        change.origins.append(QString());
        IndexDef index;
        index.name = u"native_title"_s;
        index.columns = {u"title"_s};
        change.after.indexes.append(index);
        change.indexOrigins.append(QString());
        const Result<DdlPlan> plan = dialect.tableChanges(change);
        QVERIFY2(plan, qPrintable(plan ? QString() : plan.error().message));
        QCOMPARE(
            sql(plan),
            (QStringList{
                uR"(ALTER TABLE "main"."native_t" RENAME COLUMN "name" TO "title")"_s,
                uR"(ALTER TABLE "main"."native_t" DROP COLUMN "note")"_s,
                uR"(ALTER TABLE "main"."native_t" ADD COLUMN "rank" INTEGER NOT NULL DEFAULT 5)"_s,
                uR"(CREATE INDEX "main"."native_title" ON "native_t" ("title"))"_s,
                uR"(ALTER TABLE "main"."native_t" RENAME TO "native_t2")"_s}));
        QVERIFY(plan->settings.isEmpty());
        QVERIFY(plan->steps.at(1).destructive);
        QCOMPARE(run(*plan), QString());
        const TableDef after = table(u"native_t2"_s);
        QCOMPARE(after.columns.size(), 3);
        QCOMPARE(after.column(u"title")->name, u"title"_s);
        QCOMPARE(value(u"SELECT group_concat(title || rank) FROM native_t2"_s), u"a5,b5"_s);
        QVERIFY(sql(dialect.tableChanges(TableChange::unchanged(after))).isEmpty());
    }

    // A type change rebuilds the table: rows, checks, collations, generated columns, the
    // AUTOINCREMENT key, foreign keys, indexes (an expression one as it was) and triggers survive.
    void rebuild()
    {
        exec(u"CREATE TABLE rebuilt (id INTEGER PRIMARY KEY AUTOINCREMENT, "
             u"code TEXT NOT NULL COLLATE NOCASE, qty INTEGER DEFAULT 1 CHECK (qty >= 0), "
             u"parent INTEGER REFERENCES rebuilt(id) ON DELETE SET NULL, "
             u"twice INTEGER AS (qty * 2) STORED, "
             u"CONSTRAINT code_len CHECK (length(code) < 20), UNIQUE (code))"_s);
        exec(u"CREATE INDEX rebuilt_qty ON rebuilt (qty) WHERE qty > 0"_s);
        exec(u"CREATE INDEX rebuilt_lower ON rebuilt (lower(code))"_s);
        exec(u"CREATE TABLE rebuilt_log (n)"_s);
        exec(u"CREATE TRIGGER rebuilt_ins AFTER INSERT ON rebuilt BEGIN "
             u"INSERT INTO rebuilt_log VALUES (new.id); END"_s);
        exec(u"CREATE TABLE rebuilt_child (r INTEGER REFERENCES rebuilt(id))"_s);
        exec(u"INSERT INTO rebuilt (code, qty) VALUES ('a', 1), ('b', 2)"_s);
        exec(u"UPDATE rebuilt SET parent = 1 WHERE id = 2"_s);
        exec(u"INSERT INTO rebuilt_child VALUES (2)"_s);
        const sqlite::SqliteDialect dialect;
        const TableDef before = table(u"rebuilt"_s);
        QVERIFY(sql(dialect.tableChanges(TableChange::unchanged(before))).isEmpty());

        TableChange change = TableChange::unchanged(before);
        const auto qty = std::ranges::find(change.after.columns, u"qty"_s, &ColumnDef::name);
        QVERIFY(qty != change.after.columns.end());
        qty->type = u"REAL"_s;
        const Result<DdlPlan> plan = dialect.tableChanges(change);
        QVERIFY2(plan, qPrintable(plan ? QString() : plan.error().message));
        const QStringList steps = sql(plan);
        QCOMPARE(plan->settings.size(), 2);
        QVERIFY(plan->transactional);
        QCOMPARE(steps.first(), uR"(CREATE TABLE "main"."owl_new_rebuilt" (
    "id" INTEGER PRIMARY KEY AUTOINCREMENT,
    "code" TEXT NOT NULL COLLATE NOCASE,
    "qty" REAL DEFAULT 1,
    "parent" INTEGER,
    "twice" INTEGER GENERATED ALWAYS AS (qty * 2) STORED,
    UNIQUE ("code"),
    CHECK (qty >= 0),
    CONSTRAINT "code_len" CHECK (length(code) < 20),
    FOREIGN KEY ("parent") REFERENCES "rebuilt" ("id") ON DELETE SET NULL
))"_s);
        QCOMPARE(
            steps.at(1),
            uR"(INSERT INTO "main"."owl_new_rebuilt" ("id", "code", "qty", "parent") SELECT "id", "code", "qty", "parent" FROM "main"."rebuilt")"_s);
        QVERIFY(steps.contains(u"CREATE INDEX rebuilt_lower ON rebuilt (lower(code))"_s));
        QCOMPARE(steps.last(), uR"(PRAGMA "main".foreign_key_check("rebuilt"))"_s);
        QCOMPARE(run(*plan), QString());

        QCOMPARE(value(u"PRAGMA foreign_keys"_s), u"1"_s); // restored
        QCOMPARE(value(u"PRAGMA legacy_alter_table"_s), u"0"_s);
        const TableDef after = table(u"rebuilt"_s);
        QCOMPARE(after.column(u"qty")->type, u"REAL"_s);
        QCOMPARE(after.column(u"code")->collation, u"NOCASE"_s);
        QCOMPARE(after.options.value(u"autoincrement"_s).toString(), u"id"_s);
        QCOMPARE(after.checks.size(), 2);
        QCOMPARE(after.uniques.size(), 1);
        QCOMPARE(after.foreignKeys.size(), 1);
        QCOMPARE(after.foreignKeys.first().onDelete, u"SET NULL"_s);
        QCOMPARE(after.indexes.size(), before.indexes.size());
        QCOMPARE(after.triggers.size(), 1);
        QCOMPARE(value(u"SELECT group_concat(id || code || qty || twice || ifnull(parent, '-')) "
                       u"FROM rebuilt"_s),
                 u"1a1.02-,2b2.041"_s); // twice is INTEGER
        QCOMPARE(value(u"SELECT count(*) FROM rebuilt_child"_s), u"1"_s); // FKs off meanwhile
        exec(u"INSERT INTO rebuilt (code) VALUES ('c')"_s);
        QCOMPARE(value(u"SELECT max(n) FROM rebuilt_log"_s), u"3"_s); // the trigger runs
        QVERIFY(sql(dialect.tableChanges(TableChange::unchanged(after))).isEmpty());
    }

    // A failing step rolls everything back and still restores the settings.
    void rebuildRollsBack()
    {
        exec(u"CREATE TABLE strict_t (id INTEGER PRIMARY KEY, v TEXT)"_s);
        exec(u"INSERT INTO strict_t (v) VALUES (NULL)"_s);
        exec(u"CREATE TABLE ref_t (id INTEGER PRIMARY KEY)"_s);
        const sqlite::SqliteDialect dialect;
        TableChange change = TableChange::unchanged(table(u"strict_t"_s));
        change.after.columns[1].nullable = false; // a NULL is there
        Result<DdlPlan> plan = dialect.tableChanges(change);
        QVERIFY(plan);
        QVERIFY(run(*plan).contains(u"NOT NULL"_s));
        QVERIFY(table(u"strict_t"_s).column(u"v")->nullable);
        QCOMPARE(value(u"PRAGMA foreign_keys"_s), u"1"_s);

        // A foreign key the rows break: foreign_key_check returns them.
        change = TableChange::unchanged(table(u"strict_t"_s));
        change.after.columns[1].type = u"INTEGER"_s;
        exec(u"UPDATE strict_t SET v = 42"_s);
        ForeignKeyDef fk;
        fk.name = u"to_ref"_s;
        fk.columns = {u"v"_s};
        fk.refTable = u"ref_t"_s;
        fk.refColumns = {u"id"_s};
        change.after.foreignKeys.append(fk);
        change.foreignKeyOrigins.append(QString());
        plan = dialect.tableChanges(change);
        QVERIFY2(plan, qPrintable(plan ? QString() : plan.error().message));
        QCOMPARE(run(*plan), plan->steps.last().note);
        QVERIFY(table(u"strict_t"_s).foreignKeys.isEmpty());
        QCOMPARE(value(u"PRAGMA foreign_keys"_s), u"1"_s);

        // Comments can't be stored; an unread definition isn't rebuilt.
        change = TableChange::unchanged(table(u"strict_t"_s));
        change.after.comment = u"x"_s;
        QVERIFY(!dialect.tableChanges(change));
        change = TableChange::unchanged(table(u"strict_t"_s));
        change.before.options.remove(u"definitionParsed"_s);
        change.after.columns[1].type = u"BLOB"_s;
        QVERIFY(!dialect.tableChanges(change));
    }

    // Find in database (decision 239): searchable columns per database, binary left out, and
    // the dialect's conditions run against rows (wildcards, case, characters beyond ASCII).
    void searchableColumns()
    {
        exec(u"ATTACH ':memory:' AS findme"_s);
        exec(u"CREATE TABLE findme.notes (id INTEGER PRIMARY KEY, body TEXT, data BLOB, raw, "
             u"meta JSON)"_s);
        exec(u"CREATE TABLE findme.blobs (b BLOB)"_s);
        exec(u"CREATE VIEW findme.bodies AS SELECT body FROM notes"_s);
        exec(u"INSERT INTO findme.notes (body, raw) VALUES ('Alice@Example.com', 42), "
             u"('50%_off! deal', 'x'), ('\u00c9COLE', NULL)"_s);

        ICatalog &c = m_conn->catalog();
        const ObjectPath findme = ObjectPath{}.child(ref(kind::Database, u"findme"_s));
        const Result<QList<SearchTable>> tables = c.searchableColumns(findme);
        QVERIFY2(tables, qPrintable(tables ? QString() : tables.error().toString()));
        QStringList seen;
        for (const SearchTable &t : *tables) {
            QStringList columns;
            for (const SearchColumn &col : t.columns)
                columns << col.name + (col.textLike ? u"*"_s : QString());
            seen << t.path.last().name + u'(' + columns.join(u',') + u')';
        }
        // Text, JSON and untyped columns are searched by default (*); BLOBs never.
        QCOMPARE(seen,
                 (QStringList{u"blobs()"_s, u"bodies(body*)"_s, u"notes(id,body*,raw*,meta*)"_s}));
        QCOMPARE(tables->at(2).path,
                 findme.child(ref(kind::Group, group::Tables)).child(ref(kind::Table, u"notes"_s)));
        QCOMPARE(tables->at(1).kind, QString(kind::View));

        // The root lists every attached database's tables.
        const Result<QList<SearchTable>> all = c.searchableColumns(ObjectPath{});
        QVERIFY(all);
        QStringList databases;
        for (const SearchTable &t : *all)
            databases << t.path.find(kind::Database);
        databases.removeDuplicates();
        QCOMPARE(databases, (QStringList{u"findme"_s, u"main"_s, u"other"_s}));

        const sqlite::SqliteDialect dialect;
        const auto count = [&](const QString &column, ValueKind kind, const QString &text,
                               TextMatch match, bool matchCase) {
            return value(u"SELECT count(*) FROM findme.notes WHERE "_s
                         + dialect.findTextCondition(column, kind, text, match, matchCase));
        };
        QCOMPARE(count(u"body"_s, ValueKind::Text, u"alice@example"_s, TextMatch::Contains, false),
                 u"1"_s);
        QCOMPARE(count(u"body"_s, ValueKind::Text, u"alice"_s, TextMatch::Contains, true), u"0"_s);
        QCOMPARE(count(u"body"_s, ValueKind::Text, u"Alice"_s, TextMatch::Contains, true), u"1"_s);
        // '%' and '_' match only themselves.
        QCOMPARE(count(u"body"_s, ValueKind::Text, u"_"_s, TextMatch::Contains, false), u"1"_s);
        QCOMPARE(count(u"body"_s, ValueKind::Text, u"50%_o"_s, TextMatch::StartsWith, false),
                 u"1"_s);
        QCOMPARE(count(u"body"_s, ValueKind::Text, u"0%"_s, TextMatch::StartsWith, false), u"0"_s);
        QCOMPARE(count(u"body"_s, ValueKind::Text, u"ALICE@EXAMPLE.COM"_s, TextMatch::Exact, false),
                 u"1"_s);
        QCOMPARE(count(u"body"_s, ValueKind::Text, u"ALICE@EXAMPLE.COM"_s, TextMatch::Exact, true),
                 u"0"_s);
        QCOMPARE(count(u"body"_s, ValueKind::Text, u"\u00c9C"_s, TextMatch::StartsWith, true),
                 u"1"_s);
        QCOMPARE(count(u"raw"_s, ValueKind::Unknown, u"4"_s, TextMatch::Contains, false), u"1"_s);
        QCOMPARE(count(u"raw"_s, ValueKind::Unknown, u"42"_s, TextMatch::Exact, true), u"1"_s);
        exec(u"DETACH findme"_s);
    }

    // A view whose table was dropped can't report its columns: it is listed without any, and
    // the others still come (the joined listing query fails, each object is read on its own).
    void searchableColumnsWithBrokenView()
    {
        exec(u"ATTACH ':memory:' AS broken"_s);
        exec(u"CREATE TABLE broken.gone (x TEXT)"_s);
        exec(u"CREATE TABLE broken.kept (t TEXT, n INTEGER)"_s);
        exec(u"CREATE VIEW broken.v AS SELECT x FROM gone"_s);
        exec(u"PRAGMA legacy_alter_table = ON"_s);
        exec(u"DROP TABLE broken.gone"_s);
        exec(u"PRAGMA legacy_alter_table = OFF"_s);
        const Result<QList<SearchTable>> tables = m_conn->catalog().searchableColumns(
            ObjectPath{}.child(ref(kind::Database, u"broken"_s)));
        QVERIFY2(tables, qPrintable(tables ? QString() : tables.error().toString()));
        QCOMPARE(tables->size(), 2);
        QCOMPARE(tables->at(0).path.last().name, u"kept"_s);
        QCOMPARE(tables->at(0).columns.size(), 2);
        QCOMPARE(tables->at(1).path.last().name, u"v"_s);
        QVERIFY(tables->at(1).columns.isEmpty());
        exec(u"DETACH broken"_s);
    }

    // A view for its editor (decision 254): the column list and query split out of the CREATE
    // text, its INSTEAD OF triggers; a changed query recreates both, a rename loses the triggers.
    void views()
    {
        exec(u"CREATE VIEW cheap (who, how_much) AS SELECT customer_id, amount FROM orders "
             u"WHERE amount < 5"_s);
        exec(u"CREATE TRIGGER cheap_insert INSTEAD OF INSERT ON cheap BEGIN "
             u"INSERT INTO orders (customer_id, line, amount) VALUES (new.who, 1, new.how_much); "
             u"END"_s);
        const ObjectPath path
            = mainPath().child(ref(kind::Group, group::Views)).child(ref(kind::View, u"cheap"_s));
        Result<ViewDef> view = m_conn->catalog().view(path);
        QVERIFY2(view, qPrintable(view ? QString() : view.error().toString()));
        QCOMPARE(view->schema, u"main"_s);
        QCOMPARE(view->columnNames, (QStringList{u"who"_s, u"how_much"_s}));
        QCOMPARE(view->query, u"SELECT customer_id, amount FROM orders WHERE amount < 5"_s);
        QCOMPARE(view->triggers.size(), 1);
        QCOMPARE(view->columns.size(), 2);
        QCOMPARE(view->columns.first().name, u"who"_s);
        QVERIFY(!m_conn->catalog().view(tablePath(u"customer"_s)));

        const sqlite::SqliteDialect dialect;
        ViewChange change{.before = *view, .after = *view, .recreate = false};
        change.after.query = u"SELECT customer_id, amount FROM orders WHERE amount < 10"_s;
        QCOMPARE(run(*dialect.viewChanges(change)), QString());
        view = m_conn->catalog().view(path);
        QVERIFY(view);
        QVERIFY(view->query.endsWith(u"< 10"_s));
        QCOMPARE(view->triggers.size(), 1); // created again

        change = ViewChange{.before = *view, .after = *view, .recreate = false};
        change.after.name = u"cheaper"_s;
        QCOMPARE(run(*dialect.viewChanges(change)), QString());
        QVERIFY(!m_conn->catalog().view(path));
        const ObjectPath renamed = path.parent().child(ref(kind::View, u"cheaper"_s));
        view = m_conn->catalog().view(renamed);
        QVERIFY(view);
        QVERIFY(view->triggers.isEmpty());

        QCOMPARE(run(*dialect.dropObject(renamed, false)), QString());
        QVERIFY(!m_conn->catalog().view(renamed));
    }

    // Dependencies by name (decision 256): what a view's SQL names, the views naming an object.
    void dependencies()
    {
        exec(u"CREATE VIEW dep_orders AS SELECT * FROM \"orders\" WHERE amount > 100"_s);
        exec(u"CREATE VIEW dep_customers AS SELECT c.* FROM customer c JOIN dep_orders o "
             u"ON o.customer_id = c.id"_s);
        const auto names = [](const QList<DependencyDef> &list, bool usedBy) {
            QStringList out;
            for (const DependencyDef &d : list) {
                if (d.usedBy == usedBy)
                    out << d.object.path.last().kind + u':' + d.object.path.last().name;
            }
            return out;
        };
        const ObjectPath views = mainPath().child(ref(kind::Group, group::Views));
        Result<QList<DependencyDef>> deps
            = m_conn->catalog().dependencies(views.child(ref(kind::View, u"dep_orders"_s)));
        QVERIFY2(deps, qPrintable(deps ? QString() : deps.error().toString()));
        QCOMPARE(names(*deps, false), QStringList{u"table:orders"_s});
        QCOMPARE(names(*deps, true), QStringList{u"view:dep_customers"_s});
        QCOMPARE(deps->first().object.path.parts.at(1).name, QString(group::Tables));
        deps = m_conn->catalog().dependencies(views.child(ref(kind::View, u"dep_customers"_s)));
        QVERIFY(deps);
        QCOMPARE(names(*deps, false), (QStringList{u"table:customer"_s, u"view:dep_orders"_s}));
        QVERIFY(names(*deps, true).isEmpty());
        deps = m_conn->catalog().dependencies(tablePath(u"orders"_s));
        QVERIFY(deps);
        QVERIFY(names(*deps, true).contains(u"view:dep_orders"_s)); // other tests' views too
        QVERIFY(!names(*deps, true).contains(u"view:dep_customers"_s));
        exec(u"DROP VIEW dep_customers"_s);
        exec(u"DROP VIEW dep_orders"_s);
    }

    // Triggers (decision 259): read back from sqlite_schema, from the database's group or the
    // table's; changed and renamed (dropped and created in one transaction); their table and
    // what the body names as what they use; dropped.
    void triggers()
    {
        exec(u"CREATE TABLE trg_log (id INTEGER, what TEXT)"_s);
        exec(u"CREATE TRIGGER customer_log AFTER UPDATE OF name ON customer FOR EACH ROW "
             u"WHEN new.name <> old.name BEGIN INSERT INTO trg_log VALUES (new.id, 'name'); END"_s);
        const ObjectPath triggers = mainPath().child(ref(kind::Group, group::Triggers));
        const ObjectPath path = triggers.child(ref(kind::Trigger, u"customer_log"_s));
        const sqlite::SqliteDialect dialect;
        Result<TriggerDef> t = m_conn->catalog().trigger(path);
        QVERIFY2(t, qPrintable(t ? QString() : t.error().toString()));
        QCOMPARE(t->schema, u"main"_s);
        QCOMPARE(t->table, u"customer"_s);
        QCOMPARE(t->timing, u"AFTER"_s);
        QCOMPARE(t->events, QStringList{u"UPDATE"_s});
        QCOMPARE(t->updateColumns, QStringList{u"name"_s});
        QCOMPARE(t->when, u"new.name <> old.name"_s);
        QCOMPARE(t->body, u"INSERT INTO trg_log VALUES (new.id, 'name');"_s);
        QVERIFY(dialect.triggerChanges({.before = *t, .after = *t})->steps.isEmpty());
        // Under its table, not another one's.
        const ObjectPath underTable = tablePath(u"customer"_s)
                                          .child(ref(kind::Group, group::Triggers))
                                          .child(ref(kind::Trigger, u"customer_log"_s));
        QVERIFY(m_conn->catalog().trigger(underTable));
        QVERIFY(!m_conn->catalog().trigger(tablePath(u"orders"_s)
                                               .child(ref(kind::Group, group::Triggers))
                                               .child(ref(kind::Trigger, u"customer_log"_s))));

        const Result<QList<DependencyDef>> uses = m_conn->catalog().dependencies(path);
        QVERIFY2(uses, qPrintable(uses ? QString() : uses.error().toString()));
        QStringList used;
        for (const DependencyDef &d : *uses) {
            QVERIFY(!d.usedBy);
            used << d.object.path.last().name;
        }
        QCOMPARE(used, (QStringList{u"customer"_s, u"trg_log"_s}));

        TriggerChange change{.before = *t, .after = *t};
        change.after.name = u"customer_renamed"_s;
        change.after.timing = u"BEFORE"_s;
        change.after.when.clear();
        change.after.body = u"INSERT INTO trg_log VALUES (old.id, 'renamed')"_s;
        QCOMPARE(run(*dialect.triggerChanges(change)), QString());
        QVERIFY(!m_conn->catalog().trigger(path));
        const ObjectPath renamed = triggers.child(ref(kind::Trigger, u"customer_renamed"_s));
        Result<TriggerDef> back = m_conn->catalog().trigger(renamed);
        QVERIFY2(back, qPrintable(back ? QString() : back.error().toString()));
        QCOMPARE(back->timing, u"BEFORE"_s);
        QVERIFY(back->when.isEmpty());
        QCOMPARE(back->body, u"INSERT INTO trg_log VALUES (old.id, 'renamed');"_s);
        QCOMPARE(back->updateColumns, QStringList{u"name"_s});

        const Result<EditChoices> choices = m_conn->catalog().editChoices(mainPath());
        QVERIFY(choices);
        QVERIFY(choices->tables.contains(u"customer"_s));
        QVERIFY(choices->tables.contains(u"trg_log"_s));

        QCOMPARE(run(*dialect.dropObject(renamed, false)), QString());
        QVERIFY(!m_conn->catalog().trigger(renamed));
        exec(u"DROP TABLE trg_log"_s);
    }

    void parseCreateView_data()
    {
        QTest::addColumn<QString>("sql");
        QTest::addColumn<QStringList>("columns");
        QTest::addColumn<QString>("query");
        QTest::newRow("plain") << u"CREATE VIEW v AS SELECT 1"_s << QStringList() << u"SELECT 1"_s;
        QTest::newRow("temp, if not exists, schema, quotes")
            << u"create temp view if not exists \"main\".[my v] (\"a\", `b`) as\n  with x as "
               "(select 1) select * from x;"_s
            << QStringList{u"a"_s, u"b"_s} << u"with x as (select 1) select * from x"_s;
        QTest::newRow("comments") << u"CREATE /* c */ VIEW v -- note\nAS VALUES (1)"_s
                                  << QStringList() << u"VALUES (1)"_s;
        QTest::newRow("not a view") << u"CREATE TABLE t (x)"_s << QStringList() << QString();
        QTest::newRow("no query") << u"CREATE VIEW v AS"_s << QStringList() << QString();
    }

    void parseCreateView()
    {
        QFETCH(QString, sql);
        QFETCH(QStringList, columns);
        QFETCH(QString, query);
        const std::optional<sqlite::CreateViewInfo> info = sqlite::parseCreateView(sql);
        QCOMPARE(info.has_value(), !query.isEmpty());
        if (info) {
            QCOMPARE(info->columnNames, columns);
            QCOMPARE(info->query, query);
        }
    }
};

QTEST_GUILESS_MAIN(TestSqliteCatalog)
#include "tst_sqlite_catalog.moc"
