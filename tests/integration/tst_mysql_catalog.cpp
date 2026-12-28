// SPDX-License-Identifier: GPL-3.0-or-later
// The MySQL / MariaDB catalog on a fixture database (owl_cat): every tree level, TableDef details
// (defaults as SQL expressions on both flavours, prefix indexes, generated columns, checks where
// supported) and DDL — the table DDL is executed again in another database to prove it is valid.
#include "mysqldriver.h"
#include "testserver.h"

#include <QTest>

using namespace Qt::StringLiterals;
using namespace owl;

namespace {

ObjectRef ref(QLatin1StringView k, const QString &name)
{
    return {.kind = k, .name = name, .oid = {}};
}

QStringList names(const QList<ObjectNode> &nodes)
{
    QStringList out;
    for (const ObjectNode &n : nodes)
        out << n.ref.name;
    return out;
}

const ObjectNode *byName(const QList<ObjectNode> &&nodes, const QString &name) = delete;
const ObjectNode *byName(const QList<ObjectNode> &nodes, const QString &name)
{
    for (const ObjectNode &n : nodes) {
        if (n.ref.name == name)
            return &n;
    }
    return nullptr;
}

const QStringList fixture{
    u"DROP DATABASE IF EXISTS owl_cat"_s,
    u"DROP DATABASE IF EXISTS owl_cat2"_s,
    u"CREATE DATABASE owl_cat CHARACTER SET utf8mb4"_s,
    u"CREATE TABLE owl_cat.customer (id INT AUTO_INCREMENT PRIMARY KEY, "
    u"email VARCHAR(100) NOT NULL UNIQUE COMMENT 'Login', name VARCHAR(50) DEFAULT 'anon', "
    u"score DECIMAL(5,2) DEFAULT 1.50, created DATETIME DEFAULT CURRENT_TIMESTAMP, "
    u"KEY customer_name (name(10)), CONSTRAINT email_check CHECK (CHAR_LENGTH(email) > 3)) "
    u"ENGINE = InnoDB COMMENT = 'People'"_s,
    u"CREATE TABLE owl_cat.orders (customer_id INT NOT NULL, line INT NOT NULL, "
    u"amount DECIMAL(10,2), total DECIMAL(12,2) AS (amount * 1.2) STORED, "
    u"PRIMARY KEY (customer_id, line), CONSTRAINT orders_customer FOREIGN KEY (customer_id) "
    u"REFERENCES owl_cat.customer (id) ON DELETE CASCADE) ENGINE = InnoDB"_s,
    u"CREATE VIEW owl_cat.big_orders AS SELECT customer_id, amount FROM owl_cat.orders "
    u"WHERE amount > 100"_s,
    u"CREATE FUNCTION owl_cat.add_one(x INT) RETURNS INT DETERMINISTIC RETURN x + 1"_s,
    u"CREATE PROCEDURE owl_cat.noop() BEGIN SELECT 1; END"_s,
    u"CREATE TRIGGER owl_cat.customer_touch BEFORE UPDATE ON owl_cat.customer FOR EACH ROW "
    u"SET NEW.name = TRIM(NEW.name)"_s,
    u"CREATE EVENT owl_cat.cleanup ON SCHEDULE EVERY 1 DAY "
    u"DO DELETE FROM owl_cat.orders WHERE amount < 0"_s,
};

} // namespace

class TestMySqlCatalog : public QObject
{
    Q_OBJECT

    test::TestServer m_server = test::testServer("OWL_TEST_MYSQL_URL", u"mysql"_s);
    mysql::MySqlDriver m_driver;
    std::unique_ptr<IConnection> m_conn;
    bool m_checks = false; // CHECK constraints reported (MySQL 8.0.16+, MariaDB)
    bool m_expressionDefaults = false; // DEFAULT (expr) (MySQL 8.0.13+)
    bool m_mariaDb = false;

    void exec(const QString &sql)
    {
        Statement s;
        s.sql = sql;
        Result<std::unique_ptr<IResultCursor>> c = m_conn->execute(s, {});
        QVERIFY2(c, qPrintable(sql + u": "_s + (c ? QString() : c.error().toString())));
        (*c)->close();
    }

    ICatalog &cat() { return m_conn->catalog(); }
    ObjectPath dbPath() const { return ObjectPath{}.child(ref(kind::Database, u"owl_cat"_s)); }
    ObjectPath groupPath(QLatin1StringView group) const
    {
        return dbPath().child(ref(kind::Group, group));
    }
    ObjectPath tablePath(const QString &name) const
    {
        return groupPath(group::Tables).child(ref(kind::Table, name));
    }

    // Runs a structure edit's plan as the structure tab does (decision 212).
    void applyPlan(const TableChange &change)
    {
        const Result<DdlPlan> plan = m_driver.dialect().tableChanges(change);
        QVERIFY2(plan, qPrintable(plan ? QString() : plan.error().toString()));
        QVERIFY(!plan->steps.isEmpty());
        if (plan->transactional)
            exec(m_driver.dialect().beginTransactionSql());
        for (const DdlStep &step : plan->steps)
            exec(step.sql);
        if (plan->transactional)
            exec(u"COMMIT"_s);
    }

    // Runs a plan as the object editor does (decision 254).
    void runPlan(const Result<DdlPlan> &plan)
    {
        QVERIFY2(plan, qPrintable(plan ? QString() : plan.error().toString()));
        QVERIFY(!plan->steps.isEmpty());
        if (plan->transactional)
            exec(m_driver.dialect().beginTransactionSql());
        for (const DdlStep &step : plan->steps)
            exec(step.sql);
        if (plan->transactional)
            exec(u"COMMIT"_s);
    }

    ObjectPath viewPath(const QString &name) const
    {
        return groupPath(group::Views).child(ref(kind::View, name));
    }

    static QStringList columnNames(const TableDef &table)
    {
        QStringList out;
        for (const ColumnDef &c : table.columns)
            out << c.name;
        return out;
    }

    // The catalog's own definition, planned back against itself, is no change at all: what it
    // reports round-trips through the dialect.
    // `table` as a new table `name` (decision 216), its keys, indexes and constraints renamed
    // "<name>_…" so they don't clash with the original's.
    static TableChange createAs(const TableDef &table, const QString &name)
    {
        TableChange change;
        change.before.schema = table.schema;
        change.before.kind = table.kind;
        change.after = table;
        change.after.name = name;
        const auto renamed = [&](const QString &item) {
            return name + u'_' + item;
        };
        if (!change.after.primaryKeyName.isEmpty() && change.after.primaryKeyName != u"PRIMARY")
            change.after.primaryKeyName = renamed(change.after.primaryKeyName);
        for (ConstraintDef &u : change.after.uniques)
            u.name = renamed(u.name);
        for (IndexDef &i : change.after.indexes) {
            if (!i.primary)
                i.name = renamed(i.name);
        }
        for (ForeignKeyDef &fk : change.after.foreignKeys)
            fk.name = renamed(fk.name);
        for (ConstraintDef &c : change.after.checks)
            c.name = renamed(c.name);
        change.origins = QStringList(table.columns.size(), QString());
        change.indexOrigins = QStringList(table.indexes.size(), QString());
        change.uniqueOrigins = QStringList(table.uniques.size(), QString());
        change.foreignKeyOrigins = QStringList(table.foreignKeys.size(), QString());
        change.checkOrigins = QStringList(table.checks.size(), QString());
        return change;
    }

    void verifyRoundTrip(const TableDef &table)
    {
        const Result<DdlPlan> plan = m_driver.dialect().tableChanges(TableChange::unchanged(table));
        QVERIFY2(plan, qPrintable(plan ? QString() : plan.error().toString()));
        QStringList steps;
        for (const DdlStep &step : plan->steps)
            steps << step.sql;
        QVERIFY2(steps.isEmpty(), qPrintable(steps.join(u"; "_s)));
    }

private slots:
    void initTestCase()
    {
        if (!m_server.error.isEmpty())
            QFAIL(qPrintable(m_server.error));
        if (!m_server.skipReason.isEmpty())
            QSKIP(qPrintable(m_server.skipReason));
        m_conn = m_driver.createConnection();
        QVERIFY(m_conn->open(m_server.params));
        const ServerInfo info = m_conn->serverInfo();
        m_checks = info.product == u"MariaDB"_s || info.versionNumber >= 80016;
        m_expressionDefaults = info.product != u"MariaDB"_s && info.versionNumber >= 80013;
        m_mariaDb = info.product == u"MariaDB"_s;
        for (const QString &sql : fixture)
            exec(sql);
    }

