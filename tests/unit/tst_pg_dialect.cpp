// SPDX-License-Identifier: GPL-3.0-or-later
// The PostgreSQL dialect: dollar quotes, nested comments, E'' strings, BEGIN ATOMIC bodies,
// $n placeholders, SELECT INTO, literal quoting (specs/driver-api.md §5).
#include "pgdialect.h"

#include <QTest>

#include <algorithm>
#include <functional>
#include <limits>

using namespace Qt::StringLiterals;
using owl::StatementClass;

Q_DECLARE_METATYPE(owl::StatementClass)

class TestPgDialect : public QObject
{
    Q_OBJECT

    owl::postgres::PgDialect m_dialect;

    QStringList split(const QString &script) const
    {
        QStringList out;
        for (const owl::StatementSpan &span : m_dialect.split(script))
            out << span.in(script).toString();
        return out;
    }

    static owl::ColumnDef col(const QString &name, const QString &type, bool nullable = true)
    {
        owl::ColumnDef c;
        c.name = name;
        c.type = type;
        c.nullable = nullable;
        return c;
    }

    static QStringList sql(const owl::Result<owl::DdlPlan> &plan)
    {
        QStringList out;
        if (plan) {
            for (const owl::DdlStep &step : plan->steps)
                out << step.sql;
        }
        return out;
    }

private slots:
    // Table browsing (specs/data-grid.md §2): the object as this engine's connection names it.
    void browseQueries()
    {
        const owl::ObjectPath path
            = owl::ObjectPath{}
                  .child({.kind = owl::kind::Database, .name = u"app"_s, .oid = {}})
                  .child({.kind = owl::kind::Schema, .name = u"public"_s, .oid = {}})
                  .child({.kind = owl::kind::Group, .name = owl::group::Tables, .oid = {}})
                  .child({.kind = owl::kind::Table, .name = u"my \"users\""_s, .oid = {}});
        QCOMPARE(m_dialect.qualifiedName(path), u"\"public\".\"my \"\"users\"\"\""_s);
        owl::BrowseRequest request;
        request.object = path;
        QCOMPARE(m_dialect.browseQuery(request),
                 u"SELECT * FROM \"public\".\"my \"\"users\"\"\""_s);
        request.where = u"  id > 5 "_s;
        request.orderBy = {{.column = u"id"_s, .descending = false},
                           {.column = u"created at"_s, .descending = true}};
        request.limit = 1001;
        request.offset = 2000;
        QCOMPARE(
            m_dialect.browseQuery(request),
            u"SELECT * FROM \"public\".\"my \"\"users\"\"\" WHERE id > 5 ORDER BY \"id\", \"created at\" DESC LIMIT 1001 OFFSET 2000"_s);
        QCOMPARE(m_dialect.countQuery(request),
                 u"SELECT count(*) FROM \"public\".\"my \"\"users\"\"\" WHERE id > 5"_s);
    }
    // Staged grid edits (specs/data-grid.md §5.3): literals inline, rows by their original key.
    void rowChanges()
    {
        using owl::RowChange;
        owl::RowChange change;
        change.table = owl::ObjectPath{}
                           .child({.kind = owl::kind::Database, .name = u"app"_s, .oid = {}})
                           .child({.kind = owl::kind::Schema, .name = u"public"_s, .oid = {}})
                           .child({.kind = owl::kind::Group, .name = owl::group::Tables, .oid = {}})
                           .child({.kind = owl::kind::Table, .name = u"item"_s, .oid = {}});
        change.kind = RowChange::Kind::Update;
        change.key = {{u"id"_s, owl::Value::fromInt(7)}, {u"code"_s, owl::Value::null()}};
        change.values = {{u"name"_s, owl::Value::text(u"it's"_s)}, {u"note"_s, owl::Value::null()}};
        QCOMPARE(
            m_dialect.rowChangeSql(change),
            u"UPDATE \"public\".\"item\" SET \"name\" = 'it''s', \"note\" = NULL WHERE \"id\" = 7 AND \"code\" IS NULL"_s);
        change.kind = RowChange::Kind::Delete;
        QCOMPARE(m_dialect.rowChangeSql(change),
                 u"DELETE FROM \"public\".\"item\" WHERE \"id\" = 7 AND \"code\" IS NULL"_s);
        change.kind = RowChange::Kind::Insert;
        change.key.clear();
        QCOMPARE(m_dialect.rowChangeSql(change),
                 u"INSERT INTO \"public\".\"item\" (\"name\", \"note\") VALUES ('it''s', NULL)"_s);
        change.values.clear();
        QCOMPARE(m_dialect.rowChangeSql(change),
                 u"INSERT INTO \"public\".\"item\" DEFAULT VALUES"_s);
        QCOMPARE(m_dialect.beginTransactionSql(), u"BEGIN"_s);
    }

    void split_data()
    {
        QTest::addColumn<QString>("script");
        QTest::addColumn<QStringList>("statements");

        QTest::newRow("dollar-quoted function body")
            << u"CREATE FUNCTION f() RETURNS int AS $$ BEGIN RETURN 1; END; $$ LANGUAGE plpgsql;"
               u" SELECT f()"_s
            << QStringList{u"CREATE FUNCTION f() RETURNS int AS $$ BEGIN RETURN 1; END; $$ "
                           u"LANGUAGE plpgsql"_s,
                           u"SELECT f()"_s};
        QTest::newRow("tagged dollar quotes nest")
            << u"DO $outer$ BEGIN EXECUTE $q$SELECT 1; SELECT 2$q$; END $outer$; SELECT 3"_s
            << QStringList{u"DO $outer$ BEGIN EXECUTE $q$SELECT 1; SELECT 2$q$; END $outer$"_s,
                           u"SELECT 3"_s};
        QTest::newRow("nested block comments")
            << u"SELECT 1 /* a /* b; */ c; */; SELECT 2"_s
            << QStringList{u"SELECT 1 /* a /* b; */ c; */"_s, u"SELECT 2"_s};
        QTest::newRow("E string with backslash quote")
            << u"SELECT E'it\\'s; ok'; SELECT 2"_s
            << QStringList{u"SELECT E'it\\'s; ok'"_s, u"SELECT 2"_s};
        QTest::newRow("standard string: backslash is literal")
            << u"SELECT 'C:\\'; SELECT 2"_s << QStringList{u"SELECT 'C:\\'"_s, u"SELECT 2"_s};
        QTest::newRow("BEGIN ATOMIC body")
            << u"CREATE FUNCTION f() RETURNS int LANGUAGE sql BEGIN ATOMIC SELECT 1; "
               u"SELECT CASE WHEN true THEN 2 END; END; SELECT 3"_s
            << QStringList{u"CREATE FUNCTION f() RETURNS int LANGUAGE sql BEGIN ATOMIC SELECT 1; "
                           u"SELECT CASE WHEN true THEN 2 END; END"_s,
                           u"SELECT 3"_s};
        QTest::newRow("trigger is a plain statement")
            << u"CREATE TRIGGER t BEFORE INSERT ON a FOR EACH ROW EXECUTE FUNCTION f(); "
               u"BEGIN; SELECT 1; COMMIT"_s
            << QStringList{
                   u"CREATE TRIGGER t BEFORE INSERT ON a FOR EACH ROW EXECUTE FUNCTION f()"_s,
                   u"BEGIN"_s, u"SELECT 1"_s, u"COMMIT"_s};
        QTest::newRow("$1 is not a dollar quote")
            << u"SELECT $1; SELECT $2"_s << QStringList{u"SELECT $1"_s, u"SELECT $2"_s};
    }

    void split()
    {
        QFETCH(QString, script);
        QFETCH(QStringList, statements);
        QCOMPARE(split(script), statements);
    }

    void classify_data()
    {
        QTest::addColumn<QString>("sql");
        QTest::addColumn<StatementClass>("expected");
        QTest::newRow("select") << u"SELECT * FROM t"_s << StatementClass::Read;
        QTest::newRow("select into") << u"SELECT * INTO new_t FROM t"_s << StatementClass::Ddl;
        QTest::newRow("with select into")
            << u"WITH a AS (SELECT 1) SELECT * INTO b FROM a"_s << StatementClass::Ddl;
        QTest::newRow("INTO in a subquery string")
            << u"SELECT 'INTO', (SELECT 1) FROM t"_s << StatementClass::Read;
        QTest::newRow("insert into") << u"INSERT INTO t VALUES (1)"_s << StatementClass::Write;
        QTest::newRow("copy to") << u"COPY t TO STDOUT"_s << StatementClass::Read;
        QTest::newRow("copy from") << u"COPY t FROM STDIN"_s << StatementClass::Write;
        QTest::newRow("truncate") << u"TRUNCATE t"_s << StatementClass::WriteUnbounded;
        QTest::newRow("do block") << u"DO $$BEGIN DELETE FROM t; END$$"_s << StatementClass::Write;
        QTest::newRow("explain analyze delete")
            << u"EXPLAIN (ANALYZE) DELETE FROM t"_s << StatementClass::WriteUnbounded;
        QTest::newRow("explain analyze with options")
            << u"EXPLAIN (ANALYZE, TIMING OFF, FORMAT JSON) UPDATE t SET a = 1 WHERE b"_s
            << StatementClass::Write;
        QTest::newRow("explain with options only plans")
            << u"EXPLAIN (COSTS OFF, VERBOSE) DELETE FROM t"_s << StatementClass::Read;
        QTest::newRow("start transaction") << u"START TRANSACTION"_s << StatementClass::Tx;
        QTest::newRow("set") << u"SET search_path = a"_s << StatementClass::Other;
        QTest::newRow("show") << u"SHOW search_path"_s << StatementClass::Read;
        QTest::newRow("refresh") << u"REFRESH MATERIALIZED VIEW v"_s << StatementClass::Write;
    }

    void classify()
    {
        QFETCH(QString, sql);
        QFETCH(StatementClass, expected);
        QCOMPARE(m_dialect.classify(sql), expected);
    }

    // Manual commit opens a transaction before a statement, except where it can't run in one.
    void runsInTransaction_data()
    {
        QTest::addColumn<QString>("sql");
        QTest::addColumn<bool>("expected");
        QTest::newRow("select") << u"SELECT 1"_s << true;
        QTest::newRow("update") << u"update t set x = 1"_s << true;
        QTest::newRow("ddl") << u"CREATE TABLE t (x int)"_s << true;
        QTest::newRow("begin") << u"BEGIN"_s << false;
        QTest::newRow("commit") << u"commit"_s << false;
        QTest::newRow("empty") << u"  -- nothing"_s << false;
        QTest::newRow("vacuum") << u"VACUUM t"_s << false;
        QTest::newRow("index concurrently") << u"CREATE INDEX CONCURRENTLY i ON t (x)"_s << false;
        QTest::newRow("create database") << u"CREATE DATABASE d"_s << false;
        QTest::newRow("drop tablespace") << u"DROP TABLESPACE s"_s << false;
        QTest::newRow("alter system") << u"ALTER SYSTEM SET work_mem = '4MB'"_s << false;
        QTest::newRow("reindex database") << u"REINDEX DATABASE d"_s << false;
        QTest::newRow("reindex table") << u"REINDEX TABLE t"_s << true;
    }

    void runsInTransaction()
    {
        QFETCH(QString, sql);
        QFETCH(bool, expected);
        QCOMPARE(m_dialect.runsInTransaction(sql), expected);
    }

    void placeholders()
    {
        const QString sql
            = u"SELECT $1, $12, data ? 'k', data ?| array['a'], x::int, arr[1:2], '$3', $$ $4 $$"_s;
        QStringList names;
        for (const owl::Placeholder &p : m_dialect.placeholders(sql))
            names << p.name;
        QCOMPARE(names, (QStringList{u"1"_s, u"12"_s}));
    }

