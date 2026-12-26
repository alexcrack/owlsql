// SPDX-License-Identifier: GPL-3.0-or-later
// SqlDialect behavior through the SQLite dialect: splitting, classification, placeholders,
// quoting (specs/driver-api.md §5, specs/sql-editor.md §3); the CREATE TABLE reader and the
// structure editor's plans (decision 215).
#include "sqlitecreatetable.h"
#include "sqlitedialect.h"

#include <QTest>

#include <algorithm>

using namespace Qt::StringLiterals;
using owl::StatementClass;

Q_DECLARE_METATYPE(owl::StatementClass)

class TestSqliteDialect : public QObject
{
    Q_OBJECT

    owl::sqlite::SqliteDialect m_dialect;

    static QStringList sql(const owl::Result<owl::DdlPlan> &plan)
    {
        QStringList out;
        if (plan) {
            for (const owl::DdlStep &step : plan->steps)
                out << step.sql;
        }
        return out;
    }

    // id INTEGER PRIMARY KEY, name TEXT, an index on name; read from its CREATE TABLE.
    static owl::TableDef people()
    {
        owl::TableDef t;
        t.schema = u"main"_s;
        t.name = u"people"_s;
        t.kind = u"table"_s;
        owl::ColumnDef id;
        id.name = u"id"_s;
        id.type = u"INTEGER"_s;
        id.nullable = false;
        id.autoIncrement = true;
        owl::ColumnDef name;
        name.name = u"name"_s;
        name.type = u"TEXT"_s;
        t.columns = {id, name};
        t.primaryKey = {u"id"_s};
        owl::IndexDef index;
        index.name = u"people_name"_s;
        index.columns = {u"name"_s};
        index.definition = u"CREATE INDEX people_name ON people (name)"_s;
        t.indexes = {index};
        t.options.insert(u"definitionParsed"_s, true);
        return t;
    }

