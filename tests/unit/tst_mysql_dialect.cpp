// SPDX-License-Identifier: GPL-3.0-or-later
// The MySQL / MariaDB dialect: DELIMITER scripts, stored-program bodies, MySQL lexing ("x" strings,
// backslash escapes, # and "-- " comments), ? placeholders, quoting, INTO OUTFILE.
#include "mysqlcatalog.h"
#include "mysqldialect.h"

#include <QTest>

#include <functional>

using namespace Qt::StringLiterals;
using owl::StatementClass;

Q_DECLARE_METATYPE(owl::StatementClass)

class TestMySqlDialect : public QObject
{
    Q_OBJECT

    owl::mysql::MySqlDialect m_dialect;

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
            TextMatch::Contains, false,
            u"CONVERT(`note` USING utf8mb4) COLLATE utf8mb4_general_ci LIKE '%50!%!_off!!%' ESCAPE '!'"_s);
        row("contains, case, backslash", u"note"_s, ValueKind::Int, u"a\\b"_s, TextMatch::Contains,
            true,
            u"CONVERT(`note` USING utf8mb4) COLLATE utf8mb4_bin LIKE '%a\\\\b%' ESCAPE '!'"_s);
        row("starts with", u"my col"_s, ValueKind::Json, u"x"_s, TextMatch::StartsWith, false,
            u"CONVERT(`my col` USING utf8mb4) COLLATE utf8mb4_general_ci LIKE 'x%' ESCAPE '!'"_s);
        row("exact, case", u"note"_s, ValueKind::Text, u"it's"_s, TextMatch::Exact, true,
            u"CONVERT(`note` USING utf8mb4) COLLATE utf8mb4_bin = 'it''s'"_s);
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
                  .child({.kind = owl::kind::Database, .name = u"shop"_s, .oid = {}})
                  .child({.kind = owl::kind::Group, .name = owl::group::Tables, .oid = {}})
                  .child({.kind = owl::kind::Table, .name = u"my \"users\""_s, .oid = {}});
        QCOMPARE(m_dialect.qualifiedName(path), u"`shop`.`my \"users\"`"_s);
        owl::BrowseRequest request;
        request.object = path;
        QCOMPARE(m_dialect.browseQuery(request), u"SELECT * FROM `shop`.`my \"users\"`"_s);
        request.where = u"  id > 5 "_s;
        request.orderBy = {{.column = u"id"_s, .descending = false},
                           {.column = u"created at"_s, .descending = true}};
        request.limit = 1001;
        request.offset = 2000;
        QCOMPARE(
            m_dialect.browseQuery(request),
            u"SELECT * FROM `shop`.`my \"users\"` WHERE id > 5 ORDER BY `id`, `created at` DESC LIMIT 1001 OFFSET 2000"_s);
        QCOMPARE(m_dialect.countQuery(request),
                 u"SELECT count(*) FROM `shop`.`my \"users\"` WHERE id > 5"_s);
    }
    // Staged grid edits (specs/data-grid.md §5.3): literals inline, rows by their original key.
    void rowChanges()
    {
        using owl::RowChange;
        owl::RowChange change;
        change.table = owl::ObjectPath{}
                           .child({.kind = owl::kind::Database, .name = u"shop"_s, .oid = {}})
                           .child({.kind = owl::kind::Group, .name = owl::group::Tables, .oid = {}})
                           .child({.kind = owl::kind::Table, .name = u"item"_s, .oid = {}});
        change.kind = RowChange::Kind::Update;
        change.key = {{u"id"_s, owl::Value::fromInt(7)}, {u"code"_s, owl::Value::null()}};
        change.values = {{u"name"_s, owl::Value::text(u"it's"_s)}, {u"note"_s, owl::Value::null()}};
        QCOMPARE(
            m_dialect.rowChangeSql(change),
            u"UPDATE `shop`.`item` SET `name` = 'it''s', `note` = NULL WHERE `id` = 7 AND `code` IS NULL"_s);
        change.kind = RowChange::Kind::Delete;
        QCOMPARE(m_dialect.rowChangeSql(change),
                 u"DELETE FROM `shop`.`item` WHERE `id` = 7 AND `code` IS NULL"_s);
        change.kind = RowChange::Kind::Insert;
        change.key.clear();
        QCOMPARE(m_dialect.rowChangeSql(change),
                 u"INSERT INTO `shop`.`item` (`name`, `note`) VALUES ('it''s', NULL)"_s);
        change.values.clear();
        QCOMPARE(m_dialect.rowChangeSql(change), u"INSERT INTO `shop`.`item` () VALUES ()"_s);
        QCOMPARE(m_dialect.beginTransactionSql(), u"START TRANSACTION"_s);
    }

    // ENUM / SET members from information_schema.COLUMNS.COLUMN_TYPE (M2.1b).
    void enumMembers()
    {
        QCOMPARE(owl::mysql::enumMembers(u"enum('small','medium','large')"),
                 (QStringList{u"small"_s, u"medium"_s, u"large"_s}));
        QCOMPARE(owl::mysql::enumMembers(u"set('a,b','it''s','')"),
                 (QStringList{u"a,b"_s, u"it's"_s, QString()}));
        QCOMPARE(owl::mysql::enumMembers(u"enum('x)y','z')"), (QStringList{u"x)y"_s, u"z"_s}));
        QCOMPARE(owl::mysql::enumMembers(u"enum('a\\\\b')"), QStringList{u"a\\b"_s}); // a\b
        QCOMPARE(owl::mysql::enumMembers(u"varchar(20)"), QStringList());
    }

    void split_data()
    {
        QTest::addColumn<QString>("script");
        QTest::addColumn<QStringList>("statements");

        QTest::newRow("simple") << u"SELECT 1; SELECT 2;"_s
                                << QStringList{u"SELECT 1"_s, u"SELECT 2"_s};
        QTest::newRow("double-quoted strings with backslash escapes")
            << u"SELECT \"a;\\\"b\", 'c\\';d'; SELECT 2"_s
            << QStringList{u"SELECT \"a;\\\"b\", 'c\\';d'"_s, u"SELECT 2"_s};
        QTest::newRow("hash and dash comments")
            << u"SELECT 1 # a; b\n; SELECT 2 -- c; d\n; SELECT 3"_s
            << QStringList{u"SELECT 1 # a; b"_s, u"SELECT 2 -- c; d"_s, u"SELECT 3"_s};
        QTest::newRow("--1 is not a comment")
            << u"SELECT 5 --1; SELECT 2"_s << QStringList{u"SELECT 5 --1"_s, u"SELECT 2"_s};
        QTest::newRow("DELIMITER")
            << u"DELIMITER //\n"
               u"CREATE PROCEDURE p() BEGIN SELECT 1; SELECT 2; END //\n"
               u"DELIMITER ;\n"
               u"CALL p();\n"_s
            << QStringList{u"CREATE PROCEDURE p() BEGIN SELECT 1; SELECT 2; END"_s, u"CALL p()"_s};
        QTest::newRow("DELIMITER $$ and a string containing it")
            << u"DELIMITER $$\nSELECT '$$'$$\nSELECT 2$$"_s
            << QStringList{u"SELECT '$$'"_s, u"SELECT 2"_s};
        QTest::newRow("procedure body without DELIMITER")
            << u"CREATE DEFINER = `root`@`%` PROCEDURE p(IN n INT)\n"
               u"BEGIN\n"
               u"  DECLARE i INT DEFAULT 0;\n"
               u"  WHILE i < n DO SET i = i + 1; END WHILE;\n"
               u"  IF i > 0 THEN SELECT CASE WHEN i > 1 THEN 'many' ELSE 'one' END; END IF;\n"
               u"  CASE i WHEN 1 THEN SELECT 1; ELSE BEGIN END; END CASE;\n"
               u"  lbl: LOOP LEAVE lbl; END LOOP lbl;\n"
               u"END;\n"
               u"SELECT 2"_s
            << QStringList{u"CREATE DEFINER = `root`@`%` PROCEDURE p(IN n INT)\n"
                           u"BEGIN\n"
                           u"  DECLARE i INT DEFAULT 0;\n"
                           u"  WHILE i < n DO SET i = i + 1; END WHILE;\n"
                           u"  IF i > 0 THEN SELECT CASE WHEN i > 1 THEN 'many' ELSE 'one' END; "
                           u"END IF;\n"
                           u"  CASE i WHEN 1 THEN SELECT 1; ELSE BEGIN END; END CASE;\n"
                           u"  lbl: LOOP LEAVE lbl; END LOOP lbl;\n"
                           u"END"_s,
                           u"SELECT 2"_s};
        QTest::newRow("trigger with a single statement body")
            << u"CREATE TRIGGER t BEFORE INSERT ON a FOR EACH ROW SET NEW.x = 1; SELECT 2"_s
            << QStringList{u"CREATE TRIGGER t BEFORE INSERT ON a FOR EACH ROW SET NEW.x = 1"_s,
                           u"SELECT 2"_s};
        QTest::newRow("MariaDB anonymous block")
            << u"BEGIN NOT ATOMIC SELECT 1; SELECT 2; END; SELECT 3"_s
            << QStringList{u"BEGIN NOT ATOMIC SELECT 1; SELECT 2; END"_s, u"SELECT 3"_s};
        QTest::newRow("BEGIN as a transaction")
            << u"BEGIN; UPDATE t SET x = 1 WHERE id = 2; COMMIT"_s
            << QStringList{u"BEGIN"_s, u"UPDATE t SET x = 1 WHERE id = 2"_s, u"COMMIT"_s};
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
        QTest::newRow("select into outfile")
            << u"SELECT * FROM t INTO OUTFILE '/tmp/x'"_s << StatementClass::Write;
        QTest::newRow("select into variable") << u"SELECT 1 INTO @x"_s << StatementClass::Read;
        QTest::newRow("replace") << u"REPLACE INTO t VALUES (1)"_s << StatementClass::Write;
        QTest::newRow("show") << u"SHOW TABLES"_s << StatementClass::Read;
        QTest::newRow("describe") << u"DESCRIBE t"_s << StatementClass::Read;
        QTest::newRow("use") << u"USE db"_s << StatementClass::Other;
        QTest::newRow("call") << u"CALL p()"_s << StatementClass::Write;
        QTest::newRow("explain format")
            << u"EXPLAIN FORMAT=JSON DELETE FROM t"_s << StatementClass::Read;
        QTest::newRow("explain analyze")
            << u"EXPLAIN ANALYZE DELETE FROM t"_s << StatementClass::WriteUnbounded;
        QTest::newRow("delete with where in a string")
            << u"DELETE FROM t # WHERE id = 1"_s << StatementClass::WriteUnbounded;
    }

    void classify()
    {
        QFETCH(QString, sql);
        QFETCH(StatementClass, expected);
        QCOMPARE(m_dialect.classify(sql), expected);
    }

    void placeholders()
    {
        const QString sql = u"SELECT ?, '?', \"?\", `?`, @var, :name FROM t WHERE a = ? # ?\n"_s;
        QCOMPARE(m_dialect.placeholders(sql).size(), 2);
    }

    void quoting()
    {
        QCOMPARE(m_dialect.quoteIdentifier(u"or`der"_s), u"`or``der`"_s);
        QCOMPARE(m_dialect.quoteLiteral(owl::Value::text(u"it's a \\ path"_s)),
                 u"'it''s a \\\\ path'"_s);
        QCOMPARE(m_dialect.quoteLiteral(owl::Value::bytes(QByteArray("\x00\xff", 2))),
                 u"X'00ff'"_s);
        QCOMPARE(m_dialect.quoteLiteral(owl::Value::fromBool(false)), u"FALSE"_s);
    }

    // Structure editing (decision 212): one ALTER TABLE, atomic; CHANGE COLUMN restates the
    // whole definition, positions only where the order changed.
    void tableChanges()
    {
        owl::TableDef table;
        table.schema = u"shop"_s;
        table.name = u"users"_s;
        table.kind = u"table"_s;
        owl::ColumnDef id = col(u"id"_s, u"int"_s, false);
        id.autoIncrement = true;
        owl::ColumnDef updated = col(u"updated"_s, u"timestamp"_s, false);
        updated.defaultExpr = u"CURRENT_TIMESTAMP"_s;
        updated.onUpdate = u"CURRENT_TIMESTAMP"_s;
        table.columns = {id, col(u"mail"_s, u"varchar(100)"_s, false),
                         col(u"legacy"_s, u"tinyint(1)"_s), updated};
        QCOMPARE(m_dialect.tableEditFeatures().reorder, true);

        owl::TableChange change = owl::TableChange::unchanged(table);
        owl::Result<owl::DdlPlan> plan = m_dialect.tableChanges(change);
        QVERIFY(plan);
        QVERIFY(plan->steps.isEmpty());

        change.after.columns.removeAt(2);
        change.origins.removeAt(2);
        change.after.columns[1].name = u"email"_s;
        change.after.columns[1].comment = u"it's"_s;
        owl::ColumnDef added = col(u"code"_s, u"varchar(10)"_s);
        change.after.columns.insert(1, added);
        change.origins.insert(1, QString());
        change.after.comment = u"People"_s;
        change.after.name = u"accounts"_s;
        plan = m_dialect.tableChanges(change);
        QVERIFY2(plan, qPrintable(plan ? QString() : plan.error().message));
        QCOMPARE(plan->steps.size(), 1);
        QCOMPARE(plan->steps.at(0).sql,
                 u"ALTER TABLE `shop`.`users`\n"
                 u"    DROP COLUMN `legacy`,\n"
                 u"    ADD COLUMN `code` varchar(10) NULL AFTER `id`,\n"
                 u"    CHANGE COLUMN `mail` `email` varchar(100) NOT NULL COMMENT 'it''s',\n"
                 u"    COMMENT = 'People',\n"
                 u"    RENAME TO `shop`.`accounts`"_s);
        QVERIFY(plan->steps.at(0).destructive);
        QVERIFY(plan->steps.at(0).note.contains(u"legacy"_s));

        // A move restates only the column that moved (the others keep their order), with its
        // new place; ON UPDATE survives.
        change = owl::TableChange::unchanged(table);
        change.after.columns.move(3, 0);
        change.origins.move(3, 0);
        QCOMPARE(sql(m_dialect.tableChanges(change)),
                 QStringList{u"ALTER TABLE `shop`.`users`\n"
                             u"    CHANGE COLUMN `updated` `updated` timestamp NOT NULL DEFAULT "
                             u"CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP FIRST"_s});
    }

    // Keys, indexes, foreign keys and checks (decision 214), in the same single ALTER TABLE.
    void tableChangesCreate()
    {
        // A new table (decision 216): `before` has no name, every origin is empty.
        owl::TableChange change;
        change.before.schema = u"shop"_s;
        change.before.kind = u"table"_s;
        change.after = change.before;
        change.after.name = u"orders"_s;
        owl::ColumnDef id = col(u"id"_s, u"bigint"_s, false);
        id.autoIncrement = true;
        owl::ColumnDef note = col(u"note"_s, u"varchar(200)"_s);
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
        QVERIFY(!plan->transactional);
        QCOMPARE(sql(plan), (QStringList{uR"(CREATE TABLE `shop`.`orders` (
    `id` bigint NOT NULL AUTO_INCREMENT,
    `customer_id` bigint NOT NULL,
    `note` varchar(200) NULL COMMENT 'Free text',
    PRIMARY KEY (`id`),
    UNIQUE INDEX `orders_note` (`note`),
    INDEX `orders_customer` (`customer_id`),
    CONSTRAINT `orders_note_len` CHECK (length(note) < 100),
    CONSTRAINT `orders_customer_fk` FOREIGN KEY (`customer_id`) REFERENCES `shop`.`customers` (`id`) ON DELETE CASCADE
) COMMENT = 'Orders')"_s}));
    }

    void tableChangesKeys()
    {
        owl::TableDef table;
        table.schema = u"shop"_s;
        table.name = u"orders"_s;
        table.kind = u"table"_s;
        table.columns = {col(u"id"_s, u"int"_s, false), col(u"customer"_s, u"int"_s),
                         col(u"code"_s, u"text"_s), col(u"total"_s, u"numeric"_s)};
        table.primaryKeyName = u"PRIMARY"_s;
        table.primaryKey = {u"id"_s};
        table.uniques = {{.name = u"orders_code_key"_s, .columns = {u"code"_s}, .expression = {}}};
        table.indexes = {{.name = u"PRIMARY"_s,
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
                          .method = u"BTREE"_s,
                          .predicate = {},
                          .definition = {}}};
        table.foreignKeys = {{.name = u"orders_customer_fkey"_s,
                              .columns = {u"customer"_s},
                              .refSchema = u"shop"_s,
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
        QCOMPARE(sql(m_dialect.tableChanges(change)),
                 QStringList{u"ALTER TABLE `shop`.`orders`\n"
                             u"    CHANGE COLUMN `customer` `customer_id` int NULL"_s});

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
        // The FK keeps its name: MySQL needs its drop in a statement of its own, first.
        QCOMPARE(plan->steps.size(), 2);
        QCOMPARE(plan->steps.at(0).sql,
                 u"ALTER TABLE `shop`.`orders`\n    DROP FOREIGN KEY `orders_customer_fkey`"_s);
        QCOMPARE(plan->steps.at(1).sql,
                 u"ALTER TABLE `shop`.`orders`\n"
                 u"    DROP CONSTRAINT `orders_total_check`,\n"
                 u"    DROP PRIMARY KEY,\n"
                 u"    DROP INDEX `orders_code_key`,\n"
                 u"    DROP INDEX `orders_total_idx`,\n"
                 u"    ADD PRIMARY KEY (`id`, `customer`),\n"
                 u"    ADD UNIQUE INDEX `orders_customer_code_key` (`customer`, `code`),\n"
                 u"    ADD INDEX `orders_total_idx` (`total`, (lower(code))),\n"
                 u"    ADD CONSTRAINT `total_positive` CHECK (total > 0),\n"
                 u"    ADD CONSTRAINT `orders_customer_fkey` FOREIGN KEY (`customer`) REFERENCES "
                 u"`shop`.`customers` (`id`) ON DELETE SET NULL"_s);
        QVERIFY(plan->steps.at(1).destructive);
        QVERIFY(plan->steps.at(1).note.contains(u"orders_code_key"_s));

        // An index part the server doesn't report can't be created again.
        change = owl::TableChange::unchanged(table);
        change.after.indexes[2].columns = {u"<expression>"_s};
        QVERIFY(!m_dialect.tableChanges(change));
        // A prefix part keeps its length.
        change = owl::TableChange::unchanged(table);
        change.after.indexes[2].columns = {u"code(10)"_s};
        QVERIFY(sql(m_dialect.tableChanges(change)).value(0).contains(u"(`code`(10))"_s));
    }

    // Views (decision 254): CREATE with algorithm, definer and SQL security; RENAME TABLE, then
    // CREATE OR REPLACE restating them; nothing transactional; no comments, no CASCADE.
    // Functions and procedures (decision 257): created with their characteristics, ALTER for
    // what it takes, drop and create for the rest; MySQL's limits refused.
    void routineChanges()
    {
        const owl::ObjectEditFeatures f = m_dialect.objectEditFeatures();
        QVERIFY(f.routines && f.routineCharacteristics);
        QVERIFY(!f.replaceRoutine && !f.routineRename && !f.routineOverloads && !f.routineOptions);
        owl::RoutineDef fn;
        fn.schema = u"shop"_s;
        fn.name = u"tax"_s;
        fn.returnType = u"decimal(10,2)"_s;
        fn.language = u"SQL"_s;
        fn.body = u"RETURN amount * 0.2;"_s;
        fn.deterministic = true;
        fn.dataAccess = u"NO SQL"_s;
        fn.definer = u"app@%"_s;
        fn.comment = u"VAT's share"_s;
        owl::RoutineArgument amount;
        amount.name = u"amount"_s;
        amount.type = u"decimal(10,2)"_s;
        fn.arguments = {amount};
        owl::RoutineChange change;
        change.before.schema = u"shop"_s;
        change.after = fn;
        owl::Result<owl::DdlPlan> plan = m_dialect.routineChanges(change);
        QVERIFY2(plan, qPrintable(plan ? QString() : plan.error().message));
        QVERIFY(!plan->transactional);
        QCOMPARE(sql(plan),
                 QStringList{u"CREATE DEFINER = `app`@`%` FUNCTION `shop`.`tax`(`amount` "
                             "decimal(10,2)) RETURNS decimal(10,2)\nCOMMENT 'VAT''s share' "
                             "DETERMINISTIC NO SQL\nRETURN amount * 0.2"_s});

        // ALTER for the comment, data access and SQL security.
        change.before = fn;
        change.after.comment.clear();
        change.after.sqlSecurity = u"INVOKER"_s;
        plan = m_dialect.routineChanges(change);
        QVERIFY(plan);
        QCOMPARE(sql(plan),
                 QStringList{u"ALTER FUNCTION `shop`.`tax` COMMENT '' NO SQL "
                             "SQL SECURITY INVOKER"_s});
        // Anything else (a name, a body, an argument): dropped and created.
        change.after = fn;
        change.after.name = u"vat"_s;
        plan = m_dialect.routineChanges(change);
        QVERIFY(plan);
        QCOMPARE(plan->steps.size(), 2);
        QCOMPARE(plan->steps.first().sql, u"DROP FUNCTION `shop`.`tax`"_s);
        QVERIFY(plan->steps.first().destructive);
        QVERIFY(plan->steps.first().note.contains(u"old one is gone"_s));
        QVERIFY(plan->steps.last().sql.startsWith(
            u"CREATE DEFINER = `app`@`%` FUNCTION `shop`.`vat`"_s));

        // A procedure takes modes and no return type.
        owl::RoutineDef proc;
        proc.schema = u"shop"_s;
        proc.name = u"bump"_s;
        proc.kind = owl::kind::Procedure;
        proc.body = u"BEGIN SET n = n + 1; END"_s;
        owl::RoutineArgument n;
        n.mode = u"INOUT"_s;
        n.name = u"n"_s;
        n.type = u"int"_s;
        proc.arguments = {n};
        change = owl::RoutineChange{.before = {}, .after = proc};
        plan = m_dialect.routineChanges(change);
        QVERIFY(plan);
        QCOMPARE(sql(plan),
                 QStringList{u"CREATE PROCEDURE `shop`.`bump`(INOUT `n` int)\n"
                             "NOT DETERMINISTIC\nBEGIN SET n = n + 1; END"_s});
        QCOMPARE(m_dialect.routineCall(proc), u"CALL `shop`.`bump`(:n)"_s);
        plan = m_dialect.dropRoutine(proc, false);
        QVERIFY(plan);
        QCOMPARE(sql(plan), QStringList{u"DROP PROCEDURE `shop`.`bump`"_s});
        QVERIFY(!m_dialect.dropRoutine(proc, true)); // no CASCADE

        // What MySQL doesn't have.
        const auto refused = [&](const owl::RoutineDef &r) {
            return !m_dialect.routineChanges({.before = {}, .after = r});
        };
        owl::RoutineDef bad = fn;
        bad.arguments.first().mode = u"OUT"_s;
        QVERIFY(refused(bad)); // functions: IN only
        bad = fn;
        bad.arguments.first().defaultValue = u"0"_s;
        QVERIFY(refused(bad));
        bad = fn;
        bad.returnType.clear();
        owl::RoutineArgument column;
        column.name = u"x"_s;
        column.type = u"int"_s;
        bad.returnsTable = {column};
        QVERIFY(refused(bad));
        bad = fn;
        bad.dataAccess = u"WRITES"_s;
        QVERIFY(refused(bad));
        bad = proc;
        bad.returnType = u"int"_s;
        QVERIFY(refused(bad)); // a procedure returns nothing
        bad = fn;
        bad.body = u"  "_s;
        QVERIFY(refused(bad));
    }

    void viewChanges()
    {
        // No materialized views (decision 256).
        QVERIFY(!m_dialect.objectEditFeatures().materializedViews);
        QVERIFY(!m_dialect.refreshMaterializedView(owl::ObjectPath{}, false));
        QVERIFY(m_dialect.objectEditFeatures().views);
        QVERIFY(!m_dialect.objectEditFeatures().viewComments);
        QVERIFY(!m_dialect.objectEditFeatures().dropCascade);
        owl::ViewDef view;
        view.schema = u"shop"_s;
        view.name = u"recent"_s;
        view.query = u"select `id` AS `id` from `shop`.`orders`"_s;
        view.algorithm = u"UNDEFINED"_s;
        view.definer = u"app@%"_s;
        view.sqlSecurity = u"DEFINER"_s;

        owl::ViewChange change;
        change.before.schema = u"shop"_s;
        change.after = view;
        owl::Result<owl::DdlPlan> plan = m_dialect.viewChanges(change);
        QVERIFY2(plan, qPrintable(plan ? QString() : plan.error().message));
        QVERIFY(!plan->transactional);
        QCOMPARE(sql(plan),
                 QStringList{u"CREATE ALGORITHM = UNDEFINED DEFINER = `app`@`%` SQL SECURITY "
                             "DEFINER VIEW `shop`.`recent` AS\nselect `id` AS `id` from "
                             "`shop`.`orders`"_s});

        change.before = view;
        change.after.name = u"latest"_s;
        change.after.checkOption = u"CASCADED"_s;
        change.after.sqlSecurity = u"INVOKER"_s;
        plan = m_dialect.viewChanges(change);
        QVERIFY(plan);
        QCOMPARE(sql(plan),
                 (QStringList{u"RENAME TABLE `shop`.`recent` TO `shop`.`latest`"_s,
                              u"CREATE OR REPLACE ALGORITHM = UNDEFINED DEFINER = `app`@`%` SQL "
                              "SECURITY INVOKER VIEW `shop`.`latest` AS\nselect `id` AS `id` from "
                              "`shop`.`orders`\nWITH CASCADED CHECK OPTION"_s}));

        // Only the name: RENAME TABLE alone.
        change.after = view;
        change.after.name = u"latest"_s;
        QCOMPARE(sql(m_dialect.viewChanges(change)),
                 QStringList{u"RENAME TABLE `shop`.`recent` TO `shop`.`latest`"_s});

        change.after = view;
        change.after.comment = u"x"_s;
        QVERIFY(!m_dialect.viewChanges(change));
        change.after = view;
        change.after.algorithm = u"FAST"_s;
        QVERIFY(!m_dialect.viewChanges(change));

        const owl::ObjectPath path
            = owl::ObjectPath{}
                  .child({.kind = owl::kind::Database, .name = u"shop"_s, .oid = {}})
                  .child({.kind = owl::kind::Group, .name = owl::group::Views, .oid = {}})
                  .child({.kind = owl::kind::View, .name = u"recent"_s, .oid = {}});
        QCOMPARE(sql(m_dialect.dropObject(path, false)),
                 QStringList{u"DROP VIEW `shop`.`recent`"_s});
        QVERIFY(!m_dialect.dropObject(path, true));
    }

    // Triggers (decision 259): created with FOLLOWS and DEFINER; any change drops and creates
    // the trigger again (destructive: not one transaction). Events: CREATE EVENT, and one ALTER
    // EVENT with the clauses that changed.
    void triggerChanges()
    {
        const owl::ObjectEditFeatures f = m_dialect.objectEditFeatures();
        QVERIFY(f.triggers && f.triggerOrder && f.triggerDefiner && f.events);
        QVERIFY(!f.triggerFunction && !f.triggerEvents && !f.triggerWhen && !f.triggerColumns);
        QVERIFY(!f.triggerStatements && !f.triggerRename && !f.triggerComments);
        owl::TriggerDef t;
        t.schema = u"shop"_s;
        t.table = u"orders"_s;
        t.name = u"stamp"_s;
        t.timing = u"BEFORE"_s;
        t.events = {u"UPDATE"_s};
        t.body = u"SET NEW.updated = NOW();"_s;
        t.definer = u"app@%"_s;
        t.order = u"FOLLOWS"_s;
        t.orderTrigger = u"first"_s;
        owl::TriggerChange change;
        change.before.schema = u"shop"_s;
        change.after = t;
        owl::Result<owl::DdlPlan> plan = m_dialect.triggerChanges(change);
        QVERIFY2(plan, qPrintable(plan ? QString() : plan.error().message));
        QCOMPARE(sql(plan),
                 QStringList{u"CREATE DEFINER = `app`@`%` TRIGGER `shop`.`stamp` BEFORE UPDATE ON "
                             "`shop`.`orders` FOR EACH ROW FOLLOWS `first`\n"
                             "SET NEW.updated = NOW()"_s});
        change.before = t;
        change.after = t;
        QVERIFY(sql(m_dialect.triggerChanges(change)).isEmpty());
        change.after.name = u"stamp_orders"_s;
        change.after.order.clear();
        change.after.definer.clear();
        plan = m_dialect.triggerChanges(change);
        QVERIFY(plan);
        QCOMPARE(sql(plan),
                 (QStringList{u"DROP TRIGGER `shop`.`stamp`"_s,
                              u"CREATE TRIGGER `shop`.`stamp_orders` BEFORE UPDATE ON "
                              "`shop`.`orders` FOR EACH ROW\nSET NEW.updated = NOW()"_s}));
        QVERIFY(plan->steps.first().destructive);
        QVERIFY(plan->steps.first().note.contains(u"old one is gone"_s));
        QVERIFY(!plan->transactional);

        // What MySQL triggers don't have.
        change.after = t;
        change.after.events = {u"INSERT"_s, u"UPDATE"_s};
        QVERIFY(!m_dialect.triggerChanges(change));
        change.after = t;
        change.after.when = u"NEW.x > 0"_s;
        QVERIFY(!m_dialect.triggerChanges(change));
        change.after = t;
        change.after.forEachRow = false;
        QVERIFY(!m_dialect.triggerChanges(change));
        change.after = t;
        change.after.events = {u"TRUNCATE"_s};
        QVERIFY(!m_dialect.triggerChanges(change));
        change.after = t;
        change.after.body.clear();
        QVERIFY(!m_dialect.triggerChanges(change));
        change.after = t;
        change.after.comment = u"x"_s;
        QVERIFY(!m_dialect.triggerChanges(change));
        QVERIFY(!f.triggerInsteadOf);
        change.after = t;
        change.after.timing = u"INSTEAD OF"_s;
        QVERIFY(!m_dialect.triggerChanges(change));

        const owl::ObjectPath database
            = owl::ObjectPath{}.child({.kind = owl::kind::Database, .name = u"shop"_s, .oid = {}});
        // Dropped by name in its database, from the database's group or its table's.
        QCOMPARE(
            sql(m_dialect.dropObject(
                database.child({.kind = owl::kind::Group, .name = owl::group::Tables, .oid = {}})
                    .child({.kind = owl::kind::Table, .name = u"orders"_s, .oid = {}})
                    .child({.kind = owl::kind::Group, .name = owl::group::Triggers, .oid = {}})
                    .child({.kind = owl::kind::Trigger, .name = u"stamp"_s, .oid = {}}),
                false)),
            QStringList{u"DROP TRIGGER `shop`.`stamp`"_s});
        const owl::ObjectPath event
            = database.child({.kind = owl::kind::Group, .name = owl::group::Events, .oid = {}})
                  .child({.kind = owl::kind::Event, .name = u"purge"_s, .oid = {}});
        QCOMPARE(sql(m_dialect.dropObject(event, false)),
                 QStringList{u"DROP EVENT `shop`.`purge`"_s});
        QVERIFY(!m_dialect.dropObject(event, true));
    }

    void eventChanges()
    {
        owl::EventDef e;
        e.schema = u"shop"_s;
        e.name = u"purge"_s;
        e.interval = u"1"_s;
        e.unit = u"DAY"_s;
        e.starts = u"2027-01-01 03:00:00"_s;
        e.comment = u"Old carts"_s;
        e.body = u"DELETE FROM cart WHERE created < NOW() - INTERVAL 30 DAY;"_s;
        owl::EventChange change;
        change.before.schema = u"shop"_s;
        change.after = e;
        owl::Result<owl::DdlPlan> plan = m_dialect.eventChanges(change);
        QVERIFY2(plan, qPrintable(plan ? QString() : plan.error().message));
        QCOMPARE(sql(plan),
                 QStringList{u"CREATE EVENT `shop`.`purge`\n"
                             "ON SCHEDULE EVERY 1 DAY STARTS '2027-01-01 03:00:00'\n"
                             "ON COMPLETION NOT PRESERVE\nENABLE\nCOMMENT 'Old carts'\n"
                             "DO DELETE FROM cart WHERE created < NOW() - INTERVAL 30 DAY"_s});
        // Once, at an expression; kept after it ran, disabled.
        change.after = e;
        change.after.interval.clear();
        change.after.unit.clear();
        change.after.starts.clear();
        change.after.at = u"CURRENT_TIMESTAMP + INTERVAL 1 HOUR"_s;
        change.after.preserve = true;
        change.after.status = u"DISABLED"_s;
        change.after.comment.clear();
        change.after.definer = u"CURRENT_USER"_s;
        QCOMPARE(sql(m_dialect.eventChanges(change)),
                 QStringList{u"CREATE DEFINER = CURRENT_USER EVENT `shop`.`purge`\n"
                             "ON SCHEDULE AT CURRENT_TIMESTAMP + INTERVAL 1 HOUR\n"
                             "ON COMPLETION PRESERVE\nDISABLE\n"
                             "DO DELETE FROM cart WHERE created < NOW() - INTERVAL 30 DAY"_s});
        // A changed event: only what changed, the name with RENAME TO.
        change.before = e;
        change.after = e;
        QVERIFY(sql(m_dialect.eventChanges(change)).isEmpty());
        change.after.name = u"purge_carts"_s;
        change.after.interval = u"1:30"_s;
        change.after.unit = u"HOUR_MINUTE"_s;
        change.after.status = u"REPLICA"_s;
        plan = m_dialect.eventChanges(change);
        QCOMPARE(sql(plan),
                 QStringList{u"ALTER EVENT `shop`.`purge`\n"
                             "ON SCHEDULE EVERY '1:30' HOUR_MINUTE STARTS '2027-01-01 03:00:00'\n"
                             "RENAME TO `shop`.`purge_carts`\nDISABLE ON SLAVE"_s});
        QVERIFY(!plan->steps.first().destructive);
        change.after = e;
        change.after.body = u"DELETE FROM cart"_s;
        change.after.comment.clear();
        QCOMPARE(sql(m_dialect.eventChanges(change)),
                 QStringList{u"ALTER EVENT `shop`.`purge`\nCOMMENT ''\nDO DELETE FROM cart"_s});

        // The checks.
        const auto refused = [&](const std::function<void(owl::EventDef &)> &edit) {
            owl::EventChange c;
            c.before.schema = u"shop"_s;
            c.after = e;
            edit(c.after);
            return !m_dialect.eventChanges(c);
        };
        QVERIFY(refused([](owl::EventDef &d) { d.name.clear(); }));
        QVERIFY(refused([](owl::EventDef &d) { d.body.clear(); }));
        QVERIFY(refused([](owl::EventDef &d) { d.interval.clear(); })); // no schedule
        QVERIFY(refused([](owl::EventDef &d) { d.at = u"2027-01-01"_s; })); // both
        QVERIFY(refused([](owl::EventDef &d) { d.unit = u"FORTNIGHT"_s; }));
        QVERIFY(refused([](owl::EventDef &d) { d.status = u"PAUSED"_s; }));
        QVERIFY(refused([](owl::EventDef &d) {
            d.interval.clear();
            d.at = u"2027-01-01"_s; // with STARTS
        }));
    }

    // MariaDB's sequences (decision 261): CREATE SEQUENCE with a comment, ALTER SEQUENCE with
    // what changed, RENAME TABLE and ALTER TABLE … COMMENT, each committing; no data type or
    // owner; restarted and dropped.
    void sequenceChanges()
    {
        const owl::ObjectEditFeatures f = m_dialect.objectEditFeatures();
        QVERIFY(f.sequences && !f.sequenceTypes && !f.sequenceOwner && !f.types && !f.extensions
                && f.roles && f.users);
        owl::SequenceDef q;
        q.schema = u"shop"_s;
        q.name = u"order_no"_s;
        q.start = u"5"_s;
        q.increment = u"2"_s;
        q.maximum = u"1000"_s;
        q.cache = u"10"_s;
        q.cycle = true;
        q.comment = u"it's"_s;
        owl::SequenceChange change{.before = {}, .after = q};
        change.before.schema = u"shop"_s;
        owl::Result<owl::DdlPlan> plan = m_dialect.sequenceChanges(change);
        QVERIFY(plan && !plan->transactional);
        QCOMPARE(sql(plan),
                 QStringList{u"CREATE SEQUENCE `shop`.`order_no`\nINCREMENT BY 2\nMAXVALUE 1000\n"
                             "START WITH 5\nCACHE 10\nCYCLE\nCOMMENT = 'it''s'"_s});

        change.before = q;
        change.after = q;
        change.after.minimum = u"1"_s;
        change.after.maximum.clear();
        change.after.cycle = false;
        change.after.name = u"order_number"_s;
        change.after.comment.clear();
        QCOMPARE(
            sql(m_dialect.sequenceChanges(change)),
            (QStringList{u"ALTER SEQUENCE `shop`.`order_no`\nMINVALUE 1\nNO MAXVALUE\nNOCYCLE"_s,
                         u"RENAME TABLE `shop`.`order_no` TO `shop`.`order_number`"_s,
                         u"ALTER TABLE `shop`.`order_number` COMMENT = ''"_s}));
        QVERIFY(sql(m_dialect.sequenceChanges({.before = q, .after = q})).isEmpty());
        change.after = q;
        change.after.dataType = u"int"_s;
        QVERIFY(!m_dialect.sequenceChanges(change));
        change.after = q;
        change.after.ownedByTable = u"orders"_s;
        change.after.ownedByColumn = u"no"_s;
        QVERIFY(!m_dialect.sequenceChanges(change));

        const owl::ObjectPath path
            = owl::ObjectPath{}
                  .child({.kind = owl::kind::Database, .name = u"shop"_s, .oid = {}})
                  .child({.kind = owl::kind::Group, .name = owl::group::Sequences, .oid = {}})
                  .child({.kind = owl::kind::Sequence, .name = u"order_no"_s, .oid = {}});
        QCOMPARE(sql(m_dialect.restartSequence(path, u"50"_s)),
                 QStringList{u"ALTER SEQUENCE `shop`.`order_no` RESTART WITH 50"_s});
        QCOMPARE(sql(m_dialect.dropObject(path, false)),
                 QStringList{u"DROP SEQUENCE `shop`.`order_no`"_s});
        QVERIFY(!m_dialect.dropObject(path, true));
    }

    static owl::AccountFeatures mysql8()
    {
        return {.hosts = true,
                .roles = true,
                .roleHosts = true,
                .defaultRoles = true,
                .singleDefaultRole = false,
                .comments = true,
                .pluginVia = false,
                .revokeAdmin = false,
                .passwordLifetime = true};
    }

    static owl::AccountFeatures mariadb()
    {
        return {.hosts = true,
                .roles = true,
                .roleHosts = false,
                .defaultRoles = true,
                .singleDefaultRole = true,
                .comments = false,
                .pluginVia = true,
                .revokeAdmin = true,
                .passwordLifetime = true};
    }

    static owl::RoleDef account(const QString &name, const QString &host)
    {
        owl::RoleDef r;
        r.name = name;
        r.host = host;
        return r;
    }

    // MySQL users (decision 266): CREATE USER with every clause, the password as typed but
    // shown masked; ALTER USER with what changed, RENAME USER, PASSWORD EXPIRE, roles revoked
    // and granted (admin taken away by revoking and granting again, the default roles set
    // again), SET DEFAULT ROLE … TO; DROP USER.
    void userChangesMySql()
    {
        owl::RoleDef u = account(u"app"_s, u"%"_s);
        u.password = u"s'cret"_s;
        u.authPlugin = u"caching_sha2_password"_s;
        u.locked = true;
        u.passwordLifetime = 90;
        u.maxQueries = 100;
        u.maxUserConnections = 5;
        u.comment = u"The app"_s;
        u.memberOf = {{.role = u"reader@%"_s, .admin = true}};
        u.defaultRoles = {u"reader@%"_s};
        owl::RoleChange change{.before = {}, .after = u, .user = true, .features = mysql8()};
        owl::Result<owl::DdlPlan> plan = m_dialect.roleChanges(change);
        QVERIFY2(plan, plan ? "" : qPrintable(plan.error().message));
        QVERIFY(!plan->transactional);
        QCOMPARE(sql(plan),
                 (QStringList{u"CREATE USER 'app'@'%' IDENTIFIED WITH caching_sha2_password BY "
                              "'s''cret' WITH MAX_QUERIES_PER_HOUR 100 MAX_USER_CONNECTIONS 5 "
                              "ACCOUNT LOCK PASSWORD EXPIRE INTERVAL 90 DAY COMMENT 'The app'"_s,
                              u"GRANT 'reader'@'%' TO 'app'@'%' WITH ADMIN OPTION"_s,
                              u"SET DEFAULT ROLE 'reader'@'%' TO 'app'@'%'"_s}));
        QCOMPARE(plan->steps.first().display,
                 u"CREATE USER 'app'@'%' IDENTIFIED WITH caching_sha2_password BY '•••' WITH "
                 "MAX_QUERIES_PER_HOUR 100 MAX_USER_CONNECTIONS 5 ACCOUNT LOCK PASSWORD EXPIRE "
                 "INTERVAL 90 DAY COMMENT 'The app'"_s);
        QVERIFY(plan->steps.at(1).display.isEmpty());

        // Renamed and moved to localhost, unlocked, never expiring, expired now, a new
        // password; the admin option taken away; a second role.
        owl::RoleDef before = u;
        before.password.clear();
        owl::RoleDef after = before;
        after.name = u"web"_s;
        after.host = u"localhost"_s;
        after.password = u"new"_s;
        after.locked = false;
        after.passwordLifetime = 0;
        after.passwordExpired = true;
        after.maxQueries = 0;
        after.memberOf
            = {{.role = u"reader@%"_s, .admin = false}, {.role = u"writer@%"_s, .admin = false}};
        change = {.before = before, .after = after, .user = true, .features = mysql8()};
        plan = m_dialect.roleChanges(change);
        QVERIFY2(plan, plan ? "" : qPrintable(plan.error().message));
        QCOMPARE(sql(plan),
                 (QStringList{u"RENAME USER 'app'@'%' TO 'web'@'localhost'"_s,
                              u"ALTER USER 'web'@'localhost' IDENTIFIED BY 'new' WITH "
                              "MAX_QUERIES_PER_HOUR 0 ACCOUNT UNLOCK PASSWORD EXPIRE NEVER"_s,
                              u"ALTER USER 'web'@'localhost' PASSWORD EXPIRE"_s,
                              u"REVOKE 'reader'@'%' FROM 'web'@'localhost'"_s,
                              u"GRANT 'reader'@'%' TO 'web'@'localhost'"_s,
                              u"GRANT 'writer'@'%' TO 'web'@'localhost'"_s,
                              u"SET DEFAULT ROLE 'reader'@'%' TO 'web'@'localhost'"_s}));
        QCOMPARE(plan->steps.at(1).display,
                 u"ALTER USER 'web'@'localhost' IDENTIFIED BY '•••' WITH MAX_QUERIES_PER_HOUR 0 "
                 "ACCOUNT UNLOCK PASSWORD EXPIRE NEVER"_s);

        // Nothing changed: nothing to run. No default roles: NONE.
        QVERIFY(sql(m_dialect.roleChanges(
                        {.before = before, .after = before, .user = true, .features = mysql8()}))
                    .isEmpty());
        after = before;
        after.defaultRoles.clear();
        QCOMPARE(sql(m_dialect.roleChanges(
                     {.before = before, .after = after, .user = true, .features = mysql8()})),
                 QStringList{u"SET DEFAULT ROLE NONE TO 'app'@'%'"_s});

        // A plugin without a password would empty it (but a socket one), an expiry ends only
        // with a new password, a default role must be granted, a user needs a host.
        const auto refused = [&](auto &&edit) {
            owl::RoleDef a = before;
            edit(a);
            return !m_dialect.roleChanges(
                {.before = before, .after = a, .user = true, .features = mysql8()});
        };
        QVERIFY(refused([](owl::RoleDef &a) { a.authPlugin = u"sha256_password"_s; }));
        QVERIFY(!refused([](owl::RoleDef &a) { a.authPlugin = u"auth_socket"_s; }));
        QVERIFY(refused([](owl::RoleDef &a) { a.defaultRoles = {u"writer@%"_s}; }));
        QVERIFY(refused([](owl::RoleDef &a) { a.host.clear(); }));
        QVERIFY(refused([](owl::RoleDef &a) { a.maxUpdates = -1; }));
        owl::RoleDef expired = before;
        expired.passwordExpired = true;
        owl::RoleDef unexpired = expired;
        unexpired.passwordExpired = false;
        QVERIFY(!m_dialect.roleChanges(
            {.before = expired, .after = unexpired, .user = true, .features = mysql8()}));

        QCOMPARE(sql(m_dialect.dropRole(before, true, mysql8(), {}, false)),
                 QStringList{u"DROP USER 'app'@'%'"_s});
        QVERIFY(m_dialect.dropRole(before, true, mysql8(), {}, false)->steps.first().destructive);
        QVERIFY(!m_dialect.dropRole(before, true, mysql8(), u"root@%"_s, false));
    }

    // MySQL 8 roles: CREATE ROLE 'r'@'%', a comment through ALTER USER, members granted; no
    // rename. MySQL 5.7: no roles, no comment, no default roles.
    void roleChangesMySql()
    {
        owl::RoleDef r = account(u"reader"_s, u"%"_s);
        r.comment = u"Reads"_s;
        r.memberOf = {{.role = u"base@%"_s, .admin = false}};
        r.members = {{.role = u"app@localhost"_s, .admin = true}};
        owl::Result<owl::DdlPlan> plan = m_dialect.roleChanges(
            {.before = {}, .after = r, .user = false, .features = mysql8()});
        QVERIFY2(plan, plan ? "" : qPrintable(plan.error().message));
        QCOMPARE(sql(plan),
                 (QStringList{u"CREATE ROLE 'reader'@'%'"_s,
                              u"ALTER USER 'reader'@'%' COMMENT 'Reads'"_s,
                              u"GRANT 'base'@'%' TO 'reader'@'%'"_s,
                              u"GRANT 'reader'@'%' TO 'app'@'localhost' WITH ADMIN "
                              "OPTION"_s}));
        owl::RoleDef renamed = r;
        renamed.name = u"readers"_s;
        QVERIFY(!m_dialect.roleChanges(
            {.before = r, .after = renamed, .user = false, .features = mysql8()}));
        QCOMPARE(sql(m_dialect.dropRole(r, false, mysql8(), {}, false)),
                 QStringList{u"DROP ROLE 'reader'@'%'"_s});

        owl::AccountFeatures mysql57 = mysql8();
        mysql57.roles = mysql57.roleHosts = mysql57.defaultRoles = mysql57.comments = false;
        owl::RoleDef u = account(u"app"_s, u"%"_s);
        u.comment = u"x"_s;
        QVERIFY(
            !m_dialect.roleChanges({.before = {}, .after = u, .user = true, .features = mysql57}));
        u.comment.clear();
        u.memberOf = {{.role = u"reader@%"_s, .admin = false}};
        u.defaultRoles = {u"reader@%"_s};
        QVERIFY(
            !m_dialect.roleChanges({.before = {}, .after = u, .user = true, .features = mysql57}));
    }

    // MariaDB: IDENTIFIED VIA plugin USING PASSWORD(…), roles without a host, REVOKE ADMIN
    // OPTION FOR, one default role SET … FOR the user; a role's member may be a role.
    // Privileges (decision 269): granted after CREATE USER, per object and in the order given,
    // GRANT OPTION one among them; revoked before granted; a MariaDB role without a host; the
    // checks.
    void privilegeChanges()
    {
        using owl::PrivilegeGrant;
        using owl::PrivilegeObject;
        const PrivilegeObject server{
            .kind = u"global"_s, .schema = {}, .name = {}, .arguments = {}};
        const PrivilegeObject db{
            .kind = u"database"_s, .schema = {}, .name = u"shop"_s, .arguments = {}};
        const PrivilegeObject table{
            .kind = u"table"_s, .schema = u"shop"_s, .name = u"or`ders"_s, .arguments = {}};
        const PrivilegeObject view{
            .kind = u"view"_s, .schema = u"shop"_s, .name = u"recent"_s, .arguments = {}};
        const PrivilegeObject fn{
            .kind = u"function"_s, .schema = u"shop"_s, .name = u"total"_s, .arguments = {}};
        const PrivilegeObject proc{
            .kind = u"procedure"_s, .schema = u"shop"_s, .name = u"close"_s, .arguments = {}};
        const auto grant = [](const PrivilegeObject &o, const QString &p) {
            return PrivilegeGrant{.object = o, .privilege = p, .grantOption = false};
        };
        owl::RoleDef u = account(u"app"_s, u"%"_s);
        u.privileges = {grant(server, u"PROCESS"_s),    grant(server, u"BACKUP_ADMIN"_s),
                        grant(db, u"SELECT"_s),         grant(db, u"INSERT"_s),
                        grant(db, u"GRANT OPTION"_s),   grant(table, u"UPDATE"_s),
                        grant(view, u"SELECT"_s),       grant(fn, u"EXECUTE"_s),
                        grant(proc, u"ALTER ROUTINE"_s)};
        owl::RoleChange change{.before = {}, .after = u, .user = true, .features = mysql8()};
        owl::Result<owl::DdlPlan> plan = m_dialect.roleChanges(change);
        QVERIFY2(plan, qPrintable(plan ? QString() : plan.error().toString()));
        QVERIFY(!plan->transactional);
        QCOMPARE(sql(plan),
                 (QStringList{u"CREATE USER 'app'@'%'"_s,
                              u"GRANT PROCESS, BACKUP_ADMIN ON *.* TO 'app'@'%'"_s,
                              u"GRANT SELECT, INSERT, GRANT OPTION ON `shop`.* TO 'app'@'%'"_s,
                              u"GRANT UPDATE ON `shop`.`or``ders` TO 'app'@'%'"_s,
                              u"GRANT SELECT ON `shop`.`recent` TO 'app'@'%'"_s,
                              u"GRANT EXECUTE ON FUNCTION `shop`.`total` TO 'app'@'%'"_s,
                              u"GRANT ALTER ROUTINE ON PROCEDURE `shop`.`close` TO 'app'@'%'"_s}));

        // As read: nothing to do; then revoked (the grant option too) and granted.
        change = {.before = u, .after = u, .user = true, .features = mysql8()};
        QVERIFY(sql(m_dialect.roleChanges(change)).isEmpty());
        change.after.privileges
            = {grant(server, u"PROCESS"_s), grant(db, u"SELECT"_s), grant(db, u"DELETE"_s),
               grant(table, u"UPDATE"_s), grant(table, u"GRANT OPTION"_s)};
        QCOMPARE(sql(m_dialect.roleChanges(change)),
                 (QStringList{u"REVOKE BACKUP_ADMIN ON *.* FROM 'app'@'%'"_s,
                              u"REVOKE INSERT, GRANT OPTION ON `shop`.* FROM 'app'@'%'"_s,
                              u"REVOKE SELECT ON `shop`.`recent` FROM 'app'@'%'"_s,
                              u"REVOKE EXECUTE ON FUNCTION `shop`.`total` FROM 'app'@'%'"_s,
                              u"REVOKE ALTER ROUTINE ON PROCEDURE `shop`.`close` FROM 'app'@'%'"_s,
                              u"GRANT DELETE ON `shop`.* TO 'app'@'%'"_s,
                              u"GRANT GRANT OPTION ON `shop`.`or``ders` TO 'app'@'%'"_s}));

        // A MariaDB role: no host.
        owl::RoleDef role;
        role.name = u"readers"_s;
        owl::RoleDef granted = role;
        granted.privileges = {grant(db, u"SELECT"_s)};
        QCOMPARE(sql(m_dialect.roleChanges(
                     {.before = role, .after = granted, .user = false, .features = mariadb()})),
                 QStringList{u"GRANT SELECT ON `shop`.* TO 'readers'"_s});

        // Refused: a per-privilege grant option, a default privilege, an object without its
        // names, a kind that takes none here.
        const auto refused = [&](const std::function<void(owl::RoleDef &)> &edit) {
            owl::RoleChange c{.before = u, .after = u, .user = true, .features = mysql8()};
            edit(c.after);
            return !m_dialect.roleChanges(c);
        };
        QVERIFY(refused([&](owl::RoleDef &x) {
            x.privileges << PrivilegeGrant{
                .object = db, .privilege = u"DROP"_s, .grantOption = true};
        }));
        QVERIFY(refused([](owl::RoleDef &x) {
            x.defaultPrivileges << owl::DefaultPrivilege{.owner = u"root"_s,
                                                         .schema = {},
                                                         .objects = u"tables"_s,
                                                         .privilege = u"SELECT"_s,
                                                         .grantOption = false};
        }));
        QVERIFY(refused([&](owl::RoleDef &x) {
            PrivilegeObject bare = table;
            bare.schema.clear();
            x.privileges << grant(bare, u"SELECT"_s);
        }));
        QVERIFY(refused([&](owl::RoleDef &x) {
            x.privileges << grant(
                PrivilegeObject{
                    .kind = u"sequence"_s, .schema = u"shop"_s, .name = u"s"_s, .arguments = {}},
                u"SELECT"_s);
        }));
    }

    void accountChangesMariaDb()
    {
        owl::RoleDef u = account(u"app"_s, u"%"_s);
        u.password = u"pw"_s;
        u.authPlugin = u"ed25519"_s;
        u.memberOf = {{.role = u"reader"_s, .admin = true}};
        u.defaultRoles = {u"reader"_s};
        owl::Result<owl::DdlPlan> plan = m_dialect.roleChanges(
            {.before = {}, .after = u, .user = true, .features = mariadb()});
        QVERIFY2(plan, plan ? "" : qPrintable(plan.error().message));
        QCOMPARE(sql(plan),
                 (QStringList{u"CREATE USER 'app'@'%' IDENTIFIED VIA ed25519 USING "
                              "PASSWORD('pw')"_s,
                              u"GRANT 'reader' TO 'app'@'%' WITH ADMIN OPTION"_s,
                              u"SET DEFAULT ROLE 'reader' FOR 'app'@'%'"_s}));
        QCOMPARE(plan->steps.first().display,
                 u"CREATE USER 'app'@'%' IDENTIFIED VIA ed25519 USING PASSWORD('•••')"_s);
        owl::RoleDef before = u;
        before.password.clear();
        owl::RoleDef after = before;
        after.memberOf = {{.role = u"reader"_s, .admin = false}};
        after.defaultRoles.clear();
        QCOMPARE(sql(m_dialect.roleChanges(
                     {.before = before, .after = after, .user = true, .features = mariadb()})),
                 (QStringList{u"REVOKE ADMIN OPTION FOR 'reader' FROM 'app'@'%'"_s,
                              u"SET DEFAULT ROLE NONE FOR 'app'@'%'"_s}));
        after.memberOf << owl::RoleMembership{.role = u"writer"_s, .admin = false};
        after.defaultRoles = {u"reader"_s, u"writer"_s};
        QVERIFY(!m_dialect.roleChanges(
            {.before = before, .after = after, .user = true, .features = mariadb()}));
        owl::RoleDef comment = before;
        comment.comment = u"x"_s;
        QVERIFY(!m_dialect.roleChanges(
            {.before = before, .after = comment, .user = true, .features = mariadb()}));

        owl::RoleDef r = account(u"reader"_s, {});
        r.members = {{.role = u"app@%"_s, .admin = false}, {.role = u"auditor"_s, .admin = false}};
        QCOMPARE(sql(m_dialect.roleChanges(
                     {.before = {}, .after = r, .user = false, .features = mariadb()})),
                 (QStringList{u"CREATE ROLE 'reader'"_s, u"GRANT 'reader' TO 'app'@'%'"_s,
                              u"GRANT 'reader' TO 'auditor'"_s}));
        owl::RoleDef hosted = r;
        hosted.host = u"%"_s;
        QVERIFY(!m_dialect.roleChanges(
            {.before = {}, .after = hosted, .user = false, .features = mariadb()}));
        QCOMPARE(sql(m_dialect.dropRole(r, false, mariadb(), {}, false)),
                 QStringList{u"DROP ROLE 'reader'"_s});
    }
};

QTEST_GUILESS_MAIN(TestMySqlDialect)
#include "tst_mysql_dialect.moc"