    void cleanupTestCase()
    {
        if (m_conn && m_conn->isOpen()) {
            exec(u"DROP DATABASE IF EXISTS owl_cat"_s);
            exec(u"DROP DATABASE IF EXISTS owl_cat2"_s);
            exec(u"DROP DATABASE IF EXISTS owl_find"_s);
            m_conn->close();
        }
    }

    void databasesAndGroups()
    {
        const Result<QList<ObjectNode>> dbs = cat().children({});
        QVERIFY2(dbs, qPrintable(dbs ? QString() : dbs.error().toString()));
        QVERIFY(byName(*dbs, u"owl_cat"_s));
        QVERIFY(byName(*dbs, u"mysql"_s)->isSystem);
        QVERIFY(byName(*dbs, u"information_schema"_s)->isSystem);
        QVERIFY(byName(*dbs, m_server.params.database)->badges.value(u"current"_s).toBool());
        QCOMPARE(byName(*dbs, u"owl_cat"_s)->badges.value(u"charset"_s).toString(), u"utf8mb4"_s);
        // Sequences: MariaDB's.
        QStringList groups{u"tables"_s,     u"views"_s,    u"functions"_s,
                           u"procedures"_s, u"triggers"_s, u"events"_s};
        if (m_mariaDb)
            groups.insert(2, u"sequences"_s);
        QCOMPARE(names(*cat().children(dbPath())), groups);

        const Result<QList<ObjectNode>> tables = cat().children(groupPath(group::Tables));
        QCOMPARE(names(*tables), (QStringList{u"customer"_s, u"orders"_s}));
        QCOMPARE(tables->first().badges.value(u"engine"_s).toString(), u"InnoDB"_s);
        QCOMPARE(tables->first().badges.value(u"comment"_s).toString(), u"People"_s);
        QCOMPARE(names(*cat().children(groupPath(group::Views))), QStringList{u"big_orders"_s});
        QCOMPARE(names(*cat().children(groupPath(group::Functions))), QStringList{u"add_one"_s});
        QCOMPARE(names(*cat().children(groupPath(group::Procedures))), QStringList{u"noop"_s});
        const Result<QList<ObjectNode>> triggers = cat().children(groupPath(group::Triggers));
        QCOMPARE(names(*triggers), QStringList{u"customer_touch"_s});
        QCOMPARE(triggers->first().badges.value(u"table"_s).toString(), u"customer"_s);
        QCOMPARE(names(*cat().children(groupPath(group::Events))), QStringList{u"cleanup"_s});
    }

    void tableGroups()
    {
        const ObjectPath customer = tablePath(u"customer"_s);
        QCOMPARE(names(*cat().children(customer)),
                 (QStringList{u"columns"_s, u"indexes"_s, u"constraints"_s, u"triggers"_s}));
        const Result<QList<ObjectNode>> columns
            = cat().children(customer.child(ref(kind::Group, group::Columns)));
        QCOMPARE(names(*columns),
                 (QStringList{u"id"_s, u"email"_s, u"name"_s, u"score"_s, u"created"_s}));
        QCOMPARE(columns->first().icon, u"key"_s);
        QCOMPARE(names(*cat().children(customer.child(ref(kind::Group, group::Indexes)))),
                 (QStringList{u"PRIMARY"_s, u"customer_name"_s, u"email"_s}));
        const QStringList constraints
            = names(*cat().children(customer.child(ref(kind::Group, group::Constraints))));
        QCOMPARE(constraints.mid(0, 2), (QStringList{u"PRIMARY"_s, u"email"_s}));
        QCOMPARE(constraints.contains(u"email_check"_s), m_checks);
        QCOMPARE(names(*cat().children(customer.child(ref(kind::Group, group::Triggers)))),
                 QStringList{u"customer_touch"_s});
        const ObjectPath view = groupPath(group::Views).child(ref(kind::View, u"big_orders"_s));
        QCOMPARE(names(*cat().children(view)), QStringList{u"columns"_s});
    }

    // Finding objects by name for the command palette (decision 221): tables and views of every
    // database but the system ones, best first, with the tree's paths.
    // Find in database (decision 239): a database's tables and views with their searchable
    // columns in one query (text, ENUM and JSON by default; binary, BIT and spatial never), and
    // the dialect's conditions run against rows, whatever the column's character set.
    void searchableColumns()
    {
        exec(u"DROP DATABASE IF EXISTS owl_find"_s);
        exec(u"CREATE DATABASE owl_find CHARACTER SET utf8mb4"_s);
        exec(u"CREATE TABLE owl_find.notes (id INT, body TEXT, data VARBINARY(8), doc JSON, "
             u"qty INT, mood ENUM('sad', 'happy'), legacy VARCHAR(20) CHARACTER SET latin1, "
             u"flags BIT(4))"_s);
        exec(u"INSERT INTO owl_find.notes VALUES "
             u"(1, 'Alice@Example.com', X'00', '{\"k\": \"Zed\"}', 12, 'happy', 'Caf\u00e9', "
             u"b'1010'), "
             u"(2, '50%_off! deal', NULL, NULL, 7, 'sad', NULL, NULL), "
             u"(3, '\u00c9COLE', NULL, NULL, NULL, NULL, NULL, NULL)"_s);
        exec(u"CREATE VIEW owl_find.bodies AS SELECT body FROM owl_find.notes"_s);

        const ObjectPath db = ObjectPath{}.child(ref(kind::Database, u"owl_find"_s));
        const Result<QList<SearchTable>> tables = cat().searchableColumns(db);
        QVERIFY2(tables, qPrintable(tables ? QString() : tables.error().toString()));
        QStringList seen;
        for (const SearchTable &t : *tables) {
            QStringList columns;
            for (const SearchColumn &c : t.columns)
                columns << c.name + (c.textLike ? u"*"_s : QString());
            seen << t.kind + u':' + t.path.last().name + u'(' + columns.join(u',') + u')';
        }
        QCOMPARE(seen,
                 (QStringList{u"view:bodies(body*)"_s,
                              u"table:notes(id,body*,doc*,qty,mood*,legacy*)"_s}));
        QCOMPARE(tables->at(1).path,
                 db.child(ref(kind::Group, group::Tables)).child(ref(kind::Table, u"notes"_s)));

        // The root: every non-system database.
        const Result<QList<SearchTable>> all = cat().searchableColumns(ObjectPath{});
        QVERIFY(all);
        QStringList databases;
        for (const SearchTable &t : *all)
            databases << t.path.find(kind::Database);
        QVERIFY(databases.contains(u"owl_find"_s));
        QVERIFY(databases.contains(u"owl_cat"_s));
        QVERIFY(!databases.contains(u"mysql"_s));

        const auto count = [this](const QString &column, ValueKind kind, const QString &text,
                                  TextMatch match, bool matchCase) -> qint64 {
            Statement s;
            s.sql = u"SELECT count(*) FROM owl_find.notes WHERE "_s
                + m_driver.dialect().findTextCondition(column, kind, text, match, matchCase);
            Result<std::unique_ptr<IResultCursor>> c = m_conn->execute(s, {});
            if (!c) {
                qWarning() << s.sql << c.error().toString();
                return -1;
            }
            Result<RowBatch> batch = (*c)->fetch(1);
            (*c)->close();
            return batch && batch->rowCount() > 0 ? batch->at(0, 0).toInt() : -1;
        };
        const ValueKind text = ValueKind::Text;
        QCOMPARE(count(u"body"_s, text, u"alice@example"_s, TextMatch::Contains, false), 1);
        QCOMPARE(count(u"body"_s, text, u"alice"_s, TextMatch::Contains, true), 0);
        QCOMPARE(count(u"body"_s, text, u"_"_s, TextMatch::Contains, false), 1);
        QCOMPARE(count(u"body"_s, text, u"50%_o"_s, TextMatch::StartsWith, false), 1);
        QCOMPARE(count(u"body"_s, text, u"\u00e9cole"_s, TextMatch::Exact, false), 1);
        QCOMPARE(count(u"body"_s, text, u"\u00e9cole"_s, TextMatch::Exact, true), 0);
        QCOMPARE(count(u"doc"_s, ValueKind::Json, u"zed"_s, TextMatch::Contains, false), 1);
        QCOMPARE(count(u"qty"_s, ValueKind::Int, u"1"_s, TextMatch::Contains, false), 1);
        QCOMPARE(count(u"qty"_s, ValueKind::Int, u"7"_s, TextMatch::Exact, true), 1);
        QCOMPARE(count(u"mood"_s, text, u"HAPPY"_s, TextMatch::Exact, false), 1);
        QCOMPARE(count(u"legacy"_s, text, u"CAF\u00c9"_s, TextMatch::Exact, false), 1);
        exec(u"DROP DATABASE owl_find"_s);
    }