    QStringList split(const QString &script) const
    {
        QStringList out;
        for (const owl::StatementSpan &span : m_dialect.split(script))
            out << span.in(script).toString();
        return out;
    }

private slots:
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
            TextMatch::Contains, false, u"\"note\" LIKE '%50!%!_off!!%' ESCAPE '!'"_s);
        row("contains, case", u"note"_s, ValueKind::Text, u"50%"_s, TextMatch::Contains, true,
            u"instr(\"note\", '50%') > 0"_s);
        row("starts with", u"note"_s, ValueKind::Unknown, u"a_"_s, TextMatch::StartsWith, false,
            u"\"note\" LIKE 'a!_%' ESCAPE '!'"_s);
        row("starts with, case, code points", u"note"_s, ValueKind::Text, u"\U0001F600é"_s,
            TextMatch::StartsWith, true, u"substr(\"note\", 1, 2) = '\U0001F600é'"_s);
        row("exact", u"note"_s, ValueKind::Text, u"A"_s, TextMatch::Exact, false,
            u"lower(\"note\") = lower('A')"_s);
        row("exact, case", u"note"_s, ValueKind::Text, u"A"_s, TextMatch::Exact, true,
            u"\"note\" = 'A'"_s);
        row("exact, case, not text", u"n"_s, ValueKind::Int, u"42"_s, TextMatch::Exact, true,
            u"CAST(\"n\" AS TEXT) = '42'"_s);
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

    // Table browsing (specs/data-grid.md §2): the object as this engine's connection names it.
    void browseQueries()
    {
        const owl::ObjectPath path
            = owl::ObjectPath{}
                  .child({.kind = owl::kind::Database, .name = u"main"_s, .oid = {}})
                  .child({.kind = owl::kind::Group, .name = owl::group::Tables, .oid = {}})
                  .child({.kind = owl::kind::Table, .name = u"my \"users\""_s, .oid = {}});
        QCOMPARE(m_dialect.qualifiedName(path), u"\"main\".\"my \"\"users\"\"\""_s);
        owl::BrowseRequest request;
        request.object = path;
        QCOMPARE(m_dialect.browseQuery(request), u"SELECT * FROM \"main\".\"my \"\"users\"\"\""_s);
        request.where = u"  id > 5 "_s;
        request.orderBy = {{.column = u"id"_s, .descending = false},
                           {.column = u"created at"_s, .descending = true}};
        request.limit = 1001;
        request.offset = 2000;
        QCOMPARE(
            m_dialect.browseQuery(request),
            u"SELECT * FROM \"main\".\"my \"\"users\"\"\" WHERE id > 5 ORDER BY \"id\", \"created at\" DESC LIMIT 1001 OFFSET 2000"_s);
        QCOMPARE(m_dialect.countQuery(request),
                 u"SELECT count(*) FROM \"main\".\"my \"\"users\"\"\" WHERE id > 5"_s);
    }
    // Staged grid edits (specs/data-grid.md §5.3): literals inline, rows by their original key.
    void rowChanges()
    {
        using owl::RowChange;
        owl::RowChange change;
        change.table = owl::ObjectPath{}
                           .child({.kind = owl::kind::Database, .name = u"main"_s, .oid = {}})
                           .child({.kind = owl::kind::Group, .name = owl::group::Tables, .oid = {}})
                           .child({.kind = owl::kind::Table, .name = u"item"_s, .oid = {}});
        change.kind = RowChange::Kind::Update;
        change.key = {{u"id"_s, owl::Value::fromInt(7)}, {u"code"_s, owl::Value::null()}};
        change.values = {{u"name"_s, owl::Value::text(u"it's"_s)}, {u"note"_s, owl::Value::null()}};
        QCOMPARE(
            m_dialect.rowChangeSql(change),
            u"UPDATE \"main\".\"item\" SET \"name\" = 'it''s', \"note\" = NULL WHERE \"id\" = 7 AND \"code\" IS NULL"_s);
        change.kind = RowChange::Kind::Delete;
        QCOMPARE(m_dialect.rowChangeSql(change),
                 u"DELETE FROM \"main\".\"item\" WHERE \"id\" = 7 AND \"code\" IS NULL"_s);
        change.kind = RowChange::Kind::Insert;
        change.key.clear();
        QCOMPARE(m_dialect.rowChangeSql(change),
                 u"INSERT INTO \"main\".\"item\" (\"name\", \"note\") VALUES ('it''s', NULL)"_s);
        change.values.clear();
        QCOMPARE(m_dialect.rowChangeSql(change), u"INSERT INTO \"main\".\"item\" DEFAULT VALUES"_s);
        QCOMPARE(m_dialect.beginTransactionSql(), u"BEGIN"_s);
    }

    void split_data()
    {
        QTest::addColumn<QString>("script");
        QTest::addColumn<QStringList>("statements");

        QTest::newRow("simple") << u"SELECT 1; SELECT 2"_s
                                << QStringList{u"SELECT 1"_s, u"SELECT 2"_s};
        QTest::newRow("trailing semicolon and blanks")
            << u"  SELECT 1 ;\n\n ; \n"_s << QStringList{u"SELECT 1"_s};
        QTest::newRow("semicolons in strings")
            << u"SELECT 'a;b', 'it''s; fine'; SELECT 2"_s
            << QStringList{u"SELECT 'a;b', 'it''s; fine'"_s, u"SELECT 2"_s};
        QTest::newRow("semicolons in identifiers")
            << u"SELECT \"x;y\", `a;b`, [c;d] FROM t; SELECT 2"_s
            << QStringList{u"SELECT \"x;y\", `a;b`, [c;d] FROM t"_s, u"SELECT 2"_s};
        QTest::newRow("semicolons in comments")
            << u"SELECT 1 -- a; b\n; /* c; d */ SELECT 2"_s
            << QStringList{u"SELECT 1 -- a; b"_s, u"SELECT 2"_s};
        QTest::newRow("comment-only statement dropped")
            << u"-- just a note;\n/* and; this */"_s << QStringList{};
        QTest::newRow("trigger body keeps its semicolons")
            << u"CREATE TRIGGER t AFTER INSERT ON a BEGIN\n"
               u"  UPDATE b SET n = n + 1;\n"
               u"  INSERT INTO log VALUES (CASE WHEN 1 THEN 'x' END);\n"
               u"END; SELECT 1"_s
            << QStringList{u"CREATE TRIGGER t AFTER INSERT ON a BEGIN\n"
                           u"  UPDATE b SET n = n + 1;\n"
                           u"  INSERT INTO log VALUES (CASE WHEN 1 THEN 'x' END);\n"
                           u"END"_s,
                           u"SELECT 1"_s};
        QTest::newRow("temp trigger")
            << u"CREATE TEMP TRIGGER t BEFORE DELETE ON a BEGIN SELECT 1; END;"_s
            << QStringList{u"CREATE TEMP TRIGGER t BEFORE DELETE ON a BEGIN SELECT 1; END"_s};
        QTest::newRow("BEGIN TRANSACTION is a plain statement")
            << u"BEGIN; INSERT INTO a VALUES (1); COMMIT;"_s
            << QStringList{u"BEGIN"_s, u"INSERT INTO a VALUES (1)"_s, u"COMMIT"_s};
        QTest::newRow("unterminated string swallows the rest")
            << u"SELECT 'oops; SELECT 2"_s << QStringList{u"SELECT 'oops; SELECT 2"_s};
        QTest::newRow("unicode") << u"SELECT 'Ωmega 🦉'; SELECT 2"_s
                                 << QStringList{u"SELECT 'Ωmega 🦉'"_s, u"SELECT 2"_s};
    }

    void split()
    {
        QFETCH(QString, script);
        QFETCH(QStringList, statements);
        QCOMPARE(split(script), statements);
    }

    void spansAreOffsetsIntoTheScript()
    {
        const QString script = u"  SELECT 1;\nUPDATE t SET x = 1"_s;
        const QList<owl::StatementSpan> spans = m_dialect.split(script);
        QCOMPARE(spans.size(), 2);
        QCOMPARE(spans.at(0).start, 2);
        QCOMPARE(spans.at(0).length, 8);
        QCOMPARE(spans.at(1).start, 12);
    }

    void classify_data()
    {
        QTest::addColumn<QString>("sql");
        QTest::addColumn<StatementClass>("expected");
        QTest::newRow("select") << u"select * from t"_s << StatementClass::Read;
        QTest::newRow("parenthesised select")
            << u"(SELECT 1) UNION (SELECT 2)"_s << StatementClass::Read;
        QTest::newRow("leading comment")
            << u"-- report\n/* x */ SELECT 1"_s << StatementClass::Read;
        QTest::newRow("values") << u"VALUES (1), (2)"_s << StatementClass::Read;
        QTest::newRow("with select")
            << u"WITH a AS (SELECT 1) SELECT * FROM a"_s << StatementClass::Read;
        QTest::newRow("with delete bounded")
            << u"WITH a AS (SELECT 1) DELETE FROM t WHERE id IN (SELECT * FROM a)"_s
            << StatementClass::Write;
        QTest::newRow("with delete unbounded")
            << u"WITH a AS (SELECT 1) DELETE FROM t"_s << StatementClass::WriteUnbounded;
        QTest::newRow("data-modifying CTE")
            << u"WITH d AS (DELETE FROM t WHERE x RETURNING *) SELECT * FROM d"_s
            << StatementClass::Write;
        QTest::newRow("insert") << u"INSERT INTO t VALUES (1)"_s << StatementClass::Write;
        QTest::newRow("replace") << u"REPLACE INTO t VALUES (1)"_s << StatementClass::Write;
        QTest::newRow("update with where")
            << u"UPDATE t SET a = 1 WHERE id = 2"_s << StatementClass::Write;
        QTest::newRow("update without where")
            << u"UPDATE t SET a = 1"_s << StatementClass::WriteUnbounded;
        QTest::newRow("WHERE only in subquery")
            << u"UPDATE t SET a = (SELECT b FROM u WHERE u.id = 1)"_s
            << StatementClass::WriteUnbounded;
        QTest::newRow("WHERE inside string")
            << u"DELETE FROM t -- WHERE id = 1"_s << StatementClass::WriteUnbounded;
        QTest::newRow("delete with where")
            << u"delete from t where id = 1"_s << StatementClass::Write;
        QTest::newRow("delete without where")
            << u"DELETE FROM t"_s << StatementClass::WriteUnbounded;
        QTest::newRow("explain") << u"EXPLAIN QUERY PLAN SELECT 1"_s << StatementClass::Read;
        QTest::newRow("explain delete is not executed")
            << u"EXPLAIN DELETE FROM t"_s << StatementClass::Read;
        QTest::newRow("create") << u"CREATE TABLE t (x)"_s << StatementClass::Ddl;
        QTest::newRow("drop") << u"DROP TABLE t"_s << StatementClass::Ddl;
        QTest::newRow("alter") << u"ALTER TABLE t ADD COLUMN y"_s << StatementClass::Ddl;
        QTest::newRow("begin") << u"BEGIN IMMEDIATE"_s << StatementClass::Tx;
        QTest::newRow("commit") << u"COMMIT"_s << StatementClass::Tx;
        QTest::newRow("end") << u"END TRANSACTION"_s << StatementClass::Tx;
        QTest::newRow("savepoint") << u"SAVEPOINT a"_s << StatementClass::Tx;
        QTest::newRow("pragma read") << u"PRAGMA table_info(t)"_s << StatementClass::Read;
        QTest::newRow("pragma write") << u"PRAGMA foreign_keys = ON"_s << StatementClass::Other;
        QTest::newRow("vacuum") << u"VACUUM"_s << StatementClass::Write;
        QTest::newRow("attach") << u"ATTACH 'x.db' AS x"_s << StatementClass::Other;
        QTest::newRow("empty") << u"  -- nothing"_s << StatementClass::Other;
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
        QTest::newRow("insert") << u"insert into t values (1)"_s << true;
        QTest::newRow("begin") << u"BEGIN IMMEDIATE"_s << false;
        QTest::newRow("rollback") << u"ROLLBACK"_s << false;
        QTest::newRow("empty") << u""_s << false;
        QTest::newRow("vacuum") << u"VACUUM"_s << false;
        QTest::newRow("attach") << u"ATTACH 'x.db' AS x"_s << false;
        QTest::newRow("detach") << u"DETACH x"_s << false;
    }

    void runsInTransaction()
    {
        QFETCH(QString, sql);
        QFETCH(bool, expected);
        QCOMPARE(m_dialect.runsInTransaction(sql), expected);
    }

    void placeholders()
    {
        const QString sql = u"SELECT ?, ?2, :name, @other, $third, '?:not', \"col?\" -- ?x\n"_s;
        const QList<owl::Placeholder> found = m_dialect.placeholders(sql);
        QStringList names;
        for (const owl::Placeholder &p : found)
            names << p.name;
        QCOMPARE(names, (QStringList{u""_s, u"2"_s, u"name"_s, u"other"_s, u"third"_s}));
        QCOMPARE(sql.mid(found.at(2).start, found.at(2).length), u":name"_s);
    }

    void quoting()
    {
        QCOMPARE(m_dialect.quoteIdentifier(u"order"_s), u"\"order\""_s);
        QCOMPARE(m_dialect.quoteIdentifier(u"a\"b"_s), u"\"a\"\"b\""_s);
        QCOMPARE(m_dialect.quoteLiteral(owl::Value()), u"NULL"_s);
        QCOMPARE(m_dialect.quoteLiteral(owl::Value::text(u"it's"_s)), u"'it''s'"_s);
        QCOMPARE(m_dialect.quoteLiteral(owl::Value::fromInt(-42)), u"-42"_s);
        QCOMPARE(m_dialect.quoteLiteral(owl::Value::fromBool(true)), u"TRUE"_s);
        QCOMPARE(m_dialect.quoteLiteral(owl::Value::decimal(u"1.50"_s)), u"1.50"_s);
        QCOMPARE(m_dialect.quoteLiteral(owl::Value::bytes(QByteArray("\x00\xff", 2))),
                 u"X'00ff'"_s);
    }

    void parseCreateTable()
    {
        using owl::sqlite::parseCreateTable;
        const std::optional<owl::sqlite::CreateTableInfo> info
            = parseCreateTable(u"CREATE TABLE \"a, b\" ( -- a comment (\n"
                               u"  [x y] DECIMAL(10, 2) DEFAULT ('(') COLLATE \"BINARY\", /* , */\n"
                               u"  `z` TEXT CONSTRAINT named CHECK (z IN ('a', 'b)')) NOT NULL,\n"
                               u"  g AS (\"x y\" + 1),\n"
                               u"  CONSTRAINT pk PRIMARY KEY (\"x y\"), CHECK (g > 0)) STRICT"_s);
        if (!info)
            QFAIL("not parsed");
        QCOMPARE(info->columns.size(), 3);
        QCOMPARE(info->columns.at(0).name, u"x y"_s);
        QCOMPARE(info->columns.at(0).collation, u"BINARY"_s);
        QCOMPARE(info->columns.at(1).name, u"z"_s);
        QCOMPARE(info->columns.at(2).generatedExpr, u"\"x y\" + 1"_s);
        QVERIFY(!info->columns.at(2).generatedStored);
        QCOMPARE(info->checks.size(), 2);
        QCOMPARE(info->checks.at(0).name, u"named"_s);
        QCOMPARE(info->checks.at(0).expression, u"z IN ('a', 'b)')"_s);
        QCOMPARE(info->checks.at(1).name, QString());
        QCOMPARE(info->checks.at(1).expression, u"g > 0"_s);

        QVERIFY(!parseCreateTable(u"CREATE TABLE t (x TEXT DEFAULT 'open"_s));
        QVERIFY(!parseCreateTable(u"CREATE TABLE t (x, (y)"_s));
        QVERIFY(!parseCreateTable(u"CREATE TABLE t AS SELECT 1"_s));
    }

    void tableChangesNative()
    {
        const owl::TableDef t = people();
        QVERIFY(sql(m_dialect.tableChanges(owl::TableChange::unchanged(t))).isEmpty());
        QVERIFY(!m_dialect.tableEditFeatures().comments);

        // No ALTER INDEX: a rename drops and creates.
        owl::TableChange change = owl::TableChange::unchanged(t);
        change.after.indexes[0].name = u"people_by_name"_s;
        QCOMPARE(sql(m_dialect.tableChanges(change)),
                 (QStringList{uR"(DROP INDEX "main"."people_name")"_s,
                              uR"(CREATE INDEX "main"."people_by_name" ON "people" ("name"))"_s}));

        // A column added NOT NULL without a default, or a reorder, needs the rebuild.
        change = owl::TableChange::unchanged(t);
        owl::ColumnDef added;
        added.name = u"age"_s;
        added.nullable = false;
        change.after.columns.append(added);
        change.origins.append(QString());
        owl::Result<owl::DdlPlan> plan = m_dialect.tableChanges(change);
        QVERIFY(plan);
        QCOMPARE(plan->settings.size(), 2);
        QVERIFY(sql(plan).first().startsWith(uR"(CREATE TABLE "main"."owl_new_people")"_s));

        change = owl::TableChange::unchanged(t);
        change.after.columns.swapItemsAt(0, 1);
        change.origins.swapItemsAt(0, 1);
        plan = m_dialect.tableChanges(change);
        QVERIFY(plan);
        const QStringList steps = sql(plan);
        QCOMPARE(steps.first(), uR"(CREATE TABLE "main"."owl_new_people" (
    "name" TEXT,
    "id" INTEGER PRIMARY KEY
))"_s);
        QCOMPARE(
            steps.at(1),
            uR"(INSERT INTO "main"."owl_new_people" ("name", "id") SELECT "name", "id" FROM "main"."people")"_s);
        QCOMPARE(steps.at(2), uR"(DROP TABLE "main"."people")"_s);
        QVERIFY(!plan->steps.at(2).destructive);
        QCOMPARE(steps.at(3), uR"(ALTER TABLE "main"."owl_new_people" RENAME TO "people")"_s);
        QCOMPARE(steps.at(4), u"PRAGMA legacy_alter_table = OFF"_s);
        QCOMPARE(steps.at(5), u"CREATE INDEX people_name ON people (name)"_s); // as it was
        QVERIFY(plan->steps.last().failIfRows);

        // Dropping an indexed column: its index goes first (DROP COLUMN refuses an indexed one).
        change = owl::TableChange::unchanged(t);
        change.after.columns.removeAt(1);
        change.origins.removeAt(1);
        change.after.indexes.clear();
        change.indexOrigins.clear();
        QCOMPARE(sql(m_dialect.tableChanges(change)),
                 (QStringList{uR"(DROP INDEX "main"."people_name")"_s,
                              uR"(ALTER TABLE "main"."people" DROP COLUMN "name")"_s}));
        change.after.indexes = t.indexes;
        change.indexOrigins = {u"people_name"_s};
        change.after.indexes[0].columns = {u"id"_s}; // changed: dropped, created after
        QCOMPARE(sql(m_dialect.tableChanges(change)),
                 (QStringList{uR"(DROP INDEX "main"."people_name")"_s,
                              uR"(ALTER TABLE "main"."people" DROP COLUMN "name")"_s,
                              uR"(CREATE INDEX "main"."people_name" ON "people" ("id"))"_s}));

        // A dropped column in the primary key: rebuilt.
        change = owl::TableChange::unchanged(t);
        change.after.columns.removeAt(0);
        change.origins.removeAt(0);
        change.after.primaryKey.clear();
        plan = m_dialect.tableChanges(change);
        QVERIFY(plan);
        QVERIFY(sql(plan).first().startsWith(u"CREATE TABLE"_s));
        QVERIFY(plan->steps.at(2).destructive); // DROP TABLE: the column and the key go
    }

    // A new table (decision 216): CREATE TABLE, then its indexes; no comments in SQLite.
    void tableChangesCreate()
    {
        owl::TableChange change;
        change.before.schema = u"main"_s;
        change.before.kind = u"table"_s;
        change.after = people();
        change.after.options.clear();
        change.after.columns[0].autoIncrement = true;
        change.origins = {QString(), QString()};
        change.indexOrigins = {QString()};
        const owl::Result<owl::DdlPlan> plan = m_dialect.tableChanges(change);
        QVERIFY2(plan, qPrintable(plan ? QString() : plan.error().message));
        QVERIFY(plan->transactional);
        QVERIFY(plan->settings.isEmpty());
        QCOMPARE(sql(plan),
                 (QStringList{uR"(CREATE TABLE "main"."people" (
    "id" INTEGER PRIMARY KEY AUTOINCREMENT,
    "name" TEXT
))"_s,
                              uR"(CREATE INDEX "main"."people_name" ON "people" ("name"))"_s}));
        change.after.comment = u"x"_s;
        QVERIFY(!m_dialect.tableChanges(change));
    }

    void tokenizerMarksUnterminated()
    {
        const QList<owl::SqlToken> tokens = m_dialect.tokenize(u"SELECT 'abc"_s);
        QVERIFY(tokens.last().unterminated);
        QCOMPARE(tokens.last().type, owl::SqlToken::Type::String);
        const QList<owl::SqlToken> comment = m_dialect.tokenize(u"/* open"_s);
        QVERIFY(comment.last().unterminated);
    }

    // Views (decision 254): every change drops and creates the view in one transaction, then
    // its triggers; a rename loses them (destructive).
    void viewChanges()
    {
        // No materialized views (decision 256).
        QVERIFY(!m_dialect.objectEditFeatures().materializedViews);
        QVERIFY(!m_dialect.refreshMaterializedView(owl::ObjectPath{}, false));
        // No functions or procedures (decision 257).
        QVERIFY(!m_dialect.objectEditFeatures().routines);
        owl::RoutineDef routine;
        routine.schema = u"main"_s;
        routine.name = u"f"_s;
        QVERIFY(!m_dialect.routineChanges({.before = {}, .after = routine}));
        QVERIFY(!m_dialect.dropRoutine(routine, false));
        QVERIFY(m_dialect.objectEditFeatures().views);
        QVERIFY(!m_dialect.objectEditFeatures().replaceView);
        owl::ViewDef view;
        view.schema = u"main"_s;
        view.name = u"cheap"_s;
        view.columnNames = {u"id"_s, u"price"_s};
        view.query = u"SELECT id, price FROM item WHERE price < 5;"_s;
        view.triggers = {u"CREATE TRIGGER cheap_ins INSTEAD OF INSERT ON cheap BEGIN SELECT 1; "
                         "END"_s};

        owl::ViewChange change;
        change.before.schema = u"main"_s;
        change.after = view;
        owl::Result<owl::DdlPlan> plan = m_dialect.viewChanges(change);
        QVERIFY2(plan, qPrintable(plan ? QString() : plan.error().message));
        QCOMPARE(sql(plan),
                 QStringList{u"CREATE VIEW \"main\".\"cheap\" (\"id\", \"price\") AS\nSELECT id, "
                             "price FROM item WHERE price < 5"_s});

        change.before = view;
        QVERIFY(m_dialect.viewChanges(change)->steps.isEmpty());
        change.after.query = u"SELECT id, price FROM item WHERE price < 4"_s;
        plan = m_dialect.viewChanges(change);
        QVERIFY(plan);
        QVERIFY(plan->transactional);
        QCOMPARE(sql(plan),
                 (QStringList{u"DROP VIEW \"main\".\"cheap\""_s,
                              u"CREATE VIEW \"main\".\"cheap\" (\"id\", \"price\") AS\nSELECT id, "
                              "price FROM item WHERE price < 4"_s,
                              view.triggers.first()}));
        QVERIFY(!plan->steps.first().destructive);

        change.after.name = u"cheaper"_s;
        plan = m_dialect.viewChanges(change);
        QVERIFY(plan);
        QCOMPARE(sql(plan).size(), 2);
        QVERIFY(plan->steps.first().destructive);
        QVERIFY(plan->steps.first().note.contains(u"1 trigger"_s));

        change.after = view;
        change.after.checkOption = u"LOCAL"_s;
        QVERIFY(!m_dialect.viewChanges(change));
        change.after = view;
        change.after.columnNames = {u"id"_s, u"ID"_s};
        QVERIFY(!m_dialect.viewChanges(change));
    }

    // Triggers (decision 259): created on the unqualified table with UPDATE OF and WHEN; every
    // change drops and creates the trigger in one transaction.
    void triggerChanges()
    {
        const owl::ObjectEditFeatures f = m_dialect.objectEditFeatures();
        QVERIFY(f.triggers && f.triggerWhen && f.triggerColumns && f.triggerInsteadOf);
        QVERIFY(!f.sequences);
        QVERIFY(!m_dialect.sequenceChanges({.before = {}, .after = {}}));
        QVERIFY(!f.types);
        QVERIFY(!m_dialect.typeChanges({.before = {}, .after = {}}));
        QVERIFY(!f.extensions);
        QVERIFY(!m_dialect.extensionChanges({.before = {}, .after = {}}));
        QVERIFY(!f.roles);
        QVERIFY(!m_dialect.roleChanges({.before = {}, .after = {}}));
        owl::RoleDef app;
        app.name = u"app"_s;
        QVERIFY(!m_dialect.dropRole(app, false, {}, {}, false));
        QVERIFY(!f.triggerFunction && !f.triggerEvents && !f.triggerStatements && !f.events);
        owl::TriggerDef t;
        t.schema = u"main"_s;
        t.table = u"item"_s;
        t.name = u"item_touch"_s;
        t.timing = u"AFTER"_s;
        t.events = {u"UPDATE"_s};
        t.updateColumns = {u"price"_s};
        t.when = u"new.price <> old.price"_s;
        t.body = u"UPDATE item SET touched = 1 WHERE id = new.id"_s;
        owl::TriggerChange change;
        change.before.schema = u"main"_s;
        change.after = t;
        owl::Result<owl::DdlPlan> plan = m_dialect.triggerChanges(change);
        QVERIFY2(plan, qPrintable(plan ? QString() : plan.error().message));
        const QString create = u"CREATE TRIGGER \"main\".\"item_touch\" AFTER UPDATE OF "
                               "\"price\" ON \"item\"\nFOR EACH ROW\n"
                               "WHEN new.price <> old.price\n"
                               "BEGIN\nUPDATE item SET touched = 1 WHERE id = new.id;\nEND"_s;
        QCOMPARE(sql(plan), QStringList{create});
        // Read back by the parser as it was written.
        const std::optional<owl::sqlite::CreateTriggerInfo> read
            = owl::sqlite::parseCreateTrigger(create);
        QVERIFY(read);
        const owl::sqlite::CreateTriggerInfo parsed
            = read.value_or(owl::sqlite::CreateTriggerInfo{});
        QCOMPARE(parsed.name, t.name);
        QCOMPARE(parsed.timing, t.timing);
        QCOMPARE(parsed.event, u"UPDATE"_s);
        QCOMPARE(parsed.updateColumns, t.updateColumns);
        QCOMPARE(parsed.table, t.table);
        QCOMPARE(parsed.when, t.when);
        QCOMPARE(parsed.body, t.body + u';');

        change.before = t;
        change.after = t;
        QVERIFY(sql(m_dialect.triggerChanges(change)).isEmpty());
        change.after.name = u"touch"_s;
        plan = m_dialect.triggerChanges(change);
        QVERIFY(plan);
        QVERIFY(plan->transactional);
        QCOMPARE(sql(plan).first(), u"DROP TRIGGER \"main\".\"item_touch\""_s);
        QVERIFY(sql(plan).at(1).startsWith(u"CREATE TRIGGER \"main\".\"touch\""_s));
        QVERIFY(std::ranges::none_of(plan->steps, &owl::DdlStep::destructive));
        change.after = t;
        change.after.forEachRow = false;
        QVERIFY(!m_dialect.triggerChanges(change));
        change.after = t;
        change.after.comment = u"x"_s;
        QVERIFY(!m_dialect.triggerChanges(change));

        const owl::ObjectPath trigger
            = owl::ObjectPath{}
                  .child({.kind = owl::kind::Database, .name = u"main"_s, .oid = {}})
                  .child({.kind = owl::kind::Group, .name = owl::group::Triggers, .oid = {}})
                  .child({.kind = owl::kind::Trigger, .name = u"touch"_s, .oid = {}});
        QCOMPARE(sql(m_dialect.dropObject(trigger, false)),
                 QStringList{u"DROP TRIGGER \"main\".\"touch\""_s});
    }

    // CREATE TRIGGER texts as people write them: no timing (BEFORE), TEMP, IF NOT EXISTS, a
    // qualified name, comments and strings naming BEGIN / END, a CASE … END in the body.
    void parsesCreateTrigger()
    {
        std::optional<owl::sqlite::CreateTriggerInfo> read = owl::sqlite::parseCreateTrigger(
            u"create temp trigger if not exists main.\"Log\" -- begin\n"
            "delete on [item] begin insert into log values ('END', old.id); end;"_s);
        QVERIFY(read);
        owl::sqlite::CreateTriggerInfo t = read.value_or(owl::sqlite::CreateTriggerInfo{});
        QCOMPARE(t.name, u"Log"_s);
        QCOMPARE(t.timing, u"BEFORE"_s);
        QCOMPARE(t.event, u"DELETE"_s);
        QCOMPARE(t.table, u"item"_s);
        QVERIFY(t.when.isEmpty());
        QCOMPARE(t.body, u"insert into log values ('END', old.id);"_s);
        read = owl::sqlite::parseCreateTrigger(
            u"CREATE TRIGGER v_ins INSTEAD OF INSERT ON v FOR EACH ROW WHEN (new.x IN (1, 2)) "
            "BEGIN SELECT CASE WHEN new.x = 1 THEN 1 ELSE 2 END; /* end */ END"_s);
        QVERIFY(read);
        t = read.value_or(owl::sqlite::CreateTriggerInfo{});
        QCOMPARE(t.timing, u"INSTEAD OF"_s);
        QCOMPARE(t.when, u"(new.x IN (1, 2))"_s);
        QCOMPARE(t.body, u"SELECT CASE WHEN new.x = 1 THEN 1 ELSE 2 END; /* end */"_s);
        QVERIFY(!owl::sqlite::parseCreateTrigger(u"CREATE TRIGGER t ON x BEGIN END"_s));
        QVERIFY(!owl::sqlite::parseCreateTrigger(u"CREATE VIEW v AS SELECT 1"_s));
        QVERIFY(!owl::sqlite::parseCreateTrigger(u"CREATE TRIGGER t AFTER INSERT ON x"_s));
    }
};

QTEST_GUILESS_MAIN(TestSqliteDialect)
#include "tst_sqlite_dialect.moc"