    void quoting()
    {
        QCOMPARE(m_dialect.quoteIdentifier(u"User"_s), u"\"User\""_s);
        QCOMPARE(m_dialect.quoteLiteral(owl::Value::bytes(QByteArray("\x00\xff", 2))),
                 u"'\\x00ff'::bytea"_s);
        QCOMPARE(
            m_dialect.quoteLiteral(owl::Value::fromDouble(std::numeric_limits<double>::infinity())),
            u"'Infinity'::float8"_s);
        QCOMPARE(m_dialect.quoteLiteral(owl::Value::text(u"it's"_s)), u"'it''s'"_s);
    }

    // Find in database (decision 239): one column's condition, values as literals.
    void findTextCondition_data()
    {
        QTest::addColumn<QString>("column");
        QTest::addColumn<int>("kind");
        QTest::addColumn<QString>("text");
        QTest::addColumn<int>("match");
        QTest::addColumn<bool>("matchCase");
        QTest::addColumn<QString>("expected");
        const auto row
            = [](const char *name, const QString &column, owl::ValueKind kind, const QString &text,
                 owl::TextMatch match, bool matchCase, const QString &expected) {
                  QTest::newRow(name)
                      << column << int(kind) << text << int(match) << matchCase << expected;
              };
        using owl::TextMatch;
        using owl::ValueKind;
        row("contains, wildcards escaped", u"note"_s, ValueKind::Text, u"50%_off!"_s,
            TextMatch::Contains, false, u"\"note\" ILIKE '%50!%!_off!!%' ESCAPE '!'"_s);
        row("contains, case, cast", u"qty"_s, ValueKind::Int, u"12"_s, TextMatch::Contains, true,
            u"\"qty\"::text LIKE '%12%' ESCAPE '!'"_s);
        row("starts with, quote", u"Note"_s, ValueKind::Text, u"it's"_s, TextMatch::StartsWith,
            false, u"\"Note\" ILIKE 'it''s%' ESCAPE '!'"_s);
        row("exact, json", u"doc"_s, ValueKind::Json, u"A"_s, TextMatch::Exact, false,
            u"lower(\"doc\"::text) = lower('A')"_s);
        row("exact, case, not escaped", u"note"_s, ValueKind::Text, u"a%"_s, TextMatch::Exact, true,
            u"\"note\" = 'a%'"_s);
    }

    void findTextCondition()
    {
        QFETCH(QString, column);
        QFETCH(int, kind);
        QFETCH(QString, text);
        QFETCH(int, match);
        QFETCH(bool, matchCase);
        QFETCH(QString, expected);
        QCOMPARE(m_dialect.findTextCondition(column, static_cast<owl::ValueKind>(kind), text,
                                             static_cast<owl::TextMatch>(match), matchCase),
                 expected);
    }

    // Structure editing (decision 212): one transaction; drops, renames, column changes, adds,
    // comments, then the table's own rename.
    void tableChanges()
    {
        owl::TableDef table;
        table.schema = u"public"_s;
        table.name = u"users"_s;
        table.kind = u"table"_s;
        table.columns = {col(u"id"_s, u"bigint"_s, false), col(u"mail"_s, u"text"_s, false),
                         col(u"legacy"_s, u"boolean"_s), col(u"status"_s, u"text"_s)};
        QCOMPARE(m_dialect.tableEditFeatures().columns, true);
        QCOMPARE(m_dialect.tableEditFeatures().reorder, false);

        owl::TableChange change = owl::TableChange::unchanged(table);
        owl::Result<owl::DdlPlan> plan = m_dialect.tableChanges(change);
        QVERIFY(plan);
        QVERIFY(plan->steps.isEmpty());

        // legacy dropped, mail → email (nullable, commented), status typed and defaulted, a new
        // column, the table renamed and commented.
        change.after.columns.removeAt(2);
        change.origins.removeAt(2);
        change.after.columns[1].name = u"email"_s;
        change.after.columns[1].nullable = true;
        change.after.columns[1].comment = u"Login's address"_s;
        change.after.columns[2].type = u"varchar(20)"_s;
        change.after.columns[2].defaultExpr = u"'active'"_s;
        owl::ColumnDef added = col(u"created_at"_s, u"timestamptz"_s, false);
        added.defaultExpr = u"now()"_s;
        change.after.columns << added;
        change.origins << QString();
        change.after.name = u"accounts"_s;
        change.after.comment = u"People"_s;
        plan = m_dialect.tableChanges(change);
        QVERIFY2(plan, qPrintable(plan ? QString() : plan.error().message));
        QVERIFY(plan->transactional);
        QCOMPARE(
            sql(plan),
            (QStringList{
                uR"(ALTER TABLE "public"."users" DROP COLUMN "legacy")"_s,
                uR"(ALTER TABLE "public"."users" RENAME COLUMN "mail" TO "email")"_s,
                uR"(ALTER TABLE "public"."users" ALTER COLUMN "email" DROP NOT NULL)"_s,
                uR"(ALTER TABLE "public"."users" ALTER COLUMN "status" TYPE varchar(20))"_s,
                uR"(ALTER TABLE "public"."users" ALTER COLUMN "status" SET DEFAULT 'active')"_s,
                uR"(ALTER TABLE "public"."users" ADD COLUMN "created_at" timestamptz DEFAULT now() NOT NULL)"_s,
                uR"(COMMENT ON COLUMN "public"."users"."email" IS 'Login''s address')"_s,
                uR"(COMMENT ON TABLE "public"."users" IS 'People')"_s,
                uR"(ALTER TABLE "public"."users" RENAME TO "accounts")"_s}));
        QVERIFY(plan->steps.at(0).destructive);
        QVERIFY(plan->steps.at(0).note.contains(u"legacy"_s));
        QVERIFY(!plan->steps.at(1).destructive);

        // Existing columns keep their order; new ones go last.
        change = owl::TableChange::unchanged(table);
        change.after.columns.move(0, 1);
        change.origins.move(0, 1);
        QVERIFY(!m_dialect.tableChanges(change));
        change = owl::TableChange::unchanged(table);
        change.after.columns.prepend(col(u"x"_s, u"int"_s));
        change.origins.prepend(QString());
        QVERIFY(!m_dialect.tableChanges(change));

        // Invalid edits fail before any SQL: duplicate names, no type, no columns.
        change = owl::TableChange::unchanged(table);
        change.after.columns[1].name = u"ID"_s;
        QVERIFY(!m_dialect.tableChanges(change));
        change = owl::TableChange::unchanged(table);
        change.after.columns[1].type.clear();
        QVERIFY(!m_dialect.tableChanges(change));
        change = owl::TableChange::unchanged(table);
        change.after.columns.clear();
        change.origins.clear();
        QVERIFY(!m_dialect.tableChanges(change));
    }