    void search()
    {
        const auto inFixture = [this](const QString &typed) {
            const Result<QList<FoundObject>> found = cat().search(typed, 50);
            QStringList out;
            if (!found)
                return QStringList{found.error().toString()};
            for (const FoundObject &f : *found) {
                if (f.path.find(kind::Database) == u"owl_cat")
                    out << f.path.last().kind + u':' + f.path.last().name;
            }
            return out;
        };
        QCOMPARE(inFixture(u"ord"_s), (QStringList{u"table:orders"_s, u"view:big_orders"_s}));
        QCOMPARE(inFixture(u"CUST"_s), QStringList{u"table:customer"_s});
        QCOMPARE(inFixture(u"bgo"_s), QStringList{u"view:big_orders"_s});
        QCOMPARE(inFixture(u"b%o"_s), QStringList{});
        const Result<QList<FoundObject>> system = cat().search(u"innodb_table_stats"_s, 50);
        QVERIFY(system);
        QVERIFY(system->isEmpty()); // mysql.* left out

        const Result<QList<FoundObject>> found = cat().search(u"big_orders"_s, 50);
        QVERIFY(found);
        QVERIFY(!found->isEmpty());
        QCOMPARE(found->first().path,
                 groupPath(group::Views).child(ref(kind::View, u"big_orders"_s)));
        QCOMPARE(found->first().icon, iconFor(kind::View));
    }

    // MySQL's own types, with a length where they need one; its index kinds (decision 217).
    void editChoices()
    {
        const Result<EditChoices> choices = cat().editChoices(dbPath());
        QVERIFY(choices);
        QVERIFY(choices->types.contains(u"int"_s));
        QVERIFY(choices->types.contains(u"varchar(255)"_s));
        QCOMPARE(choices->indexMethods,
                 (QStringList{u"BTREE"_s, u"HASH"_s, u"FULLTEXT"_s, u"SPATIAL"_s}));
    }

    void tableDefinitions()
    {
        const Result<TableDef> customer = cat().table(tablePath(u"customer"_s));
        QVERIFY2(customer, qPrintable(customer ? QString() : customer.error().toString()));
        QCOMPARE(customer->schema, u"owl_cat"_s);
        QCOMPARE(customer->comment, u"People"_s);
        QCOMPARE(customer->options.value(u"engine"_s).toString(), u"InnoDB"_s);
        QCOMPARE(customer->primaryKeyName, u"PRIMARY"_s);
        QCOMPARE(customer->primaryKey, QStringList{u"id"_s});
        QVERIFY(customer->column(u"id")->autoIncrement);
        QCOMPARE(customer->column(u"id")->kind, ValueKind::Int);
        const ColumnDef *email = customer->column(u"email");
        QCOMPARE(email->type, u"varchar(100)"_s);
        QVERIFY(!email->nullable);
        QCOMPARE(email->comment, u"Login"_s);
        // Defaults are SQL expressions on both flavours.
        QCOMPARE(customer->column(u"name")->defaultExpr, u"'anon'"_s);
        QCOMPARE(customer->column(u"score")->defaultExpr, u"1.50"_s);
        QCOMPARE(customer->column(u"score")->kind, ValueKind::Decimal);
        QVERIFY(customer->column(u"created")
                    ->defaultExpr.contains(u"current_timestamp"_s, Qt::CaseInsensitive));
        QVERIFY(customer->column(u"email")->defaultExpr.isEmpty());
        QCOMPARE(customer->uniques.size(), 1);
        QCOMPARE(customer->uniques.first().columns, QStringList{u"email"_s});
        const auto prefix
            = std::find_if(customer->indexes.cbegin(), customer->indexes.cend(),
                           [](const IndexDef &i) { return i.name == u"customer_name"; });
        QCOMPARE(prefix->columns, QStringList{u"name(10)"_s});
        QCOMPARE(prefix->method, u"BTREE"_s);
        QCOMPARE(customer->checks.size(), m_checks ? 1 : 0);
        if (m_checks)
            QVERIFY(customer->checks.first().expression.contains(u"char_length"_s,
                                                                 Qt::CaseInsensitive));
        QCOMPARE(customer->triggers.size(), 1);
        QCOMPARE(customer->triggers.first().timing, u"BEFORE"_s);
        QCOMPARE(customer->triggers.first().events, QStringList{u"UPDATE"_s});

        const Result<TableDef> orders = cat().table(tablePath(u"orders"_s));
        QVERIFY(orders);
        QCOMPARE(orders->primaryKey, (QStringList{u"customer_id"_s, u"line"_s}));
        QVERIFY(orders->column(u"total")->generatedExpr.contains(u"amount"_s));
        QVERIFY(orders->column(u"total")->defaultExpr.isEmpty());
        QCOMPARE(orders->foreignKeys.size(), 1);
        const ForeignKeyDef &fk = orders->foreignKeys.first();
        QCOMPARE(fk.name, u"orders_customer"_s);
        QCOMPARE(fk.refSchema, u"owl_cat"_s);
        QCOMPARE(fk.refTable, u"customer"_s);
        QCOMPARE(fk.refColumns, QStringList{u"id"_s});
        QCOMPARE(fk.onDelete, u"CASCADE"_s);
        QVERIFY(fk.onUpdate == u"RESTRICT"_s || fk.onUpdate == u"NO ACTION"_s);

        const Result<TableDef> view
            = cat().table(groupPath(group::Views).child(ref(kind::View, u"big_orders"_s)));
        QCOMPARE(view->kind, QString(kind::View));
        QCOMPARE(view->columns.size(), 2);
        QVERIFY(!cat().table(tablePath(u"missing"_s)));
    }

    void ddl()
    {
        const Result<QString> customer = cat().ddl(tablePath(u"customer"_s));
        QVERIFY2(customer, qPrintable(customer ? QString() : customer.error().toString()));
        QVERIFY(customer->startsWith(u"CREATE TABLE `customer`"_s));
        // Triggers: MySQL 8 normalizes the text, 5.7 and MariaDB keep it as written.
        QVERIFY2(customer->contains(u"customer_touch"_s)
                     && customer->contains(u"BEFORE UPDATE ON"_s),
                 qPrintable(*customer));

        // Valid DDL: create the table again in another database (the trigger names owl_cat).
        exec(u"CREATE DATABASE owl_cat2"_s);
        exec(u"USE owl_cat2"_s);
        const QList<StatementSpan> statements = m_driver.dialect().split(*customer);
        QCOMPARE(statements.size(), 2);
        exec(statements.first().in(*customer).toString());
        exec(u"USE `%1`"_s.arg(m_server.params.database));

        QVERIFY(cat()
                    .ddl(groupPath(group::Views).child(ref(kind::View, u"big_orders"_s)))
                    ->contains(u"VIEW `owl_cat`.`big_orders` AS"_s));
        QVERIFY(cat()
                    .ddl(groupPath(group::Functions).child(ref(kind::Function, u"add_one"_s)))
                    ->contains(u"FUNCTION `add_one`"_s));
        QVERIFY(cat()
                    .ddl(groupPath(group::Procedures).child(ref(kind::Procedure, u"noop"_s)))
                    ->contains(u"PROCEDURE `noop`"_s));
        QVERIFY(cat()
                    .ddl(groupPath(group::Events).child(ref(kind::Event, u"cleanup"_s)))
                    ->contains(u"EVENT `cleanup`"_s));
        QVERIFY(cat()
                    .ddl(groupPath(group::Triggers).child(ref(kind::Trigger, u"customer_touch"_s)))
                    ->contains(u"customer_touch"_s));
        QVERIFY(cat().ddl(dbPath())->startsWith(u"CREATE DATABASE `owl_cat`"_s));

        const ObjectPath customerPath = tablePath(u"customer"_s);
        QCOMPARE(*cat().ddl(customerPath.child(ref(kind::Group, group::Indexes))
                                .child(ref(kind::Index, u"customer_name"_s))),
                 u"CREATE INDEX `customer_name` ON `owl_cat`.`customer` (`name`(10));\n"_s);
        QCOMPARE(*cat().ddl(tablePath(u"orders"_s)
                                .child(ref(kind::Group, group::Constraints))
                                .child(ref(kind::Constraint, u"orders_customer"_s))),
                 u"ALTER TABLE `owl_cat`.`orders` ADD CONSTRAINT `orders_customer` FOREIGN KEY "
                 u"(`customer_id`) REFERENCES `owl_cat`.`customer` (`id`) ON UPDATE "_s
                     + cat().table(tablePath(u"orders"_s))->foreignKeys.first().onUpdate
                     + u" ON DELETE CASCADE;\n"_s);
        QVERIFY(!cat().ddl(customerPath.child(ref(kind::Group, group::Columns))));
    }

    // Structure editing (decision 212): one ALTER TABLE drops, renames, adds and moves columns
    // (ON UPDATE and expression defaults restated as they were), renames and comments the table.
    // Views for their editor (decision 254): read with check option, definer, SQL security and
    // algorithm; created, renamed and replaced (keeping the definer), dropped.
    void views()
    {
        const Result<ViewDef> big = cat().view(viewPath(u"big_orders"_s));
        QVERIFY2(big, qPrintable(big ? QString() : big.error().toString()));
        QCOMPARE(big->schema, u"owl_cat"_s);
        QVERIFY(big->query.contains(u"amount"_s));
        QCOMPARE(big->columns.size(), 2);
        QVERIFY(big->definer.contains(u'@'));
        QCOMPARE(big->sqlSecurity, u"DEFINER"_s);
        QCOMPARE(big->algorithm, u"UNDEFINED"_s);
        QVERIFY(big->checkOption.isEmpty());
        QVERIFY(!cat().view(tablePath(u"customer"_s)));

        const IDialect &dialect = m_driver.dialect();
        ViewDef fresh;
        fresh.schema = u"owl_cat"_s;
        fresh.name = u"owl_v"_s;
        fresh.query = u"SELECT id, email FROM owl_cat.customer"_s;
        fresh.algorithm = u"MERGE"_s;
        fresh.sqlSecurity = u"INVOKER"_s;
        fresh.checkOption = u"LOCAL"_s;
        ViewChange change;
        change.before.schema = u"owl_cat"_s;
        change.after = fresh;
        runPlan(dialect.viewChanges(change));
        Result<ViewDef> read = cat().view(viewPath(u"owl_v"_s));
        QVERIFY2(read, qPrintable(read ? QString() : read.error().toString()));
        QCOMPARE(read->algorithm, u"MERGE"_s);
        QCOMPARE(read->sqlSecurity, u"INVOKER"_s);
        QCOMPARE(read->checkOption, u"LOCAL"_s);
        QCOMPARE(read->columns.size(), 2);
        const QString definer = read->definer;
        QVERIFY(!definer.isEmpty());

        change = ViewChange{.before = *read, .after = *read, .recreate = false};
        change.after.name = u"owl_v2"_s;
        change.after.query = u"SELECT id FROM owl_cat.customer"_s;
        change.after.checkOption.clear();
        runPlan(dialect.viewChanges(change));
        QVERIFY(!cat().view(viewPath(u"owl_v"_s)));
        read = cat().view(viewPath(u"owl_v2"_s));
        QVERIFY(read);
        QCOMPARE(read->columns.size(), 1);
        QVERIFY(read->checkOption.isEmpty());
        QCOMPARE(read->definer, definer);

        runPlan(dialect.dropObject(viewPath(u"owl_v2"_s), false));
        QVERIFY(!cat().view(viewPath(u"owl_v2"_s)));
    }

    // What a view uses and what uses it, from VIEW_TABLE_USAGE (MySQL 8.0.13+; decision 256).
    // Functions and procedures (decision 257): read, recreated from what was read, changed in
    // place (ALTER) and by drop and create, dropped.
    // Triggers (decision 259): read from the database's group and the table's, with the order
    // as FOLLOWS the one before; planned against themselves no change; copied and read back
    // equal; renamed (dropped and created); their table as what they use. Events: read, created
    // once at a time, altered (renamed, recurring, disabled on replicas), dropped.
    // MariaDB's sequences (decision 261): listed apart from the tables, read, planned against
    // themselves, copied, changed, renamed, commented, restarted and dropped.
    void sequences()
    {
        if (!m_mariaDb)
            QSKIP("Sequences are MariaDB's");
        const IDialect &dialect = m_driver.dialect();
        exec(u"CREATE SEQUENCE owl_cat.seq_a START WITH 5 INCREMENT BY 2 MAXVALUE 1000 CACHE 10 "
             "CYCLE COMMENT = 'Tickets'"_s);
        exec(u"SELECT NEXTVAL(owl_cat.seq_a)"_s);
        const ObjectPath sequences = groupPath(group::Sequences);
        const Result<QList<ObjectNode>> nodes = cat().children(sequences);
        QVERIFY2(nodes, qPrintable(nodes ? QString() : nodes.error().toString()));
        QCOMPARE(names(*nodes), QStringList{u"seq_a"_s});
        QCOMPARE(nodes->first().badges.value(u"comment"_s).toString(), u"Tickets"_s);
        QVERIFY(!names(*cat().children(groupPath(group::Tables))).contains(u"seq_a"_s));

        const ObjectPath a = sequences.child(ref(kind::Sequence, u"seq_a"_s));
        Result<SequenceDef> q = cat().sequence(a);
        QVERIFY2(q, qPrintable(q ? QString() : q.error().toString()));
        QCOMPARE(q->schema, u"owl_cat"_s);
        QVERIFY(q->dataType.isEmpty());
        QCOMPARE(q->start, u"5"_s);
        QCOMPARE(q->increment, u"2"_s);
        QCOMPARE(q->minimum, u"1"_s);
        QCOMPARE(q->maximum, u"1000"_s);
        QCOMPARE(q->cache, u"10"_s);
        QVERIFY(q->cycle);
        QCOMPARE(q->comment, u"Tickets"_s);
        QCOMPARE(q->nextNotCached, u"25"_s); // 5, then ten cached
        QVERIFY(cat().ddl(a)->startsWith(u"CREATE SEQUENCE `seq_a`"_s));
        const Result<QList<DependencyDef>> uses = cat().dependencies(a);
        QVERIFY(uses && uses->isEmpty());

        QVERIFY(dialect.sequenceChanges({.before = *q, .after = *q})->steps.isEmpty());
        SequenceDef copy = *q;
        copy.name = u"seq_copy"_s;
        copy.nextNotCached = u"5"_s; // where a new one starts
        SequenceChange create;
        create.before.schema = copy.schema;
        create.after = copy;
        runPlan(dialect.sequenceChanges(create));
        const ObjectPath copyPath = sequences.child(ref(kind::Sequence, u"seq_copy"_s));
        Result<SequenceDef> back = cat().sequence(copyPath);
        QVERIFY2(back, qPrintable(back ? QString() : back.error().toString()));
        QCOMPARE(*back, copy);
        runPlan(dialect.dropObject(copyPath, false));

        SequenceChange change{.before = *q, .after = *q};
        change.after.minimum = u"3"_s;
        change.after.maximum.clear();
        change.after.cycle = false;
        change.after.name = u"seq_b"_s;
        change.after.comment = u"Renamed"_s;
        runPlan(dialect.sequenceChanges(change));
        const ObjectPath b = sequences.child(ref(kind::Sequence, u"seq_b"_s));
        Result<SequenceDef> changed = cat().sequence(b);
        QVERIFY2(changed, qPrintable(changed ? QString() : changed.error().toString()));
        QCOMPARE(changed->minimum, u"3"_s);
        QCOMPARE(changed->maximum, u"9223372036854775806"_s);
        QVERIFY(!changed->cycle);
        QCOMPARE(changed->comment, u"Renamed"_s);

        runPlan(dialect.restartSequence(b, u"500"_s));
        QCOMPARE(cat().sequence(b)->nextNotCached, u"500"_s);
        runPlan(dialect.dropObject(b, false));
        QVERIFY(cat().children(sequences)->isEmpty());
    }