    // Keys, indexes, foreign keys and checks (decision 214): drops first, then the columns,
    // then adds; renames as RENAME CONSTRAINT / ALTER INDEX.
    void tableChangesCreate()
    {
        // A new table (decision 216): `before` has no name, every origin is empty.
        owl::TableChange change;
        change.before.schema = u"public"_s;
        change.before.kind = u"table"_s;
        change.after = change.before;
        change.after.name = u"orders"_s;
        owl::ColumnDef id = col(u"id"_s, u"bigint"_s, false);
        id.autoIncrement = true;
        owl::ColumnDef note = col(u"note"_s, u"text"_s);
        note.comment = u"Free text"_s;
        change.after.columns = {id, col(u"customer_id"_s, u"bigint"_s, false), note};
        change.origins = {QString(), QString(), QString()};
        change.after.primaryKey = {u"id"_s};
        change.after.uniques
            = {{.name = u"orders_note"_s, .columns = {u"note"_s}, .expression = {}}};
        change.uniqueOrigins = {QString()};
        owl::IndexDef index;
        index.name = u"orders_customer"_s;
        index.columns = {u"customer_id"_s};
        change.after.indexes = {index};
        change.indexOrigins = {QString()};
        change.after.checks = {
            {.name = u"orders_note_len"_s, .columns = {}, .expression = u"length(note) < 100"_s}};
        change.checkOrigins = {QString()};
        owl::ForeignKeyDef fk;
        fk.name = u"orders_customer_fk"_s;
        fk.columns = {u"customer_id"_s};
        fk.refTable = u"customers"_s;
        fk.refColumns = {u"id"_s};
        fk.onDelete = u"CASCADE"_s;
        change.after.foreignKeys = {fk};
        change.foreignKeyOrigins = {QString()};
        change.after.comment = u"Orders"_s;
        QVERIFY(change.creates());
        const owl::Result<owl::DdlPlan> plan = m_dialect.tableChanges(change);
        QVERIFY2(plan, qPrintable(plan ? QString() : plan.error().message));
        QVERIFY(plan->transactional);
        QCOMPARE(sql(plan),
                 (QStringList{
                     uR"(CREATE TABLE "public"."orders" (
    "id" bigint GENERATED BY DEFAULT AS IDENTITY NOT NULL,
    "customer_id" bigint NOT NULL,
    "note" text,
    PRIMARY KEY ("id"),
    CONSTRAINT "orders_note" UNIQUE ("note"),
    CONSTRAINT "orders_note_len" CHECK (length(note) < 100),
    CONSTRAINT "orders_customer_fk" FOREIGN KEY ("customer_id") REFERENCES "public"."customers" ("id") ON DELETE CASCADE
))"_s,
                     uR"(CREATE INDEX "orders_customer" ON "public"."orders" ("customer_id"))"_s,
                     uR"(COMMENT ON TABLE "public"."orders" IS 'Orders')"_s,
                     uR"(COMMENT ON COLUMN "public"."orders"."note" IS 'Free text')"_s}));
        change.after.name.clear();
        QVERIFY(!m_dialect.tableChanges(change)); // a name is needed
    }

    void tableChangesKeys()
    {
        owl::TableDef table;
        table.schema = u"public"_s;
        table.name = u"orders"_s;
        table.kind = u"table"_s;
        table.columns = {col(u"id"_s, u"int"_s, false), col(u"customer"_s, u"int"_s),
                         col(u"code"_s, u"text"_s), col(u"total"_s, u"numeric"_s)};
        table.primaryKeyName = u"orders_pkey"_s;
        table.primaryKey = {u"id"_s};
        table.uniques = {{.name = u"orders_code_key"_s, .columns = {u"code"_s}, .expression = {}}};
        table.indexes = {{.name = u"orders_pkey"_s,
                          .columns = {u"id"_s},
                          .unique = true,
                          .primary = true,
                          .method = {},
                          .predicate = {},
                          .definition = {}},
                         {.name = u"orders_code_key"_s,
                          .columns = {u"code"_s},
                          .unique = true,
                          .primary = false,
                          .method = {},
                          .predicate = {},
                          .definition = {}},
                         {.name = u"orders_total_idx"_s,
                          .columns = {u"total"_s},
                          .unique = false,
                          .primary = false,
                          .method = u"btree"_s,
                          .predicate = {},
                          .definition = {}}};
        table.foreignKeys = {{.name = u"orders_customer_fkey"_s,
                              .columns = {u"customer"_s},
                              .refSchema = u"public"_s,
                              .refTable = u"customers"_s,
                              .refColumns = {u"id"_s},
                              .onUpdate = u"NO ACTION"_s,
                              .onDelete = u"CASCADE"_s}};
        table.checks
            = {{.name = u"orders_total_check"_s, .columns = {}, .expression = u"total > 0"_s}};
        QVERIFY(owl::checkTableChange(owl::TableChange::unchanged(table)));
        QVERIFY(m_dialect.tableChanges(owl::TableChange::unchanged(table))->steps.isEmpty());

        // A column rename alone leaves keys, indexes and FKs on it as they are (the server
        // renames it there).
        owl::TableChange change = owl::TableChange::unchanged(table);
        change.after.columns[1].name = u"customer_id"_s;
        change.after.foreignKeys[0].columns = {u"customer_id"_s};
        QCOMPARE(sql(m_dialect.tableChanges(change)).size(), 1);

        // Changed: the FK's delete rule, the index's columns (one renamed, one expression), the
        // check renamed; dropped: the unique key; added: a unique key and an index; the primary
        // key now spans two columns.
        change = owl::TableChange::unchanged(table);
        change.after.foreignKeys[0].onDelete = u"SET NULL"_s;
        change.after.indexes[2].columns = {u"total"_s, u"lower(code)"_s};
        change.after.checks[0].name = u"total_positive"_s;
        change.after.uniques.clear();
        change.uniqueOrigins.clear();
        change.after.uniques << owl::ConstraintDef{.name = u"orders_customer_code_key"_s,
                                                   .columns = {u"customer"_s, u"code"_s},
                                                   .expression = {}};
        change.uniqueOrigins << QString();
        change.after.indexes.removeAt(1); // the old unique key's index
        change.indexOrigins.removeAt(1);
        change.after.primaryKey = {u"id"_s, u"customer"_s};
        const owl::Result<owl::DdlPlan> plan = m_dialect.tableChanges(change);
        QVERIFY2(plan, qPrintable(plan ? QString() : plan.error().message));
        QCOMPARE(
            sql(plan),
            (QStringList{
                uR"(ALTER TABLE "public"."orders" DROP CONSTRAINT "orders_customer_fkey")"_s,
                uR"(ALTER TABLE "public"."orders" DROP CONSTRAINT "orders_code_key")"_s,
                uR"(ALTER TABLE "public"."orders" DROP CONSTRAINT "orders_pkey")"_s,
                uR"(DROP INDEX "public"."orders_total_idx")"_s,
                uR"(ALTER TABLE "public"."orders" ADD CONSTRAINT "orders_pkey" PRIMARY KEY ("id", "customer"))"_s,
                uR"(ALTER TABLE "public"."orders" ADD CONSTRAINT "orders_customer_code_key" UNIQUE ("customer", "code"))"_s,
                uR"(CREATE INDEX "orders_total_idx" ON "public"."orders" USING btree ("total", (lower(code))))"_s,
                uR"(ALTER TABLE "public"."orders" ADD CONSTRAINT "orders_customer_fkey" FOREIGN KEY ("customer") REFERENCES "public"."customers" ("id") ON DELETE SET NULL)"_s,
                uR"(ALTER TABLE "public"."orders" RENAME CONSTRAINT "orders_total_check" TO "total_positive")"_s}));
        QVERIFY(plan->steps.at(1).destructive); // the unique key goes for good
        QVERIFY(!plan->steps.at(2).destructive); // the primary key comes back
        QVERIFY(!plan->steps.at(0).destructive);

        // Invalid: a key on a column that isn't there, an FK without its referenced columns.
        change = owl::TableChange::unchanged(table);
        change.after.primaryKey = {u"nope"_s};
        QVERIFY(!m_dialect.tableChanges(change));
        change = owl::TableChange::unchanged(table);
        change.after.foreignKeys[0].refColumns.clear();
        QVERIFY(!m_dialect.tableChanges(change));
    }

    // Views (decision 254): CREATE with options and a check option, then a rename, CREATE OR
    // REPLACE for the query and options, COMMENT ON VIEW, in one transaction; recreate drops
    // first, a destructive step.
    // Functions and procedures (decision 257): CREATE with arguments, options, SET and the body
    // in free dollar quotes; CREATE OR REPLACE, RENAME and COMMENT in place; a new signature
    // dropped and created; overloads named by their arguments.
    void routineChanges()
    {
        const owl::ObjectEditFeatures f = m_dialect.objectEditFeatures();
        QVERIFY(f.routines && f.routineOptions && f.replaceRoutine && f.routineRename);
        QVERIFY(f.routineOverloads && !f.routineCharacteristics);
        const auto argument = [](const QString &mode, const QString &name, const QString &type,
                                 const QString &defaultValue = {}) {
            owl::RoutineArgument a;
            a.mode = mode;
            a.name = name;
            a.type = type;
            a.defaultValue = defaultValue;
            return a;
        };
        owl::RoutineDef fn;
        fn.schema = u"app"_s;
        fn.name = u"Total"_s;
        fn.arguments = {argument(u"IN"_s, u"a"_s, u"integer"_s),
                        argument(u"IN"_s, u"b"_s, u"integer"_s, u"1"_s)};
        fn.returnType = u"integer"_s;
        fn.language = u"plpgsql"_s;
        fn.body = u"BEGIN RETURN a + b; -- costs $$\nEND;"_s;
        fn.volatility = u"STABLE"_s;
        fn.strict = true;
        fn.parallel = u"SAFE"_s;
        fn.cost = 10;
        fn.config = {u"search_path=app, \"$user\""_s, u"TimeZone=Europe/Berlin"_s};
        fn.comment = u"Sums"_s;
        owl::RoutineChange change;
        change.before.schema = u"app"_s;
        change.after = fn;
        owl::Result<owl::DdlPlan> plan = m_dialect.routineChanges(change);
        QVERIFY2(plan, qPrintable(plan ? QString() : plan.error().message));
        QVERIFY(plan->transactional);
        QCOMPARE(sql(plan),
                 (QStringList{
                     u"CREATE FUNCTION \"app\".\"Total\"(IN \"a\" integer, IN \"b\" integer "
                     "DEFAULT 1)\nRETURNS integer\nLANGUAGE plpgsql\nSTABLE STRICT "
                     "PARALLEL SAFE COST 10\nSET search_path = app, \"$user\"\n"
                     "SET TimeZone = 'Europe/Berlin'\nAS $body$\nBEGIN RETURN a + b; "
                     "-- costs $$\nEND;\n$body$"_s,
                     u"COMMENT ON FUNCTION \"app\".\"Total\"(IN \"a\" integer, IN \"b\" integer) "
                     "IS 'Sums'"_s}));

        // In place: renamed first (by the old signature), then replaced, then commented.
        change.before = fn;
        change.after.name = u"total"_s;
        change.after.body = u"SELECT a + b"_s;
        change.after.language = u"sql"_s;
        change.after.comment.clear();
        change.after.config.clear();
        change.after.cost = 0;
        plan = m_dialect.routineChanges(change);
        QVERIFY(plan);
        QCOMPARE(
            sql(plan),
            (QStringList{
                u"ALTER FUNCTION \"app\".\"Total\"(IN \"a\" integer, IN \"b\" "
                "integer) RENAME TO \"total\""_s,
                u"CREATE OR REPLACE FUNCTION \"app\".\"total\"(IN \"a\" integer, IN \"b\" "
                "integer DEFAULT 1)\nRETURNS integer\nLANGUAGE sql\nSTABLE STRICT "
                "PARALLEL SAFE\nAS $$\nSELECT a + b\n$$"_s,
                u"COMMENT ON FUNCTION \"app\".\"total\"(IN \"a\" integer, IN \"b\" integer) IS "
                "NULL"_s}));
        QVERIFY(
            std::ranges::none_of(plan->steps, [](const owl::DdlStep &s) { return s.destructive; }));

        // A new argument type or return type: dropped by the old signature and created.
        change.after = fn;
        change.after.returnType = u"bigint"_s;
        plan = m_dialect.routineChanges(change);
        QVERIFY(plan);
        QCOMPARE(plan->steps.size(), 3);
        QCOMPARE(plan->steps.first().sql,
                 u"DROP FUNCTION \"app\".\"Total\"(IN \"a\" integer, IN \"b\" integer)"_s);
        QVERIFY(plan->steps.first().destructive);
        QVERIFY(plan->steps.at(1).sql.startsWith(u"CREATE FUNCTION"_s));
        change.after = fn;
        change.after.arguments.removeLast();
        plan = m_dialect.routineChanges(change);
        QVERIFY(plan);
        QVERIFY(plan->steps.first().destructive);

        // RETURNS TABLE, ROWS, SETOF; a SQL-standard body as written; a procedure.
        owl::RoutineDef set;
        set.schema = u"app"_s;
        set.name = u"items"_s;
        set.language = u"sql"_s;
        set.returnsTable
            = {argument({}, u"id"_s, u"integer"_s), argument({}, u"Label"_s, u"text"_s)};
        set.rows = 20;
        set.standardBody = true;
        set.body = u"BEGIN ATOMIC\n  SELECT 1, 'a';\nEND"_s;
        change = owl::RoutineChange{.before = {}, .after = set};
        change.before.schema = u"app"_s;
        plan = m_dialect.routineChanges(change);
        QVERIFY2(plan, qPrintable(plan ? QString() : plan.error().message));
        QCOMPARE(sql(plan),
                 QStringList{u"CREATE FUNCTION \"app\".\"items\"()\nRETURNS TABLE (\"id\" "
                             "integer, \"Label\" text)\nLANGUAGE sql\nROWS 20\n"
                             "BEGIN ATOMIC\n  SELECT 1, 'a';\nEND"_s});
        QCOMPARE(m_dialect.routineCall(set), u"SELECT * FROM \"app\".\"items\"()"_s);
        set.returnsTable.clear();
        set.returnType = u"SETOF integer"_s;
        QCOMPARE(m_dialect.routineCall(set), u"SELECT * FROM \"app\".\"items\"()"_s);

        owl::RoutineDef proc;
        proc.schema = u"app"_s;
        proc.name = u"bump"_s;
        proc.kind = owl::kind::Procedure;
        proc.language = u"plpgsql"_s;
        proc.securityDefiner = true;
        proc.strict = true; // not a procedure's option: left out
        proc.arguments
            = {argument(u"INOUT"_s, u"n"_s, u"integer"_s), argument(u"OUT"_s, {}, u"text"_s)};
        proc.body = u"BEGIN n := n + 1; END"_s;
        change = owl::RoutineChange{.before = {}, .after = proc};
        change.before.schema = u"app"_s;
        plan = m_dialect.routineChanges(change);
        QVERIFY(plan);
        QCOMPARE(sql(plan),
                 QStringList{u"CREATE PROCEDURE \"app\".\"bump\"(INOUT \"n\" integer, OUT "
                             "text)\nLANGUAGE plpgsql\nSECURITY DEFINER\nAS $$\nBEGIN "
                             "n := n + 1; END\n$$"_s});
        QCOMPARE(m_dialect.routineCall(proc), u"CALL \"app\".\"bump\"(:n, NULL)"_s);
        QCOMPARE(sql(m_dialect.dropRoutine(proc, true)),
                 QStringList{
                     u"DROP PROCEDURE \"app\".\"bump\"(INOUT \"n\" integer, OUT text) CASCADE"_s});

        // Unnamed and oddly named arguments get :argN in Run….
        owl::RoutineDef unnamed = fn;
        unnamed.arguments
            = {argument(u"IN"_s, {}, u"integer"_s), argument(u"IN"_s, u"my arg"_s, u"text"_s)};
        QCOMPARE(m_dialect.routineCall(unnamed), u"SELECT \"app\".\"Total\"(:arg1, :arg2)"_s);

        // C and internal functions: only renamed and commented.
        owl::RoutineDef c = fn;
        c.language = u"c"_s;
        change = owl::RoutineChange{.before = c, .after = c};
        change.after.body = u"other_symbol"_s;
        QVERIFY(!m_dialect.routineChanges(change));
        change.after = c;
        change.after.name = u"renamed"_s;
        QVERIFY(m_dialect.routineChanges(change));

        // The checks every engine shares, and PostgreSQL's own.
        const auto refused = [&](const owl::RoutineDef &r, const QString &message) {
            const owl::Result<owl::DdlPlan> p
                = m_dialect.routineChanges({.before = {}, .after = r});
            if (p)
                return false;
            if (!p.error().message.contains(message)) {
                qWarning("%s", qPrintable(p.error().message));
                return false;
            }
            return true;
        };
        owl::RoutineDef bad = fn;
        bad.name.clear();
        QVERIFY(refused(bad, u"needs a name"_s));
        bad = fn;
        bad.returnType.clear();
        QVERIFY(refused(bad, u"needs a return type"_s));
        bad = fn;
        bad.returnsTable = set.returnsTable;
        bad.returnsTable = {argument({}, u"x"_s, u"int"_s)};
        QVERIFY(refused(bad, u"not both"_s));
        bad = fn;
        bad.arguments.last().name = u"A"_s;
        QVERIFY(refused(bad, u"used twice"_s));
        bad = fn;
        bad.arguments.last().type.clear();
        QVERIFY(refused(bad, u"needs a type"_s));
        bad = fn;
        bad.arguments.last().mode = u"REF"_s;
        QVERIFY(refused(bad, u"Unknown argument mode"_s));
        bad = fn;
        bad.volatility = u"SOMETIMES"_s;
        QVERIFY(refused(bad, u"Unknown volatility"_s));
        bad = proc;
        bad.arguments = {argument(u"VARIADIC"_s, u"v"_s, u"int[]"_s)};
        QVERIFY(refused(bad, u"VARIADIC"_s));
        change = owl::RoutineChange{.before = fn, .after = fn};
        change.after.kind = owl::kind::Procedure;
        change.after.returnType.clear();
        QVERIFY(!m_dialect.routineChanges(change));
        change.after = fn;
        change.after.schema = u"other"_s;
        QVERIFY(!m_dialect.routineChanges(change));
    }

    void viewChanges()
    {
        QVERIFY(m_dialect.objectEditFeatures().views);
        QVERIFY(m_dialect.objectEditFeatures().replaceView);
        owl::ViewDef view;
        view.schema = u"shop"_s;
        view.name = u"recent"_s;
        view.query = u" SELECT id FROM orders;"_s;
        view.securityBarrier = true;
        view.checkOption = u"LOCAL"_s;
        view.comment = u"Last month's"_s;

        owl::ViewChange change;
        change.before.schema = u"shop"_s;
        change.after = view;
        owl::Result<owl::DdlPlan> plan = m_dialect.viewChanges(change);
        QVERIFY2(plan, qPrintable(plan ? QString() : plan.error().message));
        QVERIFY(plan->transactional);
        QCOMPARE(sql(plan),
                 (QStringList{u"CREATE VIEW \"shop\".\"recent\" WITH (security_barrier = true) AS\n"
                              "SELECT id FROM orders\nWITH LOCAL CHECK OPTION"_s,
                              u"COMMENT ON VIEW \"shop\".\"recent\" IS 'Last month''s'"_s}));

        change.before = view;
        plan = m_dialect.viewChanges(change);
        QVERIFY(plan);
        QVERIFY(plan->steps.isEmpty());

        change.after.name = u"latest"_s;
        change.after.query = u"SELECT id, total FROM orders"_s;
        change.after.checkOption.clear();
        change.after.securityInvoker = true;
        change.after.comment.clear();
        plan = m_dialect.viewChanges(change);
        QVERIFY(plan);
        QCOMPARE(sql(plan),
                 (QStringList{u"ALTER VIEW \"shop\".\"recent\" RENAME TO \"latest\""_s,
                              u"CREATE OR REPLACE VIEW \"shop\".\"latest\" WITH (security_barrier "
                              "= true, security_invoker = true) AS\nSELECT id, total FROM orders"_s,
                              u"COMMENT ON VIEW \"shop\".\"latest\" IS NULL"_s}));
        QVERIFY(!plan->steps.at(1).destructive);

        change.after = view;
        change.recreate = true;
        plan = m_dialect.viewChanges(change);
        QVERIFY(plan);
        QCOMPARE(sql(plan).size(), 3);
        QCOMPARE(sql(plan).at(0), u"DROP VIEW \"shop\".\"recent\""_s);
        QVERIFY(plan->steps.at(0).destructive);
        QVERIFY(sql(plan).at(1).startsWith(u"CREATE VIEW "_s));

        // Invalid: no name, no query, another schema, an unknown check option.
        change.recreate = false;
        change.after = view;
        change.after.name = u" "_s;
        QVERIFY(!m_dialect.viewChanges(change));
        change.after = view;
        change.after.query = u"  "_s;
        QVERIFY(!m_dialect.viewChanges(change));
        change.after = view;
        change.after.schema = u"public"_s;
        QVERIFY(!m_dialect.viewChanges(change));
        change.after = view;
        change.after.checkOption = u"SOMETIMES"_s;
        QVERIFY(!m_dialect.viewChanges(change));
    }

    // Materialized views (decision 256): created with their indexes; tablespace, indexes,
    // WITH [NO] DATA and the comment changed in place; a new query recreates them.
    void materializedViewChanges()
    {
        QVERIFY(m_dialect.objectEditFeatures().materializedViews);
        owl::ViewDef view;
        view.schema = u"shop"_s;
        view.name = u"totals"_s;
        view.kind = owl::kind::MaterializedView;
        view.query = u"SELECT customer_id, sum(total) AS total FROM orders GROUP BY 1"_s;
        const auto column = [](const QString &name) {
            owl::ColumnDef c;
            c.name = name;
            return c;
        };
        const auto index = [](const QString &name, const QStringList &columns, bool unique,
                              const QString &method = {}) {
            owl::IndexDef i;
            i.name = name;
            i.columns = columns;
            i.unique = unique;
            i.method = method;
            return i;
        };
        view.columns = {column(u"customer_id"_s), column(u"total"_s)};
        view.withData = false;
        view.accessMethod = u"heap"_s;
        view.tablespace = u"fast"_s;
        view.indexes = {index(u"totals_customer"_s, {u"customer_id"_s}, true)};
        owl::ViewChange change;
        change.before.schema = u"shop"_s;
        change.before.kind = owl::kind::MaterializedView;
        change.after = view;
        owl::Result<owl::DdlPlan> plan = m_dialect.viewChanges(change);
        QVERIFY2(plan, qPrintable(plan ? QString() : plan.error().message));
        QVERIFY(plan->transactional);
        QCOMPARE(sql(plan),
                 (QStringList{u"CREATE MATERIALIZED VIEW \"shop\".\"totals\" USING \"heap\" "
                              "TABLESPACE \"fast\" AS\nSELECT customer_id, sum(total) AS total "
                              "FROM orders GROUP BY 1\nWITH NO DATA"_s,
                              u"CREATE UNIQUE INDEX \"totals_customer\" ON \"shop\".\"totals\" "
                              "(\"customer_id\")"_s}));

        // In place: the tablespace back to the default, an index replaced and one added, filled,
        // a comment, renamed.
        change.before = view;
        change.after = view;
        change.after.name = u"sums"_s;
        change.after.tablespace.clear();
        change.after.indexes = {index(u"totals_customer"_s, {u"customer_id"_s, u"total"_s}, true),
                                index(u"totals_total"_s, {u"total DESC"_s}, false, u"btree"_s)};
        change.after.withData = true;
        change.after.comment = u"Per customer"_s;
        plan = m_dialect.viewChanges(change);
        QVERIFY2(plan, qPrintable(plan ? QString() : plan.error().message));
        QCOMPARE(
            sql(plan),
            (QStringList{u"ALTER MATERIALIZED VIEW \"shop\".\"totals\" RENAME TO \"sums\""_s,
                         u"ALTER MATERIALIZED VIEW \"shop\".\"sums\" SET TABLESPACE pg_default"_s,
                         u"DROP INDEX \"shop\".\"totals_customer\""_s,
                         u"CREATE UNIQUE INDEX \"totals_customer\" ON \"shop\".\"sums\" "
                         "(\"customer_id\", \"total\")"_s,
                         u"CREATE INDEX \"totals_total\" ON \"shop\".\"sums\" USING btree (total "
                         "DESC)"_s,
                         u"REFRESH MATERIALIZED VIEW \"shop\".\"sums\""_s,
                         u"COMMENT ON MATERIALIZED VIEW \"shop\".\"sums\" IS 'Per customer'"_s}));
        QVERIFY(
            std::ranges::none_of(plan->steps, [](const owl::DdlStep &s) { return s.destructive; }));

        // A new query drops and creates it again, with its indexes.
        change.after = view;
        change.after.query = u"SELECT customer_id, count(*) AS total FROM orders GROUP BY 1"_s;
        plan = m_dialect.viewChanges(change);
        QVERIFY(plan);
        QCOMPARE(sql(plan).size(), 3);
        QCOMPARE(sql(plan).at(0), u"DROP MATERIALIZED VIEW \"shop\".\"totals\""_s);
        QVERIFY(plan->steps.at(0).destructive);
        QVERIFY(sql(plan).at(1).startsWith(u"CREATE MATERIALIZED VIEW"_s));
        QVERIFY(sql(plan).at(2).startsWith(u"CREATE UNIQUE INDEX"_s));

        // Invalid indexes: no name, no columns, a name twice.
        change.after = view;
        change.after.indexes.first().name.clear();
        QVERIFY(!m_dialect.viewChanges(change));
        change.after = view;
        change.after.indexes.first().columns.clear();
        QVERIFY(!m_dialect.viewChanges(change));
        change.after = view;
        change.after.indexes << view.indexes.first();
        QVERIFY(!m_dialect.viewChanges(change));
    }

    void refreshMaterializedView()
    {
        const owl::ObjectPath matview
            = owl::ObjectPath{}
                  .child({.kind = owl::kind::Database, .name = u"app"_s, .oid = {}})
                  .child({.kind = owl::kind::Schema, .name = u"shop"_s, .oid = {}})
                  .child(
                      {.kind = owl::kind::Group, .name = owl::group::MaterializedViews, .oid = {}})
                  .child({.kind = owl::kind::MaterializedView, .name = u"totals"_s, .oid = {}});
        owl::Result<owl::DdlPlan> plan = m_dialect.refreshMaterializedView(matview, false);
        QVERIFY(plan);
        QCOMPARE(sql(plan), QStringList{u"REFRESH MATERIALIZED VIEW \"shop\".\"totals\""_s});
        QCOMPARE(sql(m_dialect.refreshMaterializedView(matview, true)),
                 QStringList{u"REFRESH MATERIALIZED VIEW CONCURRENTLY \"shop\".\"totals\""_s});
        QVERIFY(!m_dialect.refreshMaterializedView(matview.parent(), false));
    }

    void dropObject()
    {
        const owl::ObjectPath schema
            = owl::ObjectPath{}
                  .child({.kind = owl::kind::Database, .name = u"app"_s, .oid = {}})
                  .child({.kind = owl::kind::Schema, .name = u"shop"_s, .oid = {}});
        const owl::ObjectPath view
            = schema.child({.kind = owl::kind::Group, .name = owl::group::Views, .oid = {}})
                  .child({.kind = owl::kind::View, .name = u"recent"_s, .oid = {}});
        owl::Result<owl::DdlPlan> plan = m_dialect.dropObject(view, false);
        QVERIFY(plan);
        QCOMPARE(sql(plan), QStringList{u"DROP VIEW \"shop\".\"recent\""_s});
        QVERIFY(plan->steps.first().destructive);
        plan = m_dialect.dropObject(view, true);
        QCOMPARE(sql(plan), QStringList{u"DROP VIEW \"shop\".\"recent\" CASCADE"_s});
        const owl::ObjectPath matview
            = schema
                  .child(
                      {.kind = owl::kind::Group, .name = owl::group::MaterializedViews, .oid = {}})
                  .child({.kind = owl::kind::MaterializedView, .name = u"totals"_s, .oid = {}});
        QCOMPARE(sql(m_dialect.dropObject(matview, false)),
                 QStringList{u"DROP MATERIALIZED VIEW \"shop\".\"totals\""_s});
        QVERIFY(!m_dialect.dropObject(schema, false));
        // A trigger is dropped on its table.
        const owl::ObjectPath trigger
            = schema.child({.kind = owl::kind::Group, .name = owl::group::Tables, .oid = {}})
                  .child({.kind = owl::kind::Table, .name = u"orders"_s, .oid = {}})
                  .child({.kind = owl::kind::Group, .name = owl::group::Triggers, .oid = {}})
                  .child({.kind = owl::kind::Trigger, .name = u"audit"_s, .oid = u"42"_s});
        plan = m_dialect.dropObject(trigger, false);
        QCOMPARE(sql(plan), QStringList{u"DROP TRIGGER \"audit\" ON \"shop\".\"orders\""_s});
        QVERIFY(plan->steps.first().destructive);
    }

    // Triggers (decision 259): created with every clause; renamed, enabled and commented in
    // place; any other change dropped and created again in one transaction, not destructive.
    void triggerChanges()
    {
        const owl::ObjectEditFeatures f = m_dialect.objectEditFeatures();
        QVERIFY(f.triggers && f.triggerFunction && f.triggerEvents && f.triggerTruncate);
        QVERIFY(f.triggerStatements && f.triggerWhen && f.triggerColumns && f.triggerEnable);
        QVERIFY(f.triggerTransitionTables && f.triggerComments && f.triggerRename);
        QVERIFY(f.triggerInsteadOf);
        QVERIFY(!f.triggerOrder && !f.triggerDefiner && !f.events);
        owl::TriggerDef t;
        t.schema = u"shop"_s;
        t.table = u"orders"_s;
        t.name = u"Audit"_s;
        t.timing = u"BEFORE"_s;
        t.events = {u"INSERT"_s, u"UPDATE"_s};
        t.updateColumns = {u"total"_s, u"status"_s};
        t.when = u"new.total > 0"_s;
        t.function = u"shop.audit_row"_s;
        t.functionArguments = {u"orders"_s, u"it's"_s};
        t.enabled = u"REPLICA"_s;
        t.comment = u"Keeps a log"_s;
        owl::TriggerChange change;
        change.before.schema = u"shop"_s;
        change.after = t;
        owl::Result<owl::DdlPlan> plan = m_dialect.triggerChanges(change);
        QVERIFY2(plan, qPrintable(plan ? QString() : plan.error().message));
        QVERIFY(plan->transactional);
        QCOMPARE(sql(plan),
                 (QStringList{u"CREATE TRIGGER \"Audit\" BEFORE INSERT OR UPDATE OF \"total\", "
                              "\"status\" ON \"shop\".\"orders\"\nFOR EACH ROW\n"
                              "WHEN (new.total > 0)\n"
                              "EXECUTE FUNCTION shop.audit_row('orders', 'it''s')"_s,
                              u"ALTER TABLE \"shop\".\"orders\" ENABLE REPLICA TRIGGER \"Audit\""_s,
                              u"COMMENT ON TRIGGER \"Audit\" ON \"shop\".\"orders\" IS "
                              "'Keeps a log'"_s}));

        // A statement trigger with transition tables, enabled as created.
        owl::TriggerDef statement = t;
        statement.timing = u"AFTER"_s;
        statement.events = {u"DELETE"_s};
        statement.updateColumns.clear();
        statement.when.clear();
        statement.forEachRow = false;
        statement.oldTable = u"gone"_s;
        statement.functionArguments.clear();
        statement.enabled = u"ORIGIN"_s;
        statement.comment.clear();
        change.after = statement;
        QCOMPARE(sql(m_dialect.triggerChanges(change)),
                 QStringList{u"CREATE TRIGGER \"Audit\" AFTER DELETE ON \"shop\".\"orders\"\n"
                             "REFERENCING OLD TABLE AS \"gone\"\nFOR EACH STATEMENT\n"
                             "EXECUTE FUNCTION shop.audit_row()"_s});

        // In place: rename, enable, comment.
        change.before = t;
        change.after = t;
        change.after.name = u"audit_orders"_s;
        change.after.enabled = u"DISABLED"_s;
        change.after.comment.clear();
        plan = m_dialect.triggerChanges(change);
        QCOMPARE(sql(plan),
                 (QStringList{u"ALTER TRIGGER \"Audit\" ON \"shop\".\"orders\" RENAME TO "
                              "\"audit_orders\""_s,
                              u"ALTER TABLE \"shop\".\"orders\" DISABLE TRIGGER \"audit_orders\""_s,
                              u"COMMENT ON TRIGGER \"audit_orders\" ON \"shop\".\"orders\" IS "
                              "NULL"_s}));
        QVERIFY(std::ranges::none_of(plan->steps, &owl::DdlStep::destructive));

        // Anything else: dropped and created again, its state and comment restated.
        change.after = t;
        change.after.timing = u"AFTER"_s;
        plan = m_dialect.triggerChanges(change);
        QVERIFY(plan);
        QCOMPARE(plan->steps.size(), 4);
        QCOMPARE(plan->steps.first().sql, u"DROP TRIGGER \"Audit\" ON \"shop\".\"orders\""_s);
        QVERIFY(plan->steps.at(1).sql.startsWith(u"CREATE TRIGGER \"Audit\" AFTER INSERT"_s));
        QVERIFY(plan->transactional);
        QVERIFY(std::ranges::none_of(plan->steps, &owl::DdlStep::destructive));
        QVERIFY(sql(m_dialect.triggerChanges({.before = t, .after = t})).isEmpty());

        // Constraint triggers: renamed, not redefined; none created here.
        owl::TriggerDef constraint = t;
        constraint.constraint = true;
        change.before = constraint;
        change.after = constraint;
        change.after.name = u"renamed"_s;
        QVERIFY(m_dialect.triggerChanges(change));
        change.after.when = u"true"_s;
        QVERIFY(!m_dialect.triggerChanges(change));

        // The shared checks.
        const auto refused = [&](const std::function<void(owl::TriggerDef &)> &edit) {
            owl::TriggerChange c;
            c.before.schema = u"shop"_s;
            c.after = t;
            edit(c.after);
            return !m_dialect.triggerChanges(c);
        };
        QVERIFY(refused([](owl::TriggerDef &d) { d.name.clear(); }));
        QVERIFY(refused([](owl::TriggerDef &d) { d.table.clear(); }));
        QVERIFY(refused([](owl::TriggerDef &d) { d.timing = u"DURING"_s; }));
        QVERIFY(refused([](owl::TriggerDef &d) { d.events.clear(); }));
        QVERIFY(refused([](owl::TriggerDef &d) { d.events = {u"SELECT"_s}; }));
        QVERIFY(refused([](owl::TriggerDef &d) { d.events = {u"INSERT"_s}; })); // UPDATE OF
        QVERIFY(refused([](owl::TriggerDef &d) { d.function.clear(); }));
        QVERIFY(refused([](owl::TriggerDef &d) {
            d.timing = u"INSTEAD OF"_s;
            d.forEachRow = false;
        }));
        QVERIFY(refused([](owl::TriggerDef &d) { d.newTable = u"n"_s; })); // BEFORE
        QVERIFY(refused([](owl::TriggerDef &d) { d.enabled = u"SOMETIMES"_s; }));
        QVERIFY(refused([](owl::TriggerDef &d) { d.order = u"FOLLOWS"_s; }));
        QVERIFY(!m_dialect.eventChanges({.before = {}, .after = {}}));
    }

    // Sequences (decision 261): created with what isn't the default, changed by one ALTER
    // SEQUENCE (AS first), renamed and commented after it, in one transaction; restarted;
    // dropped; the checks.
    void sequenceChanges()
    {
        const owl::ObjectEditFeatures f = m_dialect.objectEditFeatures();
        QVERIFY(f.sequences && f.sequenceTypes && f.sequenceOwner);
        owl::SequenceDef q;
        q.schema = u"shop"_s;
        q.name = u"Order_no"_s;
        owl::SequenceChange change{.before = {}, .after = q};
        change.before.schema = u"shop"_s;
        owl::Result<owl::DdlPlan> plan = m_dialect.sequenceChanges(change);
        QVERIFY(plan && plan->transactional);
        QCOMPARE(sql(plan), QStringList{u"CREATE SEQUENCE \"shop\".\"Order_no\""_s});

        q.dataType = u"integer"_s;
        q.start = u"100"_s;
        q.increment = u"-2"_s;
        q.minimum = u"-1000"_s;
        q.maximum = u"+1000"_s;
        q.cache = u"20"_s;
        q.cycle = true;
        q.ownedByTable = u"orders"_s;
        q.ownedByColumn = u"no"_s;
        q.comment = u"Order's numbers"_s;
        change.after = q;
        QCOMPARE(
            sql(m_dialect.sequenceChanges(change)),
            (QStringList{u"CREATE SEQUENCE \"shop\".\"Order_no\"\nAS integer\n"
                         "INCREMENT BY -2\nMINVALUE -1000\nMAXVALUE 1000\nSTART WITH 100\n"
                         "CACHE 20\nCYCLE\nOWNED BY \"shop\".\"orders\".\"no\""_s,
                         u"COMMENT ON SEQUENCE \"shop\".\"Order_no\" IS 'Order''s numbers'"_s}));

        // Unchanged: nothing. Each option on its own, in one ALTER SEQUENCE.
        QVERIFY(sql(m_dialect.sequenceChanges({.before = q, .after = q})).isEmpty());
        change.before = q;
        change.after = q;
        change.after.maximum = u"01000"_s; // the same number
        QVERIFY(sql(m_dialect.sequenceChanges(change)).isEmpty());
        change.after.dataType = u"bigint"_s;
        change.after.minimum.clear();
        change.after.cycle = false;
        change.after.ownedByTable.clear();
        change.after.ownedByColumn.clear();
        QCOMPARE(sql(m_dialect.sequenceChanges(change)),
                 QStringList{u"ALTER SEQUENCE \"shop\".\"Order_no\"\nAS bigint\nNO MINVALUE\n"
                             "NO CYCLE\nOWNED BY NONE"_s});
        change.after = q;
        change.after.start.clear(); // kept: not written
        change.after.name = u"order_no"_s;
        change.after.comment.clear();
        QCOMPARE(sql(m_dialect.sequenceChanges(change)),
                 (QStringList{u"ALTER SEQUENCE \"shop\".\"Order_no\" RENAME TO \"order_no\""_s,
                              u"COMMENT ON SEQUENCE \"shop\".\"order_no\" IS NULL"_s}));

        // An identity column's sequence: options change, the owner doesn't.
        owl::SequenceDef identity = q;
        identity.identity = true;
        change.before = identity;
        change.after = identity;
        change.after.cache = u"1"_s;
        QCOMPARE(sql(m_dialect.sequenceChanges(change)),
                 QStringList{u"ALTER SEQUENCE \"shop\".\"Order_no\"\nCACHE 1"_s});
        change.after.ownedByTable = u"other"_s;
        QVERIFY(!m_dialect.sequenceChanges(change));

        // Restart and drop.
        const owl::ObjectPath path
            = owl::ObjectPath{}
                  .child({.kind = owl::kind::Database, .name = u"app"_s, .oid = {}})
                  .child({.kind = owl::kind::Schema, .name = u"shop"_s, .oid = {}})
                  .child({.kind = owl::kind::Group, .name = owl::group::Sequences, .oid = {}})
                  .child({.kind = owl::kind::Sequence, .name = u"Order_no"_s, .oid = u"7"_s});
        plan = m_dialect.restartSequence(path, u" 42 "_s);
        QCOMPARE(sql(plan), QStringList{u"ALTER SEQUENCE \"shop\".\"Order_no\" RESTART WITH 42"_s});
        QVERIFY(plan->steps.first().destructive);
        QCOMPARE(sql(m_dialect.restartSequence(path, {})),
                 QStringList{u"ALTER SEQUENCE \"shop\".\"Order_no\" RESTART"_s});
        QVERIFY(!m_dialect.restartSequence(path, u"4x"_s));
        QVERIFY(!m_dialect.restartSequence(path.parent(), u"1"_s));
        QCOMPARE(sql(m_dialect.dropObject(path, true)),
                 QStringList{u"DROP SEQUENCE \"shop\".\"Order_no\" CASCADE"_s});

        // The checks.
        const auto refused = [&](const std::function<void(owl::SequenceDef &)> &edit) {
            owl::SequenceChange c{.before = q, .after = q};
            edit(c.after);
            return !m_dialect.sequenceChanges(c);
        };
        QVERIFY(refused([](owl::SequenceDef &d) { d.name.clear(); }));
        QVERIFY(refused([](owl::SequenceDef &d) { d.schema = u"other"_s; }));
        QVERIFY(refused([](owl::SequenceDef &d) { d.dataType = u"numeric"_s; }));
        QVERIFY(refused([](owl::SequenceDef &d) { d.start = u"1.5"_s; }));
        QVERIFY(refused([](owl::SequenceDef &d) { d.increment = u"0"_s; }));
        QVERIFY(refused([](owl::SequenceDef &d) { d.increment.clear(); }));
        QVERIFY(refused([](owl::SequenceDef &d) { d.cache = u"0"_s; }));
        QVERIFY(refused([](owl::SequenceDef &d) { d.minimum = u"1000"_s; }));
        QVERIFY(refused([](owl::SequenceDef &d) { d.start = u"-1001"_s; }));
        QVERIFY(refused([](owl::SequenceDef &d) { d.start = u"99999999999999999999"_s; }));
        QVERIFY(refused([](owl::SequenceDef &d) { d.ownedByColumn.clear(); }));
        QVERIFY(!refused([](owl::SequenceDef &d) { d.start = u"-1000"_s; }));
    }

    // Types (decision 262): each variety created; enum values renamed and added in place; a
    // domain's default, NOT NULL and checks; a composite's attributes; a range dropped and
    // created again; renamed and commented; the checks.
    void typeChanges()
    {
        QVERIFY(m_dialect.objectEditFeatures().types);
        const auto member = [](const QString &name, const QString &origin = {}) {
            return owl::TypeMember{
                .name = name, .type = {}, .collation = {}, .expression = {}, .origin = origin};
        };
        owl::TypeDef e;
        e.schema = u"shop"_s;
        e.name = u"Mood"_s;
        e.values = {member(u"sad"_s), member(u"it's ok"_s)};
        e.comment = u"How it feels"_s;
        owl::TypeChange change{.before = {}, .after = e};
        owl::Result<owl::DdlPlan> plan = m_dialect.typeChanges(change);
        QVERIFY(plan && plan->transactional);
        QCOMPARE(sql(plan),
                 (QStringList{u"CREATE TYPE \"shop\".\"Mood\" AS ENUM ('sad', 'it''s ok')"_s,
                              u"COMMENT ON TYPE \"shop\".\"Mood\" IS 'How it feels'"_s}));

        // Read back, values carry their origin: one renamed, two added (first, and after it).
        e.values = {member(u"sad"_s, u"sad"_s), member(u"it's ok"_s, u"it's ok"_s)};
        change.before = e;
        change.after = e;
        QVERIFY(sql(m_dialect.typeChanges(change)).isEmpty());
        change.after.values = {member(u"awful"_s), member(u"unhappy"_s, u"sad"_s),
                               member(u"it's ok"_s, u"it's ok"_s), member(u"happy"_s)};
        change.after.name = u"mood"_s;
        QCOMPARE(sql(m_dialect.typeChanges(change)),
                 (QStringList{u"ALTER TYPE \"shop\".\"Mood\" RENAME VALUE 'sad' TO 'unhappy'"_s,
                              u"ALTER TYPE \"shop\".\"Mood\" ADD VALUE 'awful' BEFORE 'unhappy'"_s,
                              u"ALTER TYPE \"shop\".\"Mood\" ADD VALUE 'happy' AFTER 'it''s ok'"_s,
                              u"ALTER TYPE \"shop\".\"Mood\" RENAME TO \"mood\""_s}));
        // A value can't be removed or moved.
        change.after.values = {member(u"sad"_s, u"sad"_s)};
        QVERIFY(!m_dialect.typeChanges(change));
        change.after.values = {member(u"it's ok"_s, u"it's ok"_s), member(u"sad"_s, u"sad"_s)};
        QVERIFY(!m_dialect.typeChanges(change));
        change.after.values
            = {member(u"sad"_s, u"sad"_s), member(u"sad"_s), member(u"it's ok"_s, u"it's ok"_s)};
        QVERIFY(!m_dialect.typeChanges(change));

        // A domain: created with its collation, default, NOT NULL and checks.
        owl::TypeDef d;
        d.schema = u"shop"_s;
        d.name = u"code"_s;
        d.variety = u"domain"_s;
        d.baseType = u"varchar(8)"_s;
        d.collation = u"C"_s;
        d.defaultValue = u"'AA'::character varying"_s;
        d.notNull = true;
        owl::TypeMember upper = member(u"upper_only"_s);
        upper.expression = u"VALUE = upper(VALUE)"_s;
        owl::TypeMember unnamed = member({});
        unnamed.expression = u"length(VALUE) > 1"_s;
        d.checks = {upper, unnamed};
        QCOMPARE(sql(m_dialect.typeChanges({.before = {}, .after = d})),
                 QStringList{u"CREATE DOMAIN \"shop\".\"code\" AS varchar(8) COLLATE \"C\" "
                             "DEFAULT 'AA'::character varying NOT NULL\n"
                             "    CONSTRAINT \"upper_only\" CHECK (VALUE = upper(VALUE))\n"
                             "    CHECK (length(VALUE) > 1)"_s});
        // Changed: the default dropped, NOT NULL off, a check renamed, one changed (dropped
        // and added), one dropped, one added; the comment.
        upper.origin = upper.name;
        owl::TypeMember longer = member(u"code_check"_s, u"code_check"_s);
        longer.expression = u"length(VALUE) > 1"_s;
        owl::TypeMember gone = member(u"no_x"_s, u"no_x"_s);
        gone.expression = u"VALUE <> 'X'"_s;
        d.checks = {longer, gone, upper};
        change = {.before = d, .after = d};
        change.after.defaultValue.clear();
        change.after.notNull = false;
        owl::TypeMember renamed = upper;
        renamed.name = u"uppercase"_s;
        owl::TypeMember changedCheck = longer;
        changedCheck.expression = u"length(VALUE) > 2"_s;
        owl::TypeMember added = member(u"no_y"_s);
        added.expression = u"VALUE <> 'Y'"_s;
        change.after.checks = {changedCheck, renamed, added};
        change.after.comment = u"Codes"_s;
        QCOMPARE(sql(m_dialect.typeChanges(change)),
                 (QStringList{u"ALTER DOMAIN \"shop\".\"code\" DROP DEFAULT"_s,
                              u"ALTER DOMAIN \"shop\".\"code\" DROP NOT NULL"_s,
                              u"ALTER DOMAIN \"shop\".\"code\" DROP CONSTRAINT \"code_check\""_s,
                              u"ALTER DOMAIN \"shop\".\"code\" DROP CONSTRAINT \"no_x\""_s,
                              u"ALTER DOMAIN \"shop\".\"code\" RENAME CONSTRAINT \"upper_only\" TO "
                              "\"uppercase\""_s,
                              u"ALTER DOMAIN \"shop\".\"code\" ADD CONSTRAINT \"code_check\" CHECK "
                              "(length(VALUE) > 2)"_s,
                              u"ALTER DOMAIN \"shop\".\"code\" ADD CONSTRAINT \"no_y\" CHECK "
                              "(VALUE <> 'Y')"_s,
                              u"COMMENT ON DOMAIN \"shop\".\"code\" IS 'Codes'"_s}));
        change.after = d;
        change.after.defaultValue = u"'BB'"_s;
        change.after.notNull = false;
        QCOMPARE(sql(m_dialect.typeChanges(change)),
                 (QStringList{u"ALTER DOMAIN \"shop\".\"code\" SET DEFAULT 'BB'"_s,
                              u"ALTER DOMAIN \"shop\".\"code\" DROP NOT NULL"_s}));
        change.after = d;
        change.after.baseType = u"text"_s; // can't change
        QVERIFY(!m_dialect.typeChanges(change));
        change.after = d;
        change.after.collation.clear();
        QVERIFY(!m_dialect.typeChanges(change));

        // A composite type: attributes dropped (destructive), renamed, retyped, added.
        owl::TypeDef c;
        c.schema = u"shop"_s;
        c.name = u"address"_s;
        c.variety = u"composite"_s;
        const auto attribute
            = [&member](const QString &name, const QString &type, const QString &origin = {}) {
                  owl::TypeMember m = member(name, origin);
                  m.type = type;
                  return m;
              };
        owl::TypeMember city = attribute(u"city"_s, u"text"_s);
        city.collation = u"en_US.utf8"_s;
        c.attributes = {attribute(u"street"_s, u"text"_s), city};
        QCOMPARE(sql(m_dialect.typeChanges({.before = {}, .after = c})),
                 QStringList{u"CREATE TYPE \"shop\".\"address\" AS (\n    \"street\" text,\n"
                             "    \"city\" text COLLATE \"en_US.utf8\"\n)"_s});
        c.attributes = {attribute(u"street"_s, u"text"_s, u"street"_s),
                        attribute(u"zip"_s, u"integer"_s, u"zip"_s),
                        attribute(u"city"_s, u"text"_s, u"city"_s)};
        change = {.before = c, .after = c};
        change.after.attributes = {attribute(u"line1"_s, u"text"_s, u"street"_s),
                                   attribute(u"city"_s, u"varchar(80)"_s, u"city"_s),
                                   attribute(u"country"_s, u"char(2)"_s)};
        plan = m_dialect.typeChanges(change);
        QCOMPARE(
            sql(plan),
            (QStringList{u"ALTER TYPE \"shop\".\"address\" DROP ATTRIBUTE \"zip\""_s,
                         u"ALTER TYPE \"shop\".\"address\" RENAME ATTRIBUTE \"street\" TO "
                         "\"line1\""_s,
                         u"ALTER TYPE \"shop\".\"address\" ALTER ATTRIBUTE \"city\" SET DATA "
                         "TYPE varchar(80)"_s,
                         u"ALTER TYPE \"shop\".\"address\" ADD ATTRIBUTE \"country\" char(2)"_s}));
        QVERIFY(plan->steps.first().destructive);
        QVERIFY(!plan->steps.at(1).destructive);
        // New attributes go last; existing ones keep their order.
        change.after.attributes = {attribute(u"country"_s, u"char(2)"_s),
                                   attribute(u"street"_s, u"text"_s, u"street"_s)};
        QVERIFY(!m_dialect.typeChanges(change));
        change.after.attributes = {attribute(u"city"_s, u"text"_s, u"city"_s),
                                   attribute(u"street"_s, u"text"_s, u"street"_s)};
        QVERIFY(!m_dialect.typeChanges(change));
        change.after.attributes = {attribute(u"street"_s, {}, u"street"_s)};
        QVERIFY(!m_dialect.typeChanges(change));

        // A range: created with what isn't the default; any change drops and creates it, under
        // its new name, comment and all.
        owl::TypeDef r;
        r.schema = u"shop"_s;
        r.name = u"price_range"_s;
        r.variety = u"range"_s;
        r.subtype = u"numeric"_s;
        r.comment = u"Prices"_s;
        QCOMPARE(sql(m_dialect.typeChanges({.before = {}, .after = r})),
                 (QStringList{u"CREATE TYPE \"shop\".\"price_range\" AS RANGE (SUBTYPE = "
                              "numeric)"_s,
                              u"COMMENT ON TYPE \"shop\".\"price_range\" IS 'Prices'"_s}));
        change = {.before = r, .after = r};
        change.after.name = u"prices"_s;
        QCOMPARE(sql(m_dialect.typeChanges(change)),
                 QStringList{u"ALTER TYPE \"shop\".\"price_range\" RENAME TO \"prices\""_s});
        change.after.subtypeDiff = u"pg_catalog.numeric_sub"_s;
        change.after.subtypeOpClass = u"numeric_ops"_s;
        plan = m_dialect.typeChanges(change);
        QCOMPARE(sql(plan),
                 (QStringList{u"DROP TYPE \"shop\".\"price_range\""_s,
                              u"CREATE TYPE \"shop\".\"prices\" AS RANGE (SUBTYPE = numeric, "
                              "SUBTYPE_OPCLASS = numeric_ops, SUBTYPE_DIFF = "
                              "pg_catalog.numeric_sub)"_s,
                              u"COMMENT ON TYPE \"shop\".\"prices\" IS 'Prices'"_s}));
        QVERIFY(plan->steps.first().destructive);

        // Dropped as a type, domains too.
        const owl::ObjectPath path
            = owl::ObjectPath{}
                  .child({.kind = owl::kind::Database, .name = u"app"_s, .oid = {}})
                  .child({.kind = owl::kind::Schema, .name = u"shop"_s, .oid = {}})
                  .child({.kind = owl::kind::Group, .name = owl::group::Types, .oid = {}})
                  .child({.kind = owl::kind::Type, .name = u"code"_s, .oid = u"9"_s});
        QCOMPARE(sql(m_dialect.dropObject(path, false)),
                 QStringList{u"DROP TYPE \"shop\".\"code\""_s});

        // The checks.
        const auto refused
            = [&](const owl::TypeDef &before, const std::function<void(owl::TypeDef &)> &edit) {
                  owl::TypeChange t{.before = before, .after = before};
                  edit(t.after);
                  return !m_dialect.typeChanges(t);
              };
        QVERIFY(refused(e, [](owl::TypeDef &t) { t.name.clear(); }));
        QVERIFY(refused(e, [](owl::TypeDef &t) { t.schema = u"other"_s; }));
        QVERIFY(refused(e, [](owl::TypeDef &t) { t.variety = u"domain"_s; }));
        QVERIFY(refused(e, [](owl::TypeDef &t) { t.values.last().name.clear(); }));
        QVERIFY(refused(d, [](owl::TypeDef &t) { t.checks.first().expression.clear(); }));
        QVERIFY(refused(d, [](owl::TypeDef &t) { t.checks.last().name = u"no_x"_s; }));
        QVERIFY(refused(r, [](owl::TypeDef &t) { t.subtype.clear(); }));
        QVERIFY(!refused(c, [](owl::TypeDef &t) { t.attributes.clear(); }));
    }

    // Extensions (decision 263): created with a schema, version and CASCADE; updated, moved and
    // commented in one transaction; dropped with their objects; never renamed.
    void extensionChanges()
    {
        QVERIFY(m_dialect.objectEditFeatures().extensions);
        owl::ExtensionDef e;
        e.name = u"hstore"_s;
        owl::ExtensionChange change{.before = {}, .after = e};
        owl::Result<owl::DdlPlan> plan = m_dialect.extensionChanges(change);
        QVERIFY(plan && plan->transactional);
        QCOMPARE(sql(plan), QStringList{u"CREATE EXTENSION \"hstore\""_s});
        change.after.schema = u"Shop"_s;
        change.after.version = u"1.4"_s;
        change.after.cascade = true;
        change.after.comment = u"Key-value pairs"_s;
        QCOMPARE(sql(m_dialect.extensionChanges(change)),
                 (QStringList{u"CREATE EXTENSION \"hstore\" SCHEMA \"Shop\" VERSION '1.4' "
                              "CASCADE"_s,
                              u"COMMENT ON EXTENSION \"hstore\" IS 'Key-value pairs'"_s}));
        change.after.name.clear();
        QVERIFY(!m_dialect.extensionChanges(change));

        // As read: an update it has a path to, a move, a comment.
        e.schema = u"public"_s;
        e.version = u"1.4"_s;
        e.relocatable = true;
        e.updates = {u"1.8"_s, u"1.5"_s};
        e.oid = u"16400"_s;
        change = {.before = e, .after = e};
        QVERIFY(sql(m_dialect.extensionChanges(change)).isEmpty());
        change.after.version = u"1.8"_s;
        change.after.schema = u"shop"_s;
        change.after.comment = u"it's data"_s;
        QCOMPARE(sql(m_dialect.extensionChanges(change)),
                 (QStringList{u"ALTER EXTENSION \"hstore\" UPDATE TO '1.8'"_s,
                              u"ALTER EXTENSION \"hstore\" SET SCHEMA \"shop\""_s,
                              u"COMMENT ON EXTENSION \"hstore\" IS 'it''s data'"_s}));
        // A comment taken away.
        change.after = e;
        change.before.comment = u"Old"_s;
        QCOMPARE(sql(m_dialect.extensionChanges(change)),
                 QStringList{u"COMMENT ON EXTENSION \"hstore\" IS NULL"_s});

        // Refused: a rename, a version without an update path, a move when not relocatable, no
        // schema.
        const auto refused = [&](const std::function<void(owl::ExtensionDef &)> &edit) {
            owl::ExtensionChange c{.before = e, .after = e};
            edit(c.after);
            return !m_dialect.extensionChanges(c);
        };
        QVERIFY(refused([](owl::ExtensionDef &x) { x.name = u"hstore2"_s; }));
        QVERIFY(refused([](owl::ExtensionDef &x) { x.version = u"1.3"_s; }));
        QVERIFY(refused([](owl::ExtensionDef &x) { x.schema.clear(); }));
        owl::ExtensionDef fixed = e;
        fixed.relocatable = false;
        owl::ExtensionChange move{.before = fixed, .after = fixed};
        move.after.schema = u"shop"_s;
        QVERIFY(!m_dialect.extensionChanges(move));

        // Dropped, with CASCADE where asked; the database's, so not qualified.
        const owl::ObjectPath path
            = owl::ObjectPath{}
                  .child({.kind = owl::kind::Database, .name = u"app"_s, .oid = {}})
                  .child({.kind = owl::kind::Group, .name = owl::group::Extensions, .oid = {}})
                  .child({.kind = owl::kind::Extension, .name = u"hstore"_s, .oid = u"16400"_s});
        plan = m_dialect.dropObject(path, false);
        QCOMPARE(sql(plan), QStringList{u"DROP EXTENSION \"hstore\""_s});
        QVERIFY(plan->steps.first().destructive);
        QCOMPARE(sql(m_dialect.dropObject(path, true)),
                 QStringList{u"DROP EXTENSION \"hstore\" CASCADE"_s});
    }

    // The verifier PostgreSQL stores, as Python's hashlib.pbkdf2_hmac() and hmac compute it
    // (RFC 7677) for a fixed salt; a non-ASCII password SASLprep'd first.
    void scramVerifier()
    {
        const QByteArray salt = QByteArray::fromHex("000102030405060708090a0b0c0d0e0f");
        QCOMPARE(owl::postgres::scramSha256Verifier(u"pencil"_s, salt),
                 u"SCRAM-SHA-256$4096:AAECAwQFBgcICQoLDA0ODw==$"
                 "zHCdol2044/ZyWzPLi7oxApCkamKw9Z+E4U/QApd/5Y=:"
                 "dd5peBOitVnLNFu7VmwP+HiDaaw4OUCv396eVCWhYiE="_s);
        QCOMPARE(owl::postgres::scramSha256Verifier(u"pencil"_s, salt, 10),
                 u"SCRAM-SHA-256$10:AAECAwQFBgcICQoLDA0ODw==$"
                 "oe7BQAbAK7cGz6H2Zrrfe6IZO8Uyxul7MemopQsovko=:"
                 "5XhTygLtlc++bluuOsKoAHvMsNej4caUE84BYGNdkY8="_s);
        // A no-break space is a space, a soft hyphen goes, NFKC makes Ⅸ "IX": "pä ss IX".
        QCOMPARE(owl::postgres::scramSha256Verifier(u"pä\u00A0ss\u00AD \u2168"_s, salt),
                 u"SCRAM-SHA-256$4096:AAECAwQFBgcICQoLDA0ODw==$"
                 "hLmuXEJTbJaodTGNijzRomYyVBHOpuAxVcENPBpJByU=:"
                 "yyCey1kFxTFgFoJ88ElfBPuVH6GSk6hQy6lAw9n+CmM="_s);
        // A random salt each time.
        const QString a = owl::postgres::scramSha256Verifier(u"pencil"_s);
        QVERIFY(a.startsWith(u"SCRAM-SHA-256$4096:"_s));
        QVERIFY(a != owl::postgres::scramSha256Verifier(u"pencil"_s));
    }

    void roleChanges()
    {
        QVERIFY(m_dialect.objectEditFeatures().roles);
        // A new role: only what isn't CREATE ROLE's default; the password hashed, shown masked.
        owl::RoleDef r;
        r.name = u"App"_s;
        owl::RoleChange change{.before = {}, .after = r};
        owl::Result<owl::DdlPlan> plan = m_dialect.roleChanges(change);
        QVERIFY(plan && plan->transactional);
        QCOMPARE(sql(plan), QStringList{u"CREATE ROLE \"App\""_s});
        change.after.canLogin = true;
        change.after.createDb = true;
        change.after.inherit = false;
        change.after.connectionLimit = 5;
        change.after.validUntil = u"2030-01-01"_s;
        change.after.password = u"s3cret"_s;
        change.after.comment = u"The app's"_s;
        change.after.memberOf = {{.role = u"readers"_s, .admin = false}};
        change.after.members = {{.role = u"alice"_s, .admin = true}};
        plan = m_dialect.roleChanges(change);
        QVERIFY(plan);
        QCOMPARE(plan->steps.size(), 4);
        const owl::DdlStep &create = plan->steps.first();
        QCOMPARE(
            create.display,
            u"CREATE ROLE \"App\" WITH LOGIN CREATEDB NOINHERIT CONNECTION LIMIT 5 VALID UNTIL "
            "'2030-01-01' PASSWORD '•••'"_s);
        QCOMPARE(create.shown(), create.display);
        QVERIFY(create.sql.startsWith(u"CREATE ROLE \"App\" WITH LOGIN CREATEDB NOINHERIT "
                                      "CONNECTION LIMIT 5 VALID UNTIL '2030-01-01' PASSWORD "
                                      "'SCRAM-SHA-256$4096:"_s));
        QVERIFY(!create.sql.contains(u"s3cret"_s));
        QCOMPARE(sql(plan).mid(1),
                 (QStringList{u"COMMENT ON ROLE \"App\" IS 'The app''s'"_s,
                              u"GRANT \"readers\" TO \"App\""_s,
                              u"GRANT \"App\" TO \"alice\" WITH ADMIN OPTION"_s}));
        QVERIFY(plan->steps.at(1).display.isEmpty());

        // As read: nothing changed; then each attribute and membership change.
        r.canLogin = true;
        r.validUntil = u"2030-01-01 00:00:00+00"_s;
        r.memberOf
            = {{.role = u"readers"_s, .admin = false}, {.role = u"writers"_s, .admin = true}};
        r.members = {{.role = u"alice"_s, .admin = true}};
        r.oid = u"16500"_s;
        change = {.before = r, .after = r};
        QVERIFY(sql(m_dialect.roleChanges(change)).isEmpty());
        change.after.name = u"app"_s;
        change.after.canLogin = false;
        change.after.superuser = true;
        change.after.connectionLimit = 10;
        change.after.validUntil.clear();
        change.after.memberOf
            = {{.role = u"readers"_s, .admin = true}, {.role = u"auditors"_s, .admin = false}};
        change.after.members
            = {{.role = u"alice"_s, .admin = false}, {.role = u"bob"_s, .admin = false}};
        QCOMPARE(
            sql(m_dialect.roleChanges(change)),
            (QStringList{u"ALTER ROLE \"App\" RENAME TO \"app\""_s,
                         u"ALTER ROLE \"app\" WITH NOLOGIN SUPERUSER CONNECTION LIMIT 10 VALID "
                         "UNTIL 'infinity'"_s,
                         u"REVOKE \"writers\" FROM \"app\""_s,
                         u"REVOKE ADMIN OPTION FOR \"app\" FROM \"alice\""_s,
                         u"GRANT \"readers\" TO \"app\" WITH ADMIN OPTION"_s,
                         u"GRANT \"auditors\" TO \"app\""_s, u"GRANT \"app\" TO \"bob\""_s}));
        // Only a new password: masked in what shows.
        change = {.before = r, .after = r};
        change.after.password = u"other"_s;
        plan = m_dialect.roleChanges(change);
        QVERIFY(plan);
        QCOMPARE(plan->steps.size(), 1);
        QCOMPARE(plan->steps.first().shown(), u"ALTER ROLE \"App\" WITH PASSWORD '•••'"_s);

        // Refused: no name, a limit under -1, a member of itself, a role twice, no role picked.
        const auto refused = [&](const std::function<void(owl::RoleDef &)> &edit) {
            owl::RoleChange c{.before = r, .after = r};
            edit(c.after);
            return !m_dialect.roleChanges(c);
        };
        QVERIFY(refused([](owl::RoleDef &x) { x.name = u" "_s; }));
        QVERIFY(refused([](owl::RoleDef &x) { x.connectionLimit = -2; }));
        QVERIFY(
            refused([](owl::RoleDef &x) { x.memberOf << owl::RoleMembership{.role = u"App"_s}; }));
        QVERIFY(
            refused([](owl::RoleDef &x) { x.members << owl::RoleMembership{.role = u"alice"_s}; }));
        QVERIFY(refused([](owl::RoleDef &x) { x.members << owl::RoleMembership{.role = {}}; }));
    }

    void privilegeChanges()
    {
        using owl::DefaultPrivilege;
        using owl::PrivilegeGrant;
        using owl::PrivilegeObject;
        const PrivilegeObject db{
            .kind = u"database"_s, .schema = {}, .name = u"shop"_s, .arguments = {}};
        const PrivilegeObject schema{
            .kind = u"schema"_s, .schema = {}, .name = u"sales"_s, .arguments = {}};
        const PrivilegeObject table{
            .kind = u"table"_s, .schema = u"sales"_s, .name = u"Orders"_s, .arguments = {}};
        const PrivilegeObject seq{.kind = u"sequence"_s,
                                  .schema = u"sales"_s,
                                  .name = u"orders_id_seq"_s,
                                  .arguments = {}};
        const PrivilegeObject fn{.kind = u"function"_s,
                                 .schema = u"sales"_s,
                                 .name = u"total"_s,
                                 .arguments = u"o integer, currency text"_s};
        const PrivilegeObject proc{
            .kind = u"procedure"_s, .schema = u"sales"_s, .name = u"close"_s, .arguments = {}};
        const auto grant = [](const PrivilegeObject &o, const QString &p, bool option = false) {
            return PrivilegeGrant{.object = o, .privilege = p, .grantOption = option};
        };
        const auto byDefault = [](const QString &owner, const QString &in, const QString &objects,
                                  const QString &p, bool option = false) {
            return DefaultPrivilege{.owner = owner,
                                    .schema = in,
                                    .objects = objects,
                                    .privilege = p,
                                    .grantOption = option};
        };

        // A new role with privileges: granted after CREATE ROLE, in GRANT's order, those with
        // the grant option apart.
        owl::RoleDef r = roleNamed(u"app"_s);
        r.privileges = {grant(db, u"CONNECT"_s),   grant(schema, u"USAGE"_s),
                        grant(table, u"UPDATE"_s), grant(table, u"SELECT"_s, true),
                        grant(table, u"INSERT"_s), grant(seq, u"USAGE"_s),
                        grant(fn, u"EXECUTE"_s),   grant(proc, u"EXECUTE"_s)};
        r.defaultPrivileges = {byDefault(u"owner"_s, u"sales"_s, u"tables"_s, u"SELECT"_s),
                               byDefault(u"owner"_s, {}, u"schemas"_s, u"USAGE"_s, true)};
        owl::Result<owl::DdlPlan> plan = m_dialect.roleChanges({.before = {}, .after = r});
        QVERIFY2(plan, qPrintable(plan ? QString() : plan.error().toString()));
        QVERIFY(plan->transactional);
        QCOMPARE(
            sql(plan),
            (QStringList{
                u"CREATE ROLE \"app\""_s, u"GRANT CONNECT ON DATABASE \"shop\" TO \"app\""_s,
                u"GRANT USAGE ON SCHEMA \"sales\" TO \"app\""_s,
                u"GRANT INSERT, UPDATE ON TABLE \"sales\".\"Orders\" TO \"app\""_s,
                u"GRANT SELECT ON TABLE \"sales\".\"Orders\" TO \"app\" WITH GRANT OPTION"_s,
                u"GRANT USAGE ON SEQUENCE \"sales\".\"orders_id_seq\" TO \"app\""_s,
                u"GRANT EXECUTE ON FUNCTION \"sales\".\"total\"(o integer, currency text) TO "
                "\"app\""_s,
                u"GRANT EXECUTE ON PROCEDURE \"sales\".\"close\"() TO \"app\""_s,
                u"ALTER DEFAULT PRIVILEGES FOR ROLE \"owner\" IN SCHEMA \"sales\" GRANT SELECT "
                "ON TABLES TO \"app\""_s,
                u"ALTER DEFAULT PRIVILEGES FOR ROLE \"owner\" GRANT USAGE ON SCHEMAS TO \"app\" "
                "WITH GRANT OPTION"_s}));

        // As read: nothing to do. Then revoked, the grant option taken and given, added; on a
        // renamed role, under its new name.
        r.oid = u"16600"_s;
        owl::RoleChange change{.before = r, .after = r};
        QVERIFY(sql(m_dialect.roleChanges(change)).isEmpty());
        change.after.name = u"web"_s;
        change.after.privileges
            = {grant(db, u"CONNECT"_s), grant(db, u"TEMPORARY"_s), grant(table, u"SELECT"_s),
               grant(table, u"INSERT"_s, true), grant(fn, u"EXECUTE"_s)};
        change.after.defaultPrivileges
            = {byDefault(u"owner"_s, u"sales"_s, u"tables"_s, u"SELECT"_s),
               byDefault(u"owner"_s, u"sales"_s, u"tables"_s, u"DELETE"_s),
               byDefault(u"owner"_s, {}, u"schemas"_s, u"USAGE"_s)};
        QCOMPARE(
            sql(m_dialect.roleChanges(change)),
            (QStringList{
                u"ALTER ROLE \"app\" RENAME TO \"web\""_s,
                u"REVOKE USAGE ON SCHEMA \"sales\" FROM \"web\""_s,
                u"REVOKE UPDATE ON TABLE \"sales\".\"Orders\" FROM \"web\""_s,
                u"REVOKE GRANT OPTION FOR SELECT ON TABLE \"sales\".\"Orders\" FROM \"web\""_s,
                u"REVOKE USAGE ON SEQUENCE \"sales\".\"orders_id_seq\" FROM \"web\""_s,
                u"REVOKE EXECUTE ON PROCEDURE \"sales\".\"close\"() FROM \"web\""_s,
                u"ALTER DEFAULT PRIVILEGES FOR ROLE \"owner\" REVOKE GRANT OPTION FOR USAGE ON "
                "SCHEMAS FROM \"web\""_s,
                u"GRANT TEMPORARY ON DATABASE \"shop\" TO \"web\""_s,
                u"GRANT INSERT ON TABLE \"sales\".\"Orders\" TO \"web\" WITH GRANT OPTION"_s,
                u"ALTER DEFAULT PRIVILEGES FOR ROLE \"owner\" IN SCHEMA \"sales\" GRANT DELETE "
                "ON TABLES TO \"web\""_s}));

        // Refused: a privilege the kind doesn't take, an object without a schema, a default
        // privilege without its owner, for the role itself, on schemas in one schema, or one
        // the kind doesn't take.
        const auto refused = [&](const std::function<void(owl::RoleDef &)> &edit) {
            owl::RoleChange c{.before = r, .after = r};
            edit(c.after);
            return !m_dialect.roleChanges(c);
        };
        QVERIFY(refused([&](owl::RoleDef &x) { x.privileges << grant(seq, u"EXECUTE"_s); }));
        QVERIFY(refused([&](owl::RoleDef &x) { x.privileges << grant(db, u"SELECT"_s); }));
        QVERIFY(refused([&](owl::RoleDef &x) {
            PrivilegeObject bare = table;
            bare.schema.clear();
            x.privileges << grant(bare, u"SELECT"_s);
        }));
        QVERIFY(refused([&](owl::RoleDef &x) {
            x.defaultPrivileges << byDefault({}, {}, u"tables"_s, u"SELECT"_s);
        }));
        QVERIFY(refused([&](owl::RoleDef &x) {
            x.defaultPrivileges << byDefault(u"app"_s, {}, u"tables"_s, u"SELECT"_s);
        }));
        QVERIFY(refused([&](owl::RoleDef &x) {
            x.defaultPrivileges << byDefault(u"owner"_s, u"sales"_s, u"schemas"_s, u"USAGE"_s);
        }));
        QVERIFY(refused([&](owl::RoleDef &x) {
            x.defaultPrivileges << byDefault(u"owner"_s, {}, u"types"_s, u"SELECT"_s);
        }));
    }

    static owl::RoleDef roleNamed(const QString &name)
    {
        owl::RoleDef role;
        role.name = name;
        return role;
    }

    void dropRole()
    {
        owl::Result<owl::DdlPlan> plan
            = m_dialect.dropRole(roleNamed(u"App"_s), false, {}, {}, false);
        QVERIFY(plan && plan->transactional);
        QCOMPARE(sql(plan), QStringList{u"DROP ROLE \"App\""_s});
        QVERIFY(plan->steps.first().destructive);
        plan = m_dialect.dropRole(roleNamed(u"App"_s), false, {}, u"postgres"_s, true);
        QCOMPARE(sql(plan),
                 (QStringList{u"REASSIGN OWNED BY \"App\" TO \"postgres\""_s,
                              u"DROP OWNED BY \"App\""_s, u"DROP ROLE \"App\""_s}));
        QVERIFY(std::ranges::all_of(plan->steps, &owl::DdlStep::destructive));
        QVERIFY(!m_dialect.dropRole(roleNamed(u"App"_s), false, {}, u"App"_s, false));
        QVERIFY(!m_dialect.dropRole(roleNamed({}), false, {}, {}, false));
    }
};

QTEST_GUILESS_MAIN(TestPgDialect)
#include "tst_pg_dialect.moc"