    // Users and roles (decision 266): the Users and Roles groups after the databases, a role
    // and a user created with the dialect's plans and read back, the user logging in with its
    // password once unlocked, what runs as it, its DDL without a password, the admin option
    // taken away with its default role kept, renamed, dropped.
    // Privileges (decision 269): each level's choices, a user granted on the server, a
    // database (with GRANT OPTION), a table, a view and a routine, read back equal with its
    // column privileges as lines and ALL PRIVILEGES spread, its DDL, then changed.
    void privileges()
    {
        exec(u"DROP USER IF EXISTS 'owl_cat_priv'@'%'"_s);
        exec(u"DROP DATABASE IF EXISTS owl_cat_privdb"_s);
        exec(u"CREATE DATABASE owl_cat_privdb"_s);
        exec(u"CREATE TABLE owl_cat_privdb.items (id int, note text)"_s);
        exec(u"CREATE VIEW owl_cat_privdb.recent AS SELECT id FROM owl_cat_privdb.items"_s);
        exec(u"CREATE FUNCTION owl_cat_privdb.twice(n int) RETURNS int DETERMINISTIC "
             "RETURN n * 2"_s);
        const ObjectPath users = ObjectPath{}.child(ref(kind::Group, group::Users));
        const Result<EditChoices> choices = cat().editChoices(users);
        QVERIFY2(choices, qPrintable(choices ? QString() : choices.error().toString()));
        QVERIFY(choices->accounts.grantOptionPrivilege);
        const QStringList global = choices->privileges.value(kind::Global);
        QCOMPARE(global.first(), u"SELECT"_s);
        QCOMPARE(global.last(), u"GRANT OPTION"_s);
        QVERIFY(global.contains(u"PROCESS"_s) && !global.contains(u"USAGE"_s));
        QVERIFY(choices->privileges.value(kind::Database).contains(u"CREATE ROUTINE"_s));
        QVERIFY(!choices->privileges.value(kind::Table).contains(u"CREATE ROUTINE"_s));
        QCOMPARE(choices->privileges.value(kind::Function).first(), u"EXECUTE"_s);
        const PrivilegeObject server{
            .kind = u"global"_s, .schema = {}, .name = {}, .arguments = {}};
        const PrivilegeObject db{
            .kind = u"database"_s, .schema = {}, .name = u"owl_cat_privdb"_s, .arguments = {}};
        const PrivilegeObject items{
            .kind = u"table"_s, .schema = u"owl_cat_privdb"_s, .name = u"items"_s, .arguments = {}};
        const PrivilegeObject recent{
            .kind = u"view"_s, .schema = u"owl_cat_privdb"_s, .name = u"recent"_s, .arguments = {}};
        const PrivilegeObject twice{.kind = u"function"_s,
                                    .schema = u"owl_cat_privdb"_s,
                                    .name = u"twice"_s,
                                    .arguments = {}};
        QCOMPARE(choices->privilegeObjects.first(), server);
        for (const PrivilegeObject &o : {db, items, recent, twice})
            QVERIFY(choices->privilegeObjects.contains(o));

        const auto grant = [](const PrivilegeObject &o, const QString &p) {
            return PrivilegeGrant{.object = o, .privilege = p, .grantOption = false};
        };
        RoleDef u;
        u.name = u"owl_cat_priv"_s;
        u.host = u"%"_s;
        u.privileges
            = {grant(server, u"PROCESS"_s),  grant(db, u"SELECT"_s),    grant(db, u"INSERT"_s),
               grant(db, u"GRANT OPTION"_s), grant(items, u"UPDATE"_s), grant(items, u"DELETE"_s),
               grant(recent, u"SELECT"_s),   grant(twice, u"EXECUTE"_s)};
        const AccountFeatures f = choices->accounts;
        const auto &dialect = m_driver.dialect();
        runPlan(dialect.roleChanges({.before = {}, .after = u, .user = true, .features = f}));
        exec(u"GRANT SELECT (note), UPDATE (note, id) ON owl_cat_privdb.items "
             "TO 'owl_cat_priv'@'%'"_s);
        const ObjectPath path = users.child(ref(kind::User, u"owl_cat_priv@%"_s));
        Result<RoleDef> read = cat().role(path);
        QVERIFY2(read, qPrintable(read ? QString() : read.error().toString()));
        // In the tab's order: the server, the database, its tables and views, its routines.
        QCOMPARE(read->privileges, u.privileges);
        QCOMPARE(read->columnPrivileges,
                 (QStringList{u"owl_cat_privdb.items (id): UPDATE"_s,
                              u"owl_cat_privdb.items (note): SELECT, UPDATE"_s}));
        const Result<QString> ddl = cat().ddl(path);
        QVERIFY(ddl);
        QVERIFY2(ddl->contains(u"GRANT EXECUTE ON FUNCTION `owl_cat_privdb`.`twice` TO "
                               "'owl_cat_priv'@'%';"_s),
                 qPrintable(*ddl));

        // ALL PRIVILEGES reads as each of the database's.
        exec(u"GRANT ALL ON owl_cat_privdb.* TO 'owl_cat_priv'@'%'"_s);
        read = cat().role(path);
        QVERIFY(read);
        QStringList onDb;
        for (const PrivilegeGrant &g : read->privileges) {
            if (g.object == db)
                onDb << g.privilege;
        }
        QCOMPARE(onDb, choices->privileges.value(kind::Database));

        // Changed: revoked (GRANT OPTION too) and granted.
        RoleDef changed = *read;
        changed.privileges = {grant(db, u"SELECT"_s), grant(items, u"UPDATE"_s),
                              grant(items, u"GRANT OPTION"_s), grant(twice, u"EXECUTE"_s)};
        runPlan(
            dialect.roleChanges({.before = *read, .after = changed, .user = true, .features = f}));
        read = cat().role(path);
        QVERIFY(read);
        QCOMPARE(read->privileges, changed.privileges);

        exec(u"DROP USER 'owl_cat_priv'@'%'"_s);
        exec(u"DROP DATABASE owl_cat_privdb"_s);
    }

    void accounts()
    {
        const ServerInfo info = m_conn->serverInfo();
        const bool roles = m_mariaDb || info.versionNumber >= 80000;
        const auto account = [](QLatin1StringView k, const QString &name) {
            return ObjectPath{}
                .child(ref(kind::Group, k == kind::User ? group::Users : group::Roles))
                .child(ref(k, name));
        };
        exec(u"DROP USER IF EXISTS 'owl_cat_app'@'%', 'owl_cat_app2'@'%'"_s);
        if (roles)
            exec(m_mariaDb ? u"DROP ROLE IF EXISTS owl_cat_reader"_s
                           : u"DROP ROLE IF EXISTS 'owl_cat_reader'@'%'"_s);

        const Result<QList<ObjectNode>> top = cat().children({});
        QVERIFY(top);
        QCOMPARE(top->at(top->size() - (roles ? 2 : 1)).ref.name, QString(group::Users));
        if (roles)
            QCOMPARE(top->last().ref.name, QString(group::Roles));
        const Result<EditChoices> choices
            = cat().editChoices(ObjectPath{}.child(ref(kind::Group, group::Users)));
        QVERIFY2(choices, qPrintable(choices ? QString() : choices.error().toString()));
        const AccountFeatures f = choices->accounts;
        QVERIFY(f.hosts);
        QCOMPARE(f.roles, roles);
        QCOMPARE(f.pluginVia, m_mariaDb);
        QVERIFY(!choices->authPlugins.isEmpty());
        QVERIFY(choices->users.contains(m_server.params.user + u"@%"_s));
        QVERIFY(!choices->users.contains(u"mysql.sys@localhost"_s)); // the server's own

        const QString reader = m_mariaDb ? u"owl_cat_reader"_s : u"owl_cat_reader@%"_s;
        const auto &dialect = m_driver.dialect();
        if (roles) {
            RoleDef r;
            r.name = u"owl_cat_reader"_s;
            r.host = f.roleHosts ? u"%"_s : QString();
            runPlan(dialect.roleChanges({.before = {}, .after = r, .user = false, .features = f}));
            QVERIFY(names(*cat().children(ObjectPath{}.child(ref(kind::Group, group::Roles))))
                        .contains(reader));
        }
        RoleDef u;
        u.name = u"owl_cat_app"_s;
        u.host = u"%"_s;
        u.password = u"Secret#1"_s;
        u.locked = true;
        u.maxQueries = 1000;
        u.maxUserConnections = 3;
        if (f.passwordLifetime)
            u.passwordLifetime = 30;
        if (f.comments)
            u.comment = u"The app"_s;
        if (roles) {
            u.memberOf = {{.role = reader, .admin = true}};
            u.defaultRoles = {reader};
        }
        runPlan(dialect.roleChanges({.before = {}, .after = u, .user = true, .features = f}));
        const ObjectPath userPath = account(kind::User, u"owl_cat_app@%"_s);
        const Result<QList<ObjectNode>> users
            = cat().children(ObjectPath{}.child(ref(kind::Group, group::Users)));
        QVERIFY(users);
        QVERIFY(byName(*users, u"owl_cat_app@%"_s));
        QVERIFY(byName(*users, u"owl_cat_app@%"_s)->badges.value(u"locked"_s).toBool());
        QVERIFY(!byName(*users, reader)); // roles aren't users
        Result<RoleDef> read = cat().role(userPath);
        QVERIFY2(read, qPrintable(read ? QString() : read.error().toString()));
        QVERIFY(!read->authPlugin.isEmpty()); // the server's default
        RoleDef expected = u;
        expected.password.clear();
        expected.authPlugin = read->authPlugin;
        QCOMPARE(*read, expected);
        if (roles) {
            Result<RoleDef> role = cat().role(account(kind::Role, reader));
            QVERIFY2(role, qPrintable(role ? QString() : role.error().toString()));
            // MariaDB makes the role's creator an admin member of it too.
            QVERIFY(
                role->members.contains(RoleMembership{.role = u"owl_cat_app@%"_s, .admin = true}));
        }

        // Locked, it can't log in; unlocked, it can with its password.
        ConnectionParams login = m_server.params;
        login.user = u"owl_cat_app"_s;
        login.password = u"Secret#1"_s;
        login.database.clear(); // it has no privileges on any
        std::unique_ptr<IConnection> other = m_driver.createConnection();
        QVERIFY(!other->open(login));
        RoleDef unlocked = expected;
        unlocked.locked = false;
        runPlan(dialect.roleChanges(
            {.before = expected, .after = unlocked, .user = true, .features = f}));
        const Result<void> opened = other->open(login);
        QVERIFY2(opened, qPrintable(opened ? QString() : opened.error().toString()));
        other->close();
        login.password = u"wrong"_s;
        QVERIFY(!other->open(login));

        // What runs as it; its DDL without the password.
        exec(
            u"CREATE DEFINER = 'owl_cat_app'@'%' VIEW owl_cat.owl_cat_as_app AS SELECT 1 AS one"_s);
        const Result<QList<DependencyDef>> used = cat().dependencies(userPath);
        QVERIFY2(used, qPrintable(used ? QString() : used.error().toString()));
        QCOMPARE(used->size(), 1);
        QCOMPARE(used->first().object.path, viewPath(u"owl_cat_as_app"_s));
        exec(u"DROP VIEW owl_cat.owl_cat_as_app"_s);
        const Result<QString> ddl = cat().ddl(userPath);
        QVERIFY(ddl);
        QVERIFY2(ddl->startsWith(u"CREATE USER 'owl_cat_app'@'%'"_s), qPrintable(*ddl));
        QVERIFY(!ddl->contains(u"Secret"_s));

        // The admin option taken away (MySQL: revoked and granted again), the default role
        // kept; renamed.
        RoleDef after = unlocked;
        after.name = u"owl_cat_app2"_s;
        if (roles)
            after.memberOf = {{.role = reader, .admin = false}};
        runPlan(
            dialect.roleChanges({.before = unlocked, .after = after, .user = true, .features = f}));
        QVERIFY(!cat().role(userPath));
        read = cat().role(account(kind::User, u"owl_cat_app2@%"_s));
        QVERIFY2(read, qPrintable(read ? QString() : read.error().toString()));
        QCOMPARE(*read, after);

        runPlan(dialect.dropRole(after, true, f, {}, false));
        QVERIFY(!cat().role(account(kind::User, u"owl_cat_app2@%"_s)));
        if (roles) {
            RoleDef r;
            r.name = u"owl_cat_reader"_s;
            r.host = f.roleHosts ? u"%"_s : QString();
            runPlan(dialect.dropRole(r, false, f, {}, false));
            QVERIFY(!cat().role(account(kind::Role, reader)));
        }
    }

    void triggersAndEvents()
    {
        const IDialect &dialect = m_driver.dialect();
        const ObjectPath triggers = groupPath(group::Triggers);
        const auto trigger = [&](const QString &name) {
            return triggers.child(ref(kind::Trigger, name));
        };
        exec(u"CREATE TRIGGER owl_cat.customer_trim BEFORE UPDATE ON owl_cat.customer "
             "FOR EACH ROW FOLLOWS customer_touch "
             "BEGIN SET NEW.email = LOWER(NEW.email); END"_s);
        Result<TriggerDef> touch = cat().trigger(trigger(u"customer_touch"_s));
        QVERIFY2(touch, qPrintable(touch ? QString() : touch.error().toString()));
        QCOMPARE(touch->schema, u"owl_cat"_s);
        QCOMPARE(touch->table, u"customer"_s);
        QCOMPARE(touch->timing, u"BEFORE"_s);
        QCOMPARE(touch->events, QStringList{u"UPDATE"_s});
        QCOMPARE(touch->body, u"SET NEW.name = TRIM(NEW.name)"_s);
        QVERIFY(touch->order.isEmpty()); // the first
        QVERIFY(!touch->definer.isEmpty());
        Result<TriggerDef> trim = cat().trigger(trigger(u"customer_trim"_s));
        QVERIFY2(trim, qPrintable(trim ? QString() : trim.error().toString()));
        QCOMPARE(trim->order, u"FOLLOWS"_s);
        QCOMPARE(trim->orderTrigger, u"customer_touch"_s);
        QCOMPARE(trim->body, u"BEGIN SET NEW.email = LOWER(NEW.email); END"_s);
        // Below its table too, not below another one.
        const ObjectPath customerTriggers
            = tablePath(u"customer"_s).child(ref(kind::Group, group::Triggers));
        QVERIFY(cat().trigger(customerTriggers.child(ref(kind::Trigger, u"customer_trim"_s))));
        QVERIFY(!cat().trigger(tablePath(u"orders"_s)
                                   .child(ref(kind::Group, group::Triggers))
                                   .child(ref(kind::Trigger, u"customer_trim"_s))));

        for (const TriggerDef *t : {&*touch, &*trim}) {
            const Result<DdlPlan> same = dialect.triggerChanges({.before = *t, .after = *t});
            QVERIFY(same);
            QVERIFY(same->steps.isEmpty());
        }
        TriggerDef copy = *trim;
        copy.name = u"customer_trim_copy"_s;
        TriggerChange create;
        create.before.schema = copy.schema;
        create.after = copy;
        runPlan(dialect.triggerChanges(create));
        Result<TriggerDef> back = cat().trigger(trigger(copy.name));
        QVERIFY2(back, qPrintable(back ? QString() : back.error().toString()));
        QCOMPARE(*back, copy); // placed right after customer_touch, as FOLLOWS says
        runPlan(dialect.dropObject(trigger(copy.name), false));

        // Renamed: dropped and created again, in the same place.
        TriggerChange change{.before = *trim, .after = *trim};
        change.after.name = u"customer_lower"_s;
        Result<DdlPlan> plan = dialect.triggerChanges(change);
        QVERIFY(plan);
        QVERIFY(plan->steps.first().destructive);
        runPlan(plan);
        Result<TriggerDef> lower = cat().trigger(trigger(u"customer_lower"_s));
        QVERIFY2(lower, qPrintable(lower ? QString() : lower.error().toString()));
        QCOMPARE(lower->orderTrigger, u"customer_touch"_s);
        QVERIFY(!cat().trigger(trigger(u"customer_trim"_s)));

        const Result<QList<DependencyDef>> uses = cat().dependencies(trigger(u"customer_lower"_s));
        QVERIFY2(uses, qPrintable(uses ? QString() : uses.error().toString()));
        QCOMPARE(uses->size(), 1);
        QCOMPARE(uses->first().object.path.last().name, u"customer"_s);
        const Result<EditChoices> choices = cat().editChoices(dbPath());
        QVERIFY(choices);
        QVERIFY(choices->tables.contains(u"customer"_s));
        QVERIFY(!choices->tables.contains(u"big_orders"_s)); // no triggers on views
        runPlan(dialect.dropObject(trigger(u"customer_lower"_s), false));

        // Events.
        const ObjectPath events = groupPath(group::Events);
        const auto event = [&](const QString &name) {
            return events.child(ref(kind::Event, name));
        };
        Result<EventDef> cleanup = cat().event(event(u"cleanup"_s));
        QVERIFY2(cleanup, qPrintable(cleanup ? QString() : cleanup.error().toString()));
        QCOMPARE(cleanup->schema, u"owl_cat"_s);
        QVERIFY(cleanup->at.isEmpty());
        QCOMPARE(cleanup->interval, u"1"_s);
        QCOMPARE(cleanup->unit, u"DAY"_s);
        QVERIFY(!cleanup->starts.isEmpty()); // when it was created
        QVERIFY(cleanup->ends.isEmpty());
        QCOMPARE(cleanup->status, u"ENABLED"_s);
        QVERIFY(!cleanup->preserve);
        QCOMPARE(cleanup->body, u"DELETE FROM owl_cat.orders WHERE amount < 0"_s);
        QVERIFY(dialect.eventChanges({.before = *cleanup, .after = *cleanup})->steps.isEmpty());

        EventDef once;
        once.schema = u"owl_cat"_s;
        once.name = u"once_later"_s;
        once.at = u"2037-01-01 00:00:00"_s; // TIMESTAMP: before 2038 on 5.7 and MariaDB 10.6
        once.preserve = true;
        once.status = u"DISABLED"_s;
        once.comment = u"Far away"_s;
        once.definer = cleanup->definer;
        once.body = u"DELETE FROM owl_cat.orders WHERE amount < -1"_s;
        EventChange createEvent;
        createEvent.before.schema = once.schema;
        createEvent.after = once;
        runPlan(dialect.eventChanges(createEvent));
        Result<EventDef> read = cat().event(event(u"once_later"_s));
        QVERIFY2(read, qPrintable(read ? QString() : read.error().toString()));
        QCOMPARE(*read, once);

        // One ALTER EVENT: renamed, every hour from a time, disabled on replicas.
        EventChange alter{.before = *read, .after = *read};
        alter.after.name = u"hourly"_s;
        alter.after.at.clear();
        alter.after.interval = u"2"_s;
        alter.after.unit = u"HOUR"_s;
        alter.after.starts = u"2037-01-01 00:00:00"_s;
        alter.after.status = u"REPLICA"_s;
        plan = dialect.eventChanges(alter);
        QVERIFY(plan);
        QCOMPARE(plan->steps.size(), 1);
        runPlan(plan);
        Result<EventDef> hourly = cat().event(event(u"hourly"_s));
        QVERIFY2(hourly, qPrintable(hourly ? QString() : hourly.error().toString()));
        QCOMPARE(*hourly, alter.after);
        QVERIFY(!cat().event(event(u"once_later"_s)));
        QVERIFY(cat().dependencies(event(u"hourly"_s))->isEmpty());
        runPlan(dialect.dropObject(event(u"hourly"_s), false));
        QCOMPARE(names(*cat().children(events)), QStringList{u"cleanup"_s});
    }

    void routines()
    {
        const IDialect &dialect = m_driver.dialect();
        const auto path
            = [&](QLatin1StringView group, QLatin1StringView kind, const QString &name) {
                  return groupPath(group).child(ref(kind, name));
              };
        exec(
            u"CREATE PROCEDURE owl_cat.split_name(IN full_name VARCHAR(40), OUT first VARCHAR(20), "
            "INOUT n INT) COMMENT 'Splits' READS SQL DATA SQL SECURITY INVOKER "
            "BEGIN SET first = SUBSTRING_INDEX(full_name, ' ', 1); SET n = n + 1; END"_s);
        Result<RoutineDef> addOne
            = cat().routine(path(group::Functions, kind::Function, u"add_one"_s));
        QVERIFY2(addOne, qPrintable(addOne ? QString() : addOne.error().toString()));
        // "int", or "int(11)" where display widths are still reported (MySQL 5.7, MariaDB).
        QVERIFY2(addOne->returnType.toLower().startsWith(u"int"_s), qPrintable(addOne->returnType));
        QVERIFY(addOne->deterministic);
        QCOMPARE(addOne->arguments.size(), 1);
        QCOMPARE(addOne->arguments.first().name, u"x"_s);
        QCOMPARE(addOne->arguments.first().mode, u"IN"_s);
        QCOMPARE(addOne->body, u"RETURN x + 1"_s);
        QVERIFY(!addOne->definer.isEmpty());
        Result<RoutineDef> split
            = cat().routine(path(group::Procedures, kind::Procedure, u"split_name"_s));
        QVERIFY2(split, qPrintable(split ? QString() : split.error().toString()));
        QCOMPARE(split->arguments.size(), 3);
        QCOMPARE(split->arguments.at(1).mode, u"OUT"_s);
        QCOMPARE(split->arguments.at(2).mode, u"INOUT"_s);
        QCOMPARE(split->arguments.at(0).type.toLower(), u"varchar(40)"_s);
        QCOMPARE(split->comment, u"Splits"_s);
        QCOMPARE(split->dataAccess, u"READS SQL DATA"_s);
        QCOMPARE(split->sqlSecurity, u"INVOKER"_s);
        QVERIFY(split->returnType.isEmpty());

        // Planned against itself: nothing. Recreated under another name: read back the same.
        for (const RoutineDef *r : {&*addOne, &*split}) {
            const Result<DdlPlan> same = dialect.routineChanges({.before = *r, .after = *r});
            QVERIFY(same);
            QVERIFY(same->steps.isEmpty());
            RoutineDef copy = *r;
            copy.name += u"_copy"_s;
            RoutineChange create;
            create.before.schema = r->schema;
            create.after = copy;
            runPlan(dialect.routineChanges(create));
            const bool function = r->kind == kind::Function;
            Result<RoutineDef> back
                = cat().routine(path(function ? group::Functions : group::Procedures,
                                     function ? kind::Function : kind::Procedure, copy.name));
            QVERIFY2(back, qPrintable(back ? QString() : back.error().toString()));
            QCOMPARE(*back, copy);
            runPlan(dialect.dropRoutine(copy, false));
        }

        // The comment and SQL security: ALTER, nothing dropped.
        RoutineChange change{.before = *split, .after = *split};
        change.after.comment = u"Splits names"_s;
        change.after.sqlSecurity = u"DEFINER"_s;
        Result<DdlPlan> plan = dialect.routineChanges(change);
        QVERIFY(plan);
        QCOMPARE(plan->steps.size(), 1);
        QVERIFY(plan->steps.first().sql.startsWith(u"ALTER PROCEDURE"_s));
        runPlan(plan);
        split = cat().routine(path(group::Procedures, kind::Procedure, u"split_name"_s));
        QVERIFY(split);
        QCOMPARE(split->comment, u"Splits names"_s);
        QCOMPARE(split->sqlSecurity, u"DEFINER"_s);
        // A new body and name: dropped and created.
        change = RoutineChange{.before = *addOne, .after = *addOne};
        change.after.name = u"add_two"_s;
        change.after.body = u"RETURN x + 2"_s;
        plan = dialect.routineChanges(change);
        QVERIFY(plan);
        QVERIFY(plan->steps.first().destructive);
        runPlan(plan);
        QVERIFY(!cat().routine(path(group::Functions, kind::Function, u"add_one"_s)));
        Result<RoutineDef> two
            = cat().routine(path(group::Functions, kind::Function, u"add_two"_s));
        QVERIFY2(two, qPrintable(two ? QString() : two.error().toString()));
        QCOMPARE(two->body, u"RETURN x + 2"_s);
        QVERIFY(two->deterministic);
        QCOMPARE(dialect.routineCall(*two), u"SELECT `owl_cat`.`add_two`(:x)"_s);
        QCOMPARE(dialect.routineCall(*split),
                 u"CALL `owl_cat`.`split_name`(:full_name, NULL, :n)"_s);
        runPlan(dialect.dropRoutine(*split, false));
        QVERIFY(!cat().routine(path(group::Procedures, kind::Procedure, u"split_name"_s)));
    }

    void dependencies()
    {
        Result<QList<DependencyDef>> deps = cat().dependencies(viewPath(u"big_orders"_s));
        if (!deps && deps.error().category == DbError::Category::Unsupported)
            QSKIP("This server doesn't have VIEW_TABLE_USAGE");
        QVERIFY2(deps, qPrintable(deps ? QString() : deps.error().toString()));
        QCOMPARE(deps->size(), 1);
        QVERIFY(!deps->first().usedBy);
        QCOMPARE(deps->first().object.path.last().name, u"orders"_s);
        QCOMPARE(deps->first().object.path.last().kind, QString(kind::Table));
        deps = cat().dependencies(tablePath(u"orders"_s));
        QVERIFY(deps);
        QCOMPARE(deps->size(), 1);
        QVERIFY(deps->first().usedBy);
        QCOMPARE(deps->first().object.path.last().name, u"big_orders"_s);
        QCOMPARE(deps->first().object.path.parts.at(1).name, QString(group::Views));
    }

    void tableChanges()
    {
        // An expression default (MySQL 8.0.13+) must survive being restated.
        const QString token = m_expressionDefaults ? u"DEFAULT (uuid())"_s : u"DEFAULT 'none'"_s;
        exec(u"CREATE TABLE owl_cat.edit_me (id int AUTO_INCREMENT PRIMARY KEY, "
             u"mail varchar(100) NOT NULL, legacy tinyint(1), "
             u"updated timestamp NOT NULL DEFAULT CURRENT_TIMESTAMP ON UPDATE CURRENT_TIMESTAMP, "
             u"token varchar(36) %1) COMMENT 'Old'"_s.arg(token));
        exec(u"INSERT INTO owl_cat.edit_me (mail, legacy) VALUES ('a@b', 1)"_s);
        const Result<TableDef> before = cat().table(tablePath(u"edit_me"_s));
        QVERIFY2(before, qPrintable(before ? QString() : before.error().toString()));
        verifyRoundTrip(*before);

        // [id, mail, legacy, updated, token] → [updated, id, code (new), email, token]
        TableChange change = TableChange::unchanged(*before);
        const ColumnDef updated = change.after.columns.at(3);
        change.after.columns.removeAt(3);
        change.origins.removeAt(3);
        change.after.columns.removeAt(2);
        change.origins.removeAt(2);
        change.after.columns.prepend(updated);
        change.origins.prepend(updated.name);
        change.after.columns[2].name = u"email"_s;
        change.after.columns[2].comment = u"it's"_s;
        ColumnDef code;
        code.name = u"code"_s;
        code.type = u"varchar(10)"_s;
        code.defaultExpr = u"'none'"_s;
        change.after.columns.insert(2, code);
        change.origins.insert(2, QString());
        change.after.name = u"edited"_s;
        change.after.comment = u"Edited"_s;
        applyPlan(change);

        const Result<TableDef> after = cat().table(tablePath(u"edited"_s));
        QVERIFY2(after, qPrintable(after ? QString() : after.error().toString()));
        QCOMPARE(columnNames(*after),
                 (QStringList{u"updated"_s, u"id"_s, u"code"_s, u"email"_s, u"token"_s}));
        QCOMPARE(after->comment, u"Edited"_s);
        QCOMPARE(after->column(u"email")->comment, u"it's"_s);
        QVERIFY(!after->column(u"email")->nullable);
        QVERIFY(after->column(u"id")->autoIncrement);
        QVERIFY(!after->column(u"updated")->onUpdate.isEmpty());
        QCOMPARE(after->column(u"code")->defaultExpr, u"'none'"_s);
        verifyRoundTrip(*after);
        exec(u"DROP TABLE owl_cat.edited"_s);
    }

    // Keys, indexes, foreign keys and checks (decision 214) in one ALTER TABLE, then read back:
    // what the catalog reports plans no change. An FK keeps its name with a new rule.
    void tableChangesKeys()
    {
        exec(u"CREATE TABLE owl_cat.parent (id int PRIMARY KEY)"_s);
        exec(
            u"CREATE TABLE owl_cat.child (id int NOT NULL, parent_id int, code varchar(20), "
            u"amount decimal(10,2), UNIQUE KEY child_code_key (code), KEY child_amount_idx "
            u"(amount), "
            u"CONSTRAINT child_parent_fkey FOREIGN KEY (parent_id) REFERENCES owl_cat.parent (id))"_s);
        const Result<TableDef> before = cat().table(tablePath(u"child"_s));
        QVERIFY2(before, qPrintable(before ? QString() : before.error().toString()));
        verifyRoundTrip(*before);

        TableChange change = TableChange::unchanged(*before);
        change.after.primaryKey = {u"id"_s};
        change.after.primaryKeyName = u"PRIMARY"_s;
        for (ForeignKeyDef &fk : change.after.foreignKeys)
            fk.onDelete = u"CASCADE"_s;
        for (IndexDef &index : change.after.indexes) {
            if (index.name == u"child_amount_idx"_s) {
                index.name = u"child_amount_code_idx"_s;
                index.columns = {u"amount"_s, u"code(5)"_s};
            }
        }
        for (ConstraintDef &unique : change.after.uniques)
            unique.name = u"child_code_uq"_s;
        if (m_checks) {
            change.after.checks << ConstraintDef{
                .name = u"child_amount_check"_s, .columns = {}, .expression = u"amount > 0"_s};
            change.checkOrigins << QString();
        }
        applyPlan(change);

        const Result<TableDef> after = cat().table(tablePath(u"child"_s));
        QVERIFY2(after, qPrintable(after ? QString() : after.error().toString()));
        QCOMPARE(after->primaryKey, QStringList{u"id"_s});
        QCOMPARE(after->uniques.size(), 1);
        QCOMPARE(after->uniques.first().name, u"child_code_uq"_s);
        QCOMPARE(after->foreignKeys.size(), 1);
        QCOMPARE(after->foreignKeys.first().name, u"child_parent_fkey"_s);
        QCOMPARE(after->foreignKeys.first().onDelete, u"CASCADE"_s);
        bool found = false;
        for (const IndexDef &i : after->indexes)
            found = found
                || (i.name == u"child_amount_code_idx"_s
                    && i.columns == QStringList{u"amount"_s, u"code(5)"_s});
        QVERIFY(found);
        if (m_checks)
            QCOMPARE(after->checks.size(), 1);
        verifyRoundTrip(*after);

        // Created again from its definition: the same table under another name.
        applyPlan(createAs(*after, u"child_copy"_s));
        const Result<TableDef> copy = cat().table(tablePath(u"child_copy"_s));
        QVERIFY2(copy, qPrintable(copy ? QString() : copy.error().toString()));
        QCOMPARE(columnNames(*copy), columnNames(*after));
        QCOMPARE(copy->primaryKey, after->primaryKey);
        QCOMPARE(copy->uniques.size(), after->uniques.size());
        QCOMPARE(copy->indexes.size(), after->indexes.size());
        QCOMPARE(copy->foreignKeys.size(), after->foreignKeys.size());
        QCOMPARE(copy->foreignKeys.first().onDelete, u"CASCADE"_s);
        QCOMPARE(copy->checks.size(), after->checks.size());
        verifyRoundTrip(*copy);
        exec(u"DROP TABLE owl_cat.child_copy"_s);
        exec(u"DROP TABLE owl_cat.child"_s);
        exec(u"DROP TABLE owl_cat.parent"_s);
    }
};

QTEST_GUILESS_MAIN(TestMySqlCatalog)
#include "tst_mysql_catalog.moc"
