// SPDX-License-Identifier: GPL-3.0-or-later
// The PostgreSQL catalog on a fixture schema (owl_cat): every tree level, TableDef details and the
// DDL of each object kind — the generated table DDL is executed again to prove it is valid.
#include "pgdriver.h"
#include "testserver.h"

#include <QTest>

#include <algorithm>

using namespace Qt::StringLiterals;
using namespace owl;

namespace {

RoleDef roleNamed(const QString &name)
{
    RoleDef role;
    role.name = name;
    return role;
}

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
    u"DROP SCHEMA IF EXISTS owl_cat CASCADE"_s,
    u"DROP SCHEMA IF EXISTS owl_cat2 CASCADE"_s,
    u"CREATE SCHEMA owl_cat"_s,
    u"COMMENT ON SCHEMA owl_cat IS 'catalog fixture'"_s,
    u"CREATE TYPE owl_cat.mood AS ENUM ('sad', 'happy')"_s,
    u"CREATE DOMAIN owl_cat.posint AS int CHECK (VALUE > 0)"_s,
    u"CREATE TABLE owl_cat.customer (id int GENERATED ALWAYS AS IDENTITY PRIMARY KEY, "
    u"email text NOT NULL UNIQUE, name varchar(50) COLLATE \"C\" DEFAULT 'anon', "
    u"mood owl_cat.mood, CHECK (length(email) > 3))"_s,
    u"COMMENT ON TABLE owl_cat.customer IS 'People'"_s,
    u"COMMENT ON COLUMN owl_cat.customer.email IS 'Login'"_s,
    u"CREATE TABLE owl_cat.orders (customer_id int NOT NULL REFERENCES owl_cat.customer (id) "
    u"ON DELETE CASCADE, line int NOT NULL, amount numeric(10,2), "
    u"total numeric GENERATED ALWAYS AS (amount * 1.2) STORED, PRIMARY KEY (customer_id, line))"_s,
    u"CREATE INDEX orders_big ON owl_cat.orders (amount) WHERE amount > 100"_s,
    u"CREATE INDEX customer_lower ON owl_cat.customer (lower(name))"_s,
    u"CREATE FUNCTION owl_cat.touch() RETURNS trigger LANGUAGE plpgsql "
    u"AS $$BEGIN RETURN NEW; END$$"_s,
    u"CREATE FUNCTION owl_cat.add(a int, b int) RETURNS int LANGUAGE sql AS 'SELECT a + b'"_s,
    u"CREATE FUNCTION owl_cat.add(a numeric, b numeric) RETURNS numeric LANGUAGE sql "
    u"AS 'SELECT a + b'"_s,
    u"CREATE PROCEDURE owl_cat.noop() LANGUAGE sql AS 'SELECT 1'"_s,
    u"CREATE TRIGGER customer_touch BEFORE UPDATE ON owl_cat.customer FOR EACH ROW "
    u"EXECUTE FUNCTION owl_cat.touch()"_s,
    u"CREATE VIEW owl_cat.big_orders AS SELECT customer_id, amount FROM owl_cat.orders "
    u"WHERE amount > 100"_s,
    u"CREATE MATERIALIZED VIEW owl_cat.order_totals AS SELECT customer_id, sum(amount) AS total "
    u"FROM owl_cat.orders GROUP BY customer_id"_s,
    u"CREATE INDEX order_totals_customer ON owl_cat.order_totals (customer_id)"_s,
    u"CREATE SEQUENCE owl_cat.ticket START 100"_s,
    u"CREATE TABLE owl_cat.events (id int, at date) PARTITION BY RANGE (at)"_s,
    u"CREATE TABLE owl_cat.events_2024 PARTITION OF owl_cat.events "
    u"FOR VALUES FROM ('2024-01-01') TO ('2025-01-01')"_s,
};

} // namespace

class TestPgCatalog : public QObject
{
    Q_OBJECT

    test::TestServer m_server = test::testServer("OWL_TEST_PG_URL", u"postgres"_s);
    postgres::PgDriver m_driver;
    std::unique_ptr<IConnection> m_conn;
    QString m_db;

    void exec(const QString &sql)
    {
        Statement s;
        s.sql = sql;
        Result<std::unique_ptr<IResultCursor>> c = m_conn->execute(s, {});
        QVERIFY2(c, qPrintable(sql + u": "_s + (c ? QString() : c.error().toString())));
        (*c)->close();
    }

    ICatalog &cat() { return m_conn->catalog(); }
    ObjectPath dbPath() const { return ObjectPath{}.child(ref(kind::Database, m_db)); }
    ObjectPath schemaPath() const { return dbPath().child(ref(kind::Schema, u"owl_cat"_s)); }
    ObjectPath groupPath(QLatin1StringView group) const
    {
        return schemaPath().child(ref(kind::Group, group));
    }
    // A node as the tree hands it out (with its OID).
    ObjectPath nodePath(QLatin1StringView group, const QString &name)
    {
        const Result<QList<ObjectNode>> nodes = cat().children(groupPath(group));
        if (!nodes)
            return {};
        const ObjectNode *n = byName(*nodes, name);
        return n ? groupPath(group).child(n->ref) : ObjectPath{};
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
        m_db = m_server.params.database;
        for (const QString &sql : fixture)
            exec(sql);
    }

    void cleanupTestCase()
    {
        if (m_conn && m_conn->isOpen()) {
            exec(u"DROP EXTENSION IF EXISTS earthdistance, cube, hstore CASCADE"_s);
            exec(u"DROP TABLE IF EXISTS owl_cat_owned"_s);
            exec(u"DROP ROLE IF EXISTS owl_cat_role, owl_cat_role2, owl_cat_group"_s);
            exec(u"DROP SCHEMA IF EXISTS owl_cat CASCADE"_s);
            exec(u"DROP SCHEMA IF EXISTS owl_cat2 CASCADE"_s);
            exec(u"DROP SCHEMA IF EXISTS owl_find CASCADE"_s);
            m_conn->close();
        }
    }

    void databasesAndSchemas()
    {
        const Result<QList<ObjectNode>> dbs = cat().children({});
        QVERIFY2(dbs, qPrintable(dbs ? QString() : dbs.error().toString()));
        const ObjectNode *own = byName(*dbs, m_db);
        QVERIFY(own);
        QVERIFY(own->badges.value(u"current"_s).toBool());
        QVERIFY(!own->ref.oid.isEmpty());

        const Result<QList<ObjectNode>> other
            = cat().children(ObjectPath{}.child(ref(kind::Database, u"owl_elsewhere"_s)));
        QVERIFY(!other);
        QCOMPARE(other.error().category, DbError::Category::Unsupported);

        const Result<QList<ObjectNode>> schemas = cat().children(dbPath());
        QVERIFY(schemas);
        const ObjectNode *owl = byName(*schemas, u"owl_cat"_s);
        QVERIFY(owl);
        QCOMPARE(owl->badges.value(u"comment"_s).toString(), u"catalog fixture"_s);
        QVERIFY(byName(*schemas, u"pg_catalog"_s)->isSystem);
        QCOMPARE(schemas->last().ref, ref(kind::Group, group::Extensions));
        const Result<QList<ObjectNode>> extensions
            = cat().children(dbPath().child(schemas->last().ref));
        QVERIFY(names(*extensions).contains(u"plpgsql"_s));

        QCOMPARE(names(*cat().children(schemaPath())),
                 (QStringList{u"tables"_s, u"views"_s, u"matviews"_s, u"sequences"_s,
                              u"functions"_s, u"procedures"_s, u"types"_s}));
    }

    // Completion's unqualified names (sql-editor.md §4): the schemas of the search_path that
    // exist, in order; pg_catalog left out (it is implicit).
    void defaultSchemas()
    {
        const Result<QStringList> before = cat().defaultSchemas(dbPath());
        QVERIFY2(before, qPrintable(before ? QString() : before.error().toString()));
        QVERIFY2(before->contains(u"public"_s), qPrintable(before->join(u", ")));
        QVERIFY(!before->contains(u"pg_catalog"_s));
        exec(u"SET search_path TO owl_cat, missing_schema, public"_s);
        const Result<QStringList> after = cat().defaultSchemas(dbPath());
        exec(u"RESET search_path"_s);
        QVERIFY(after);
        QCOMPARE(*after, (QStringList{u"owl_cat"_s, u"public"_s}));
        QVERIFY(!cat().defaultSchemas(ObjectPath{}.child(ref(kind::Database, u"owl_elsewhere"_s))));
    }

    void schemaGroups()
    {
        const Result<QList<ObjectNode>> tables = cat().children(groupPath(group::Tables));
        QCOMPARE(names(*tables), (QStringList{u"customer"_s, u"events"_s, u"orders"_s}));
        QVERIFY(byName(*tables, u"events"_s)->badges.value(u"partitioned"_s).toBool());
        QCOMPARE(byName(*tables, u"customer"_s)->badges.value(u"comment"_s).toString(),
                 u"People"_s);

        QCOMPARE(names(*cat().children(groupPath(group::Views))), QStringList{u"big_orders"_s});
        QCOMPARE(names(*cat().children(groupPath(group::MaterializedViews))),
                 QStringList{u"order_totals"_s});
        QVERIFY(names(*cat().children(groupPath(group::Sequences))).contains(u"ticket"_s));

        const Result<QList<ObjectNode>> functions = cat().children(groupPath(group::Functions));
        QStringList shown;
        for (const ObjectNode &n : *functions)
            shown << n.displayName;
        QCOMPARE(shown,
                 (QStringList{u"add(a integer, b integer)"_s, u"add(a numeric, b numeric)"_s,
                              u"touch()"_s}));
        QVERIFY(functions->at(0).ref.oid != functions->at(1).ref.oid); // overloads
        QCOMPARE(functions->at(0).badges.value(u"returns"_s).toString(), u"integer"_s);
        QCOMPARE(functions->at(2).badges.value(u"returns"_s).toString(), u"trigger"_s);
        QCOMPARE(names(*cat().children(groupPath(group::Procedures))), QStringList{u"noop"_s});

        const Result<QList<ObjectNode>> types = cat().children(groupPath(group::Types));
        QCOMPARE(names(*types), (QStringList{u"mood"_s, u"posint"_s}));
        QCOMPARE(types->at(0).badges.value(u"type"_s).toString(), u"enum"_s);
        QCOMPARE(types->at(1).badges.value(u"type"_s).toString(), u"domain"_s);
    }

    void relationGroups()
    {
        const ObjectPath customer = nodePath(group::Tables, u"customer"_s);
        QCOMPARE(names(*cat().children(customer)),
                 (QStringList{u"columns"_s, u"indexes"_s, u"constraints"_s, u"triggers"_s}));
        const Result<QList<ObjectNode>> columns
            = cat().children(customer.child(ref(kind::Group, group::Columns)));
        QCOMPARE(names(*columns), (QStringList{u"id"_s, u"email"_s, u"name"_s, u"mood"_s}));
        QCOMPARE(columns->first().icon, u"key"_s);
        QCOMPARE(columns->at(1).badges.value(u"comment"_s).toString(), u"Login"_s);
        QCOMPARE(names(*cat().children(customer.child(ref(kind::Group, group::Indexes)))),
                 (QStringList{u"customer_email_key"_s, u"customer_lower"_s, u"customer_pkey"_s}));
        const Result<QList<ObjectNode>> constraints
            = cat().children(customer.child(ref(kind::Group, group::Constraints)));
        QCOMPARE(names(*constraints).first(), u"customer_pkey"_s); // primary key first
        QVERIFY(names(*constraints).contains(u"customer_email_check"_s));
        QVERIFY(!names(*constraints).contains(u"customer_email_not_null"_s)); // PG 18 NOT NULL
        QCOMPARE(names(*cat().children(customer.child(ref(kind::Group, group::Triggers)))),
                 QStringList{u"customer_touch"_s});

        const ObjectPath view = nodePath(group::Views, u"big_orders"_s);
        QCOMPARE(names(*cat().children(view)), QStringList{u"columns"_s});
        const ObjectPath matview = nodePath(group::MaterializedViews, u"order_totals"_s);
        QCOMPARE(names(*cat().children(matview)), (QStringList{u"columns"_s, u"indexes"_s}));
    }

    // Finding objects by name for the command palette (decision 221): tables, views and
    // materialized views, best first, with the tree's paths (OIDs included); partitions and
    // system schemas left out; LIKE's wildcards taken literally.
    void search()
    {
        const auto inFixture = [this](const QString &typed) {
            const Result<QList<FoundObject>> found = cat().search(typed, 50);
            QStringList out;
            if (!found)
                return QStringList{found.error().toString()};
            for (const FoundObject &f : *found) {
                if (f.path.find(kind::Schema) == u"owl_cat")
                    out << f.path.last().kind + u':' + f.path.last().name;
            }
            return out;
        };
        QCOMPARE(inFixture(u"ord"_s),
                 (QStringList{u"table:orders"_s, u"matview:order_totals"_s, u"view:big_orders"_s}));
        QCOMPARE(inFixture(u"OTOT"_s),
                 QStringList{u"matview:order_totals"_s}); // in order, any case
        QCOMPARE(inFixture(u"events"_s), QStringList{u"table:events"_s}); // not events_2024
        QCOMPARE(inFixture(u"big_o"_s), QStringList{u"view:big_orders"_s});
        QCOMPARE(inFixture(u"b%o"_s), QStringList{}); // % is a character, not a wildcard

        const Result<QList<FoundObject>> system = cat().search(u"pg_class"_s, 50);
        QVERIFY(system);
        QVERIFY(system->isEmpty());
        QCOMPARE(cat().search(u"customer"_s, 0)->size(), 0);

        const Result<QList<FoundObject>> found = cat().search(u"orders"_s, 50);
        QVERIFY(found);
        const auto it = std::ranges::find_if(*found, [](const FoundObject &f) {
            return f.path.find(kind::Schema) == u"owl_cat" && f.path.last().name == u"orders";
        });
        QVERIFY(it != found->cend());
        const ObjectPath tree = nodePath(group::Tables, u"orders"_s);
        QCOMPARE(it->path.last(), tree.last()); // same OID as the tree's node
        QCOMPARE(it->path.parts.at(2), tree.parts.at(2));
        QVERIFY(!it->path.parts.at(0).oid.isEmpty()); // database and schema carry OIDs too
        QVERIFY(!it->path.parts.at(1).oid.isEmpty());
        QCOMPARE(it->icon, iconFor(kind::Table));
        QVERIFY(cat().table(it->path));
    }

    // Find in database (decision 239): a schema's relations with their searchable columns in
    // one query (enum, JSON, UUID and text by default; bytea never; no partitions), and the
    // dialect's conditions run against rows.
    void searchableColumns()
    {
        exec(u"DROP SCHEMA IF EXISTS owl_find CASCADE"_s);
        exec(u"CREATE SCHEMA owl_find"_s);
        exec(u"CREATE TABLE owl_find.notes (id int, body text, data bytea, doc jsonb, tag uuid, "
             u"qty int, mood owl_cat.mood, code char(4))"_s);
        exec(u"INSERT INTO owl_find.notes VALUES "
             u"(1, 'Alice@Example.com', '\\x00', '{\"k\": \"Zed\"}', "
             u"'1e9c5c0e-0000-4000-8000-00000000abcd', 12, 'happy', 'AB'), "
             u"(2, '50%_off! deal', NULL, NULL, NULL, 7, 'sad', NULL), "
             u"(3, '\u00c9COLE', NULL, NULL, NULL, NULL, NULL, NULL)"_s);
        exec(u"CREATE TABLE owl_find.bin (b bytea)"_s);

        const Result<QList<SearchTable>> tables
            = cat().searchableColumns(dbPath().child(ref(kind::Schema, u"owl_find"_s)));
        QVERIFY2(tables, qPrintable(tables ? QString() : tables.error().toString()));
        QStringList seen;
        for (const SearchTable &t : *tables) {
            QStringList columns;
            for (const SearchColumn &c : t.columns)
                columns << c.name + (c.textLike ? u"*"_s : QString());
            seen << t.path.last().name + u'(' + columns.join(u',') + u')';
        }
        QCOMPARE(seen, (QStringList{u"bin()"_s, u"notes(id,body*,doc*,tag*,qty,mood*,code*)"_s}));
        // Paths as the tree's, with OIDs.
        QVERIFY(!tables->at(1).path.last().oid.isEmpty());
        QCOMPARE(tables->at(1).path.parts.at(1).name, u"owl_find"_s);
        QVERIFY(cat().table(tables->at(1).path));

        // The database: every non-system schema, partitions left out, views and matviews in.
        const Result<QList<SearchTable>> all = cat().searchableColumns(dbPath());
        QVERIFY(all);
        QStringList owlCat;
        for (const SearchTable &t : *all) {
            if (t.path.find(kind::Schema) == u"owl_cat")
                owlCat << t.kind + u':' + t.path.last().name;
            QVERIFY(t.path.find(kind::Schema) != u"pg_catalog");
        }
        QCOMPARE(owlCat,
                 (QStringList{u"view:big_orders"_s, u"table:customer"_s, u"table:events"_s,
                              u"matview:order_totals"_s, u"table:orders"_s}));

        const auto count = [this](const SearchColumn &column, const QString &text, TextMatch match,
                                  bool matchCase) -> qint64 {
            Statement s;
            s.sql = u"SELECT count(*) FROM owl_find.notes WHERE "_s
                + m_driver.dialect().findTextCondition(column.name, column.kind, text, match,
                                                       matchCase);
            Result<std::unique_ptr<IResultCursor>> c = m_conn->execute(s, {});
            if (!c) {
                qWarning() << s.sql << c.error().toString();
                return -1;
            }
            Result<RowBatch> batch = (*c)->fetch(1);
            (*c)->close();
            return batch && batch->rowCount() > 0 ? batch->at(0, 0).toInt() : -1;
        };
        const auto col = [&tables](const QString &name) {
            for (const SearchColumn &c : tables->at(1).columns) {
                if (c.name == name)
                    return c;
            }
            return SearchColumn{};
        };
        QCOMPARE(count(col(u"body"_s), u"alice@example"_s, TextMatch::Contains, false), 1);
        QCOMPARE(count(col(u"body"_s), u"alice"_s, TextMatch::Contains, true), 0);
        QCOMPARE(count(col(u"body"_s), u"_"_s, TextMatch::Contains, false), 1);
        QCOMPARE(count(col(u"body"_s), u"50%_o"_s, TextMatch::StartsWith, false), 1);
        QCOMPARE(count(col(u"body"_s), u"\u00c9C"_s, TextMatch::StartsWith, true), 1);
        QCOMPARE(count(col(u"body"_s), u"ALICE@EXAMPLE.COM"_s, TextMatch::Exact, false), 1);
        QCOMPARE(count(col(u"doc"_s), u"zed"_s, TextMatch::Contains, false), 1);
        QCOMPARE(count(col(u"tag"_s), u"ABCD"_s, TextMatch::Contains, false), 1);
        QCOMPARE(count(col(u"qty"_s), u"1"_s, TextMatch::Contains, false), 1);
        QCOMPARE(count(col(u"qty"_s), u"7"_s, TextMatch::Exact, true), 1);
        QCOMPARE(count(col(u"mood"_s), u"HAPPY"_s, TextMatch::Exact, false), 1);
        QCOMPARE(count(col(u"code"_s), u"ab"_s, TextMatch::Exact, false), 1);
        exec(u"DROP SCHEMA owl_find CASCADE"_s);
    }

    // Types and index methods to pick from (decision 217): built-in types first, the database's
    // own (qualified outside the search path) after; no arrays or table row types.
    void editChoices()
    {
        const Result<EditChoices> choices = cat().editChoices(schemaPath());
        QVERIFY2(choices, qPrintable(choices ? QString() : choices.error().toString()));
        for (const QString &type : {u"integer"_s, u"text"_s, u"character varying"_s, u"jsonb"_s,
                                    u"owl_cat.mood"_s, u"owl_cat.posint"_s})
            QVERIFY2(choices->types.contains(type), qPrintable(type));
        QVERIFY(choices->types.indexOf(u"text"_s) < choices->types.indexOf(u"owl_cat.mood"_s));
        QVERIFY(!choices->types.contains(u"integer[]"_s));
        QVERIFY(!choices->types.contains(u"owl_cat.customer"_s));
        QVERIFY(!choices->types.contains(u"anyelement"_s));
        for (const QString &method : {u"btree"_s, u"hash"_s, u"gin"_s, u"gist"_s})
            QVERIFY2(choices->indexMethods.contains(method), qPrintable(method));
    }

    void tableDefinitions()
    {
        const Result<TableDef> customer = cat().table(nodePath(group::Tables, u"customer"_s));
        QVERIFY2(customer, qPrintable(customer ? QString() : customer.error().toString()));
        QCOMPARE(customer->schema, u"owl_cat"_s);
        QCOMPARE(customer->comment, u"People"_s);
        QCOMPARE(customer->primaryKeyName, u"customer_pkey"_s);
        QCOMPARE(customer->primaryKey, QStringList{u"id"_s});
        const ColumnDef *id = customer->column(u"id");
        QVERIFY(id->autoIncrement);
        QCOMPARE(id->kind, ValueKind::Int);
        QCOMPARE(id->type, u"integer"_s);
        const ColumnDef *name = customer->column(u"name");
        QCOMPARE(name->type, u"character varying(50)"_s);
        QCOMPARE(name->collation, u"C"_s);
        QVERIFY(name->defaultExpr.startsWith(u"'anon'"_s));
        QCOMPARE(customer->column(u"email")->comment, u"Login"_s);
        QCOMPARE(customer->column(u"mood")->type, u"owl_cat.mood"_s);
        QCOMPARE(customer->uniques.size(), 1);
        QCOMPARE(customer->uniques.first().columns, QStringList{u"email"_s});
        QCOMPARE(customer->checks.size(), 1);
        QVERIFY(customer->checks.first().expression.contains(u"length(email) > 3"_s));
        QCOMPARE(customer->indexes.size(), 3);
        QCOMPARE(customer->triggers.size(), 1);
        QCOMPARE(customer->triggers.first().timing, u"BEFORE"_s);
        QCOMPARE(customer->triggers.first().events, QStringList{u"UPDATE"_s});

        const Result<TableDef> orders = cat().table(nodePath(group::Tables, u"orders"_s));
        QVERIFY(orders);
        QCOMPARE(orders->primaryKey, (QStringList{u"customer_id"_s, u"line"_s}));
        QVERIFY(orders->column(u"total")->generatedExpr.contains(u"amount"_s));
        QVERIFY(orders->column(u"total")->defaultExpr.isEmpty());
        QCOMPARE(orders->foreignKeys.size(), 1);
        const ForeignKeyDef &fk = orders->foreignKeys.first();
        QCOMPARE(fk.refSchema, u"owl_cat"_s);
        QCOMPARE(fk.refTable, u"customer"_s);
        QCOMPARE(fk.refColumns, QStringList{u"id"_s});
        QCOMPARE(fk.onDelete, u"CASCADE"_s);
        QCOMPARE(fk.onUpdate, u"NO ACTION"_s);
        const auto big = std::find_if(orders->indexes.cbegin(), orders->indexes.cend(),
                                      [](const IndexDef &i) { return i.name == u"orders_big"; });
        QVERIFY(big->predicate.contains(u"amount > "_s));
        QCOMPARE(big->method, u"btree"_s);
        QCOMPARE(big->columns, QStringList{u"amount"_s});

        // By name, without the OID the tree hands out.
        const Result<TableDef> view
            = cat().table(groupPath(group::Views).child(ref(kind::View, u"big_orders"_s)));
        QVERIFY(view);
        QCOMPARE(view->kind, QString(kind::View));
        QCOMPARE(view->columns.size(), 2);
        QVERIFY(cat()
                    .table(nodePath(group::Tables, u"events"_s))
                    ->options.value(u"partitioned"_s)
                    .toBool());
    }

    // Views for their editor (decision 254): read with options and comment; created, renamed,
    // replaced, recreated and dropped with the dialect's plans, each read back.
    void views()
    {
        const Result<ViewDef> big = cat().view(nodePath(group::Views, u"big_orders"_s));
        QVERIFY2(big, qPrintable(big ? QString() : big.error().toString()));
        QCOMPARE(big->schema, u"owl_cat"_s);
        QCOMPARE(big->kind, QString(kind::View));
        QVERIFY(big->query.startsWith(u"SELECT"_s));
        QVERIFY(!big->query.endsWith(u';'));
        QCOMPARE(big->columns.size(), 2);
        QVERIFY(!big->securityBarrier);
        QVERIFY(big->checkOption.isEmpty());
        const Result<ViewDef> totals
            = cat().view(nodePath(group::MaterializedViews, u"order_totals"_s));
        QVERIFY(totals);
        QCOMPARE(totals->kind, QString(kind::MaterializedView));
        QVERIFY(!cat().view(nodePath(group::Tables, u"customer"_s)));

        const IDialect &dialect = m_driver.dialect();
        ViewDef fresh;
        fresh.schema = u"owl_cat"_s;
        fresh.name = u"owl_v"_s;
        fresh.query = u"SELECT id, email FROM owl_cat.customer"_s;
        fresh.securityBarrier = true;
        fresh.checkOption = u"LOCAL"_s;
        fresh.comment = u"Editor's view"_s;
        ViewChange change;
        change.before.schema = u"owl_cat"_s;
        change.after = fresh;
        runPlan(dialect.viewChanges(change));
        Result<ViewDef> read = cat().view(nodePath(group::Views, u"owl_v"_s));
        QVERIFY2(read, qPrintable(read ? QString() : read.error().toString()));
        QVERIFY(read->securityBarrier);
        QCOMPARE(read->checkOption, u"LOCAL"_s);
        QCOMPARE(read->comment, u"Editor's view"_s);
        QCOMPARE(read->columns.size(), 2);

        // Renamed, a column added at the end, options changed: in place.
        change = ViewChange{.before = *read, .after = *read, .recreate = false};
        change.after.name = u"owl_v2"_s;
        change.after.query = u"SELECT id, email, name FROM owl_cat.customer"_s;
        change.after.securityBarrier = false;
        change.after.checkOption = u"CASCADED"_s;
        runPlan(dialect.viewChanges(change));
        QVERIFY(nodePath(group::Views, u"owl_v"_s).isRoot());
        read = cat().view(nodePath(group::Views, u"owl_v2"_s));
        QVERIFY(read);
        QVERIFY(!read->securityBarrier);
        QCOMPARE(read->checkOption, u"CASCADED"_s);
        QCOMPARE(read->columns.size(), 3);
        QCOMPARE(read->comment, u"Editor's view"_s); // a rename keeps it

        // A column taken out needs the view recreated.
        change = ViewChange{.before = *read, .after = *read, .recreate = true};
        change.after.query = u"SELECT id FROM owl_cat.customer"_s;
        runPlan(dialect.viewChanges(change));
        read = cat().view(nodePath(group::Views, u"owl_v2"_s));
        QVERIFY(read);
        QCOMPARE(read->columns.size(), 1);
        QCOMPARE(read->comment, u"Editor's view"_s);

        exec(u"CREATE VIEW owl_cat.owl_v3 AS SELECT * FROM owl_cat.owl_v2"_s);
        runPlan(dialect.dropObject(nodePath(group::Views, u"owl_v2"_s), true));
        QVERIFY(nodePath(group::Views, u"owl_v2"_s).isRoot());
        QVERIFY(nodePath(group::Views, u"owl_v3"_s).isRoot()); // went with it
    }

    // Materialized views (decision 256): read with their indexes, access method and whether
    // they hold rows; created, changed in place, recreated for a new query, refreshed.
    void materializedViews()
    {
        Result<ViewDef> totals = cat().view(nodePath(group::MaterializedViews, u"order_totals"_s));
        QVERIFY2(totals, qPrintable(totals ? QString() : totals.error().toString()));
        QVERIFY(totals->withData);
        QCOMPARE(totals->accessMethod, u"heap"_s);
        QVERIFY(totals->tablespace.isEmpty());
        QCOMPARE(totals->indexes.size(), 1);
        QCOMPARE(totals->indexes.first().name, u"order_totals_customer"_s);
        QCOMPARE(totals->indexes.first().columns, QStringList{u"customer_id"_s});

        const IDialect &dialect = m_driver.dialect();
        ViewDef fresh;
        fresh.schema = u"owl_cat"_s;
        fresh.name = u"owl_mv"_s;
        fresh.kind = kind::MaterializedView;
        fresh.query = u"SELECT customer_id, count(*) AS n FROM owl_cat.orders GROUP BY 1"_s;
        fresh.withData = false;
        fresh.comment = u"Counts"_s;
        IndexDef unique;
        unique.name = u"owl_mv_customer"_s;
        unique.columns = {u"customer_id"_s};
        unique.unique = true;
        fresh.indexes = {unique};
        ViewChange change;
        change.before.schema = u"owl_cat"_s;
        change.before.kind = kind::MaterializedView;
        change.after = fresh;
        runPlan(dialect.viewChanges(change));
        Result<ViewDef> read = cat().view(nodePath(group::MaterializedViews, u"owl_mv"_s));
        QVERIFY2(read, qPrintable(read ? QString() : read.error().toString()));
        QVERIFY(!read->withData);
        QCOMPARE(read->comment, u"Counts"_s);
        QCOMPARE(read->indexes.size(), 1);
        QVERIFY(read->indexes.first().unique);
        QCOMPARE(read->columns.size(), 2);

        // Filled, an index added, renamed: in place; then planned against itself, no change.
        change = ViewChange{.before = *read, .after = *read, .recreate = false};
        change.after.name = u"owl_mv2"_s;
        change.after.withData = true;
        IndexDef byCount;
        byCount.name = u"owl_mv_n"_s;
        byCount.columns = {u"n DESC"_s};
        change.after.indexes << byCount;
        runPlan(dialect.viewChanges(change));
        QVERIFY(nodePath(group::MaterializedViews, u"owl_mv"_s).isRoot());
        const ObjectPath renamed = nodePath(group::MaterializedViews, u"owl_mv2"_s);
        read = cat().view(renamed);
        QVERIFY(read);
        QVERIFY(read->withData);
        QCOMPARE(read->indexes.size(), 2);
        QCOMPARE(read->comment, u"Counts"_s);
        change = ViewChange{.before = *read, .after = *read, .recreate = false};
        Result<DdlPlan> same = dialect.viewChanges(change);
        QVERIFY(same);
        QVERIFY(same->steps.isEmpty());

        // Refreshed, concurrently too (it has a unique index and rows).
        runPlan(dialect.refreshMaterializedView(renamed, false));
        Result<DdlPlan> concurrently = dialect.refreshMaterializedView(renamed, true);
        QVERIFY(concurrently);
        for (const DdlStep &step : concurrently->steps)
            exec(step.sql);

        // A new query drops it and creates it again, with its indexes.
        change = ViewChange{.before = *read, .after = *read, .recreate = false};
        change.after.query
            = u"SELECT customer_id, sum(amount) AS n FROM owl_cat.orders GROUP BY 1"_s;
        runPlan(dialect.viewChanges(change));
        const ObjectPath recreated = nodePath(group::MaterializedViews, u"owl_mv2"_s); // new oid
        read = cat().view(recreated);
        QVERIFY(read);
        QVERIFY(read->query.contains(u"sum("_s)); // 13 qualifies the column
        QCOMPARE(read->indexes.size(), 2);
        QCOMPARE(read->comment, u"Counts"_s);

        runPlan(dialect.dropObject(recreated, false));
        QVERIFY(nodePath(group::MaterializedViews, u"owl_mv2"_s).isRoot());
    }

    // What a view uses and what uses it, from pg_depend (decision 256).
    // Functions and procedures (decision 257): read, created, changed in place and through a
    // new signature, renamed, read back equal, dropped.
    // Triggers (decision 259): read as written by hand (row and statement level, UPDATE OF,
    // WHEN, arguments, transition tables, disabled, commented); planned against themselves no
    // change; copied, read back equal; renamed, enabled and commented in place; redefined; their
    // dependencies; dropped. The edit choices list the table and the function.
    void triggers()
    {
        const IDialect &dialect = m_driver.dialect();
        exec(u"CREATE TABLE owl_cat.trg_items (id integer PRIMARY KEY, total numeric, "
             "status text)"_s);
        exec(u"CREATE FUNCTION owl_cat.trg_log() RETURNS trigger LANGUAGE plpgsql "
             "AS $$ BEGIN RETURN NEW; END $$"_s);
        exec(u"CREATE TRIGGER t_row BEFORE INSERT OR UPDATE OF total, status "
             "ON owl_cat.trg_items FOR EACH ROW WHEN (new.total > 0) "
             "EXECUTE FUNCTION owl_cat.trg_log('a', 'b c')"_s);
        exec(u"CREATE TRIGGER t_stmt AFTER DELETE ON owl_cat.trg_items "
             "REFERENCING OLD TABLE AS gone FOR EACH STATEMENT "
             "EXECUTE FUNCTION owl_cat.trg_log()"_s);
        exec(u"ALTER TABLE owl_cat.trg_items DISABLE TRIGGER t_stmt"_s);
        exec(u"COMMENT ON TRIGGER t_row ON owl_cat.trg_items IS 'Row'"_s);

        const ObjectPath table = nodePath(group::Tables, u"trg_items"_s);
        QVERIFY(!table.isRoot());
        const ObjectPath triggers = table.child(ref(kind::Group, group::Triggers));
        const auto triggerPath = [&](const QString &name) {
            const Result<QList<ObjectNode>> nodes = cat().children(triggers);
            const ObjectNode *n = nodes ? byName(*nodes, name) : nullptr;
            return n ? triggers.child(n->ref) : triggers.child(ref(kind::Trigger, name));
        };
        Result<TriggerDef> row = cat().trigger(triggerPath(u"t_row"_s));
        QVERIFY2(row, qPrintable(row ? QString() : row.error().toString()));
        QVERIFY(!row->oid.isEmpty());
        QCOMPARE(row->schema, u"owl_cat"_s);
        QCOMPARE(row->table, u"trg_items"_s);
        QCOMPARE(row->timing, u"BEFORE"_s);
        QCOMPARE(row->events, (QStringList{u"INSERT"_s, u"UPDATE"_s}));
        QCOMPARE(row->updateColumns, (QStringList{u"total"_s, u"status"_s}));
        QVERIFY(row->forEachRow);
        QCOMPARE(row->when, u"new.total > 0::numeric"_s);
        QCOMPARE(row->function, u"owl_cat.trg_log"_s);
        QCOMPARE(row->functionArguments, (QStringList{u"a"_s, u"b c"_s}));
        QCOMPARE(row->enabled, u"ORIGIN"_s);
        QCOMPARE(row->comment, u"Row"_s);
        QVERIFY(!row->constraint);
        Result<TriggerDef> statement = cat().trigger(triggerPath(u"t_stmt"_s));
        QVERIFY2(statement, qPrintable(statement ? QString() : statement.error().toString()));
        QCOMPARE(statement->timing, u"AFTER"_s);
        QCOMPARE(statement->events, QStringList{u"DELETE"_s});
        QVERIFY(!statement->forEachRow);
        QCOMPARE(statement->oldTable, u"gone"_s);
        QVERIFY(statement->newTable.isEmpty());
        QVERIFY(statement->functionArguments.isEmpty());
        QCOMPARE(statement->enabled, u"DISABLED"_s);
        // By name on its table too (a new one has no OID yet).
        Result<TriggerDef> byNameOnly
            = cat().trigger(triggers.child(ref(kind::Trigger, u"t_row"_s)));
        QVERIFY(byNameOnly);
        QCOMPARE(byNameOnly->oid, row->oid);

        // Planned against itself, no change; copied, read back the same.
        for (const TriggerDef *t : {&*row, &*statement}) {
            const Result<DdlPlan> same = dialect.triggerChanges({.before = *t, .after = *t});
            QVERIFY(same);
            QVERIFY(same->steps.isEmpty());
            TriggerDef copy = *t;
            copy.name += u"_copy"_s;
            TriggerChange create;
            create.before.schema = t->schema;
            create.after = copy;
            runPlan(dialect.triggerChanges(create));
            Result<TriggerDef> back = cat().trigger(triggers.child(ref(kind::Trigger, copy.name)));
            QVERIFY2(back, qPrintable(back ? QString() : back.error().toString()));
            back->oid = copy.oid;
            back->definition = copy.definition;
            QCOMPARE(*back, copy);
            runPlan(dialect.dropObject(triggers.child(ref(kind::Trigger, copy.name)), false));
        }

        // In place: renamed, enabled always, comment dropped.
        TriggerChange change{.before = *row, .after = *row};
        change.after.name = u"t_row2"_s;
        change.after.enabled = u"ALWAYS"_s;
        change.after.comment.clear();
        Result<DdlPlan> plan = dialect.triggerChanges(change);
        QVERIFY(plan);
        QCOMPARE(plan->steps.size(), 3);
        runPlan(plan);
        Result<TriggerDef> renamed = cat().trigger(triggers.child(ref(kind::Trigger, u"t_row2"_s)));
        QVERIFY2(renamed, qPrintable(renamed ? QString() : renamed.error().toString()));
        QCOMPARE(renamed->oid, row->oid); // the same trigger
        QCOMPARE(renamed->enabled, u"ALWAYS"_s);
        QVERIFY(renamed->comment.isEmpty());

        // Redefined: dropped and created again, its state kept.
        change = TriggerChange{.before = *renamed, .after = *renamed};
        change.after.timing = u"AFTER"_s;
        change.after.events = {u"UPDATE"_s, u"DELETE"_s};
        change.after.updateColumns.clear();
        change.after.when = u"old.total > 1"_s; // DELETE: no NEW
        change.after.functionArguments = {u"x"_s};
        runPlan(dialect.triggerChanges(change));
        Result<TriggerDef> redefined
            = cat().trigger(triggers.child(ref(kind::Trigger, u"t_row2"_s)));
        QVERIFY2(redefined, qPrintable(redefined ? QString() : redefined.error().toString()));
        QVERIFY(redefined->oid != row->oid);
        QCOMPARE(redefined->timing, u"AFTER"_s);
        QCOMPARE(redefined->events, (QStringList{u"UPDATE"_s, u"DELETE"_s}));
        QCOMPARE(redefined->when, u"old.total > 1::numeric"_s);
        QCOMPARE(redefined->functionArguments, QStringList{u"x"_s});
        QCOMPARE(redefined->enabled, u"ALWAYS"_s);

        // It uses its table and its function.
        const Result<QList<DependencyDef>> uses = cat().dependencies(triggerPath(u"t_row2"_s));
        QVERIFY2(uses, qPrintable(uses ? QString() : uses.error().toString()));
        QCOMPARE(uses->size(), 2);
        QCOMPARE(uses->at(0).object.path.last().name, u"trg_items"_s);
        QCOMPARE(uses->at(1).object.path.last().kind, QString(kind::Function));
        QCOMPARE(uses->at(1).object.path.last().name, u"trg_log"_s);
        QVERIFY(!uses->at(1).usedBy);

        const Result<EditChoices> choices = cat().editChoices(schemaPath());
        QVERIFY(choices);
        QVERIFY(choices->tables.contains(u"trg_items"_s));
        QVERIFY(choices->triggerFunctions.contains(u"owl_cat.trg_log"_s));

        runPlan(dialect.dropObject(triggerPath(u"t_row2"_s), false));
        runPlan(dialect.dropObject(triggerPath(u"t_stmt"_s), false));
        const Result<QList<ObjectNode>> left = cat().children(triggers);
        QVERIFY(left);
        QVERIFY(left->isEmpty());
        exec(u"DROP TABLE owl_cat.trg_items"_s);
        exec(u"DROP FUNCTION owl_cat.trg_log()"_s);
    }

    // Sequences (decision 261): read with their owner column, identity and last value;
    // planned against themselves, copied, changed in one ALTER SEQUENCE, renamed keeping their
    // OID, restarted, dropped; what uses them.
    void sequences()
    {
        const IDialect &dialect = m_driver.dialect();
        exec(u"CREATE TABLE owl_cat.seq_items (id serial PRIMARY KEY, "
             "code bigint GENERATED ALWAYS AS IDENTITY, note text)"_s);
        exec(u"CREATE SEQUENCE owl_cat.seq_a AS integer INCREMENT 5 MINVALUE 10 MAXVALUE 1000 "
             "START 20 CACHE 3 CYCLE"_s);
        exec(u"COMMENT ON SEQUENCE owl_cat.seq_a IS 'Tickets'"_s);
        exec(u"SELECT nextval('owl_cat.seq_a')"_s);

        const ObjectPath a = nodePath(group::Sequences, u"seq_a"_s);
        QVERIFY(!a.isRoot());
        Result<SequenceDef> q = cat().sequence(a);
        QVERIFY2(q, qPrintable(q ? QString() : q.error().toString()));
        QCOMPARE(q->schema, u"owl_cat"_s);
        QCOMPARE(q->dataType, u"integer"_s);
        QCOMPARE(q->start, u"20"_s);
        QCOMPARE(q->increment, u"5"_s);
        QCOMPARE(q->minimum, u"10"_s);
        QCOMPARE(q->maximum, u"1000"_s);
        QCOMPARE(q->cache, u"3"_s);
        QVERIFY(q->cycle);
        QCOMPARE(q->comment, u"Tickets"_s);
        QCOMPARE(q->lastValue, u"30"_s); // written: 20, and the two cached after it
        QVERIFY(q->ownedByTable.isEmpty() && !q->identity);
        // By name too (a new one has no OID yet).
        QVERIFY(cat().sequence(groupPath(group::Sequences).child(ref(kind::Sequence, u"seq_a"_s))));
        QVERIFY(cat().ddl(a)->contains(u"COMMENT ON SEQUENCE owl_cat.seq_a IS 'Tickets'"_s));

        // A serial's sequence and an identity's: owned by their columns, used by their table.
        const ObjectPath serial = nodePath(group::Sequences, u"seq_items_id_seq"_s);
        Result<SequenceDef> owned = cat().sequence(serial);
        QVERIFY(owned);
        QCOMPARE(owned->ownedByTable, u"seq_items"_s);
        QCOMPARE(owned->ownedByColumn, u"id"_s);
        QVERIFY(!owned->identity);
        QVERIFY(owned->lastValue.isEmpty()); // nextval() not called yet
        QVERIFY(cat().ddl(serial)->contains(u"OWNED BY owl_cat.seq_items.id"_s));
        const Result<QList<DependencyDef>> users = cat().dependencies(serial);
        QVERIFY2(users, qPrintable(users ? QString() : users.error().toString()));
        QCOMPARE(users->size(), 1);
        QVERIFY(users->first().usedBy);
        QCOMPARE(users->first().object.path.last().name, u"seq_items"_s);
        const ObjectPath identityPath = nodePath(group::Sequences, u"seq_items_code_seq"_s);
        Result<SequenceDef> identity = cat().sequence(identityPath);
        QVERIFY(identity);
        QVERIFY(identity->identity);
        QCOMPARE(identity->ownedByColumn, u"code"_s);
        SequenceChange change{.before = *identity, .after = *identity};
        change.after.cache = u"10"_s;
        runPlan(dialect.sequenceChanges(change));
        QCOMPARE(cat().sequence(identityPath)->cache, u"10"_s);
        change.after.ownedByTable.clear();
        change.after.ownedByColumn.clear();
        QVERIFY(!dialect.sequenceChanges(change));

        // Planned against itself, no change; copied, read back the same.
        QVERIFY(dialect.sequenceChanges({.before = *q, .after = *q})->steps.isEmpty());
        SequenceDef copy = *q;
        copy.name = u"seq_copy"_s;
        copy.lastValue.clear();
        SequenceChange create;
        create.before.schema = copy.schema;
        create.after = copy;
        runPlan(dialect.sequenceChanges(create));
        const ObjectPath copyPath
            = groupPath(group::Sequences).child(ref(kind::Sequence, u"seq_copy"_s));
        Result<SequenceDef> back = cat().sequence(copyPath);
        QVERIFY2(back, qPrintable(back ? QString() : back.error().toString()));
        QCOMPARE(*back, copy);
        runPlan(dialect.dropObject(copyPath, false));

        // Changed: a bigint without a maximum, owned by a column, renamed (the same OID),
        // without a comment.
        change = SequenceChange{.before = *q, .after = *q};
        change.after.dataType = u"bigint"_s;
        change.after.maximum.clear();
        change.after.cycle = false;
        change.after.ownedByTable = u"seq_items"_s;
        change.after.ownedByColumn = u"note"_s;
        change.after.name = u"seq_b"_s;
        change.after.comment.clear();
        runPlan(dialect.sequenceChanges(change));
        const ObjectPath b = nodePath(group::Sequences, u"seq_b"_s);
        QCOMPARE(b.last().oid, a.last().oid);
        Result<SequenceDef> changed = cat().sequence(b);
        QVERIFY2(changed, qPrintable(changed ? QString() : changed.error().toString()));
        QCOMPARE(changed->dataType, u"bigint"_s);
        QCOMPARE(changed->maximum, u"9223372036854775807"_s);
        QVERIFY(!changed->cycle);
        QCOMPARE(changed->ownedByTable, u"seq_items"_s);
        QCOMPARE(changed->ownedByColumn, u"note"_s);
        QVERIFY(changed->comment.isEmpty());

        // Restarted: nextval() gives the value.
        runPlan(dialect.restartSequence(b, u"500"_s));
        Statement next;
        next.sql = u"SELECT nextval('owl_cat.seq_b')"_s;
        Result<std::unique_ptr<IResultCursor>> c = m_conn->execute(next, {});
        QVERIFY(c);
        const Result<RowBatch> batch = (*c)->fetch(1);
        (*c)->close();
        QVERIFY(batch && batch->rowCount() == 1);
        QCOMPARE(batch->at(0, 0).toInt(), 500);

        runPlan(dialect.dropObject(b, false));
        exec(u"DROP TABLE owl_cat.seq_items"_s);
        QVERIFY(!names(*cat().children(groupPath(group::Sequences))).contains(u"seq_b"_s));
    }

    // Extensions (decision 263): what the server offers, one created at an old version, read
    // with its update targets and members (a member function opening read-only), updated, moved
    // and commented in one transaction, another created with CASCADE and their dependencies,
    // dropped.
    // The server's roles (decision 265): the Roles group after the databases, a group role and a
    // login role created as the editor does (the password hashed), read back, their choices and
    // DDL, logging in with the password, a rename, and a drop that gives the role's objects away.
    void roles()
    {
        exec(u"DROP TABLE IF EXISTS owl_cat_owned"_s);
        exec(u"DROP ROLE IF EXISTS owl_cat_role, owl_cat_role2, owl_cat_group"_s);
        const Result<QList<ObjectNode>> root = cat().children({});
        QVERIFY(root);
        QCOMPARE(root->last().ref, ref(kind::Group, group::Roles));
        QCOMPARE(root->last().icon, u"users"_s);
        const ObjectPath rolesPath = ObjectPath{}.child(ref(kind::Group, group::Roles));

        RoleDef group;
        group.name = u"owl_cat_group"_s;
        runPlan(m_driver.dialect().roleChanges({.before = {}, .after = group}));
        RoleDef role;
        role.name = u"owl_cat_role"_s;
        role.canLogin = true;
        role.createDb = true;
        role.connectionLimit = 3;
        role.validUntil = u"2031-06-01 00:00:00+00"_s;
        role.password = u"Owl pässword"_s;
        role.comment = u"Catalog test"_s;
        role.memberOf = {{.role = u"owl_cat_group"_s, .admin = true}};
        runPlan(m_driver.dialect().roleChanges({.before = {}, .after = role}));

        Result<QList<ObjectNode>> roles = cat().children(rolesPath);
        QVERIFY2(roles, qPrintable(roles ? QString() : roles.error().toString()));
        QVERIFY(std::ranges::none_of(
            *roles, [](const ObjectNode &n) { return n.ref.name.startsWith(u"pg_"); }));
        const ObjectNode *login = byName(*roles, u"owl_cat_role"_s);
        QVERIFY(login);
        QVERIFY(login->badges.value(u"login"_s).toBool());
        QCOMPARE(login->icon, u"user"_s);
        QCOMPARE(login->badges.value(u"comment"_s).toString(), u"Catalog test"_s);
        QCOMPARE(byName(*roles, u"owl_cat_group"_s)->icon, u"users"_s);
        const ObjectPath rolePath = rolesPath.child(login->ref);

        Result<RoleDef> read = cat().role(rolePath);
        QVERIFY2(read, qPrintable(read ? QString() : read.error().toString()));
        QCOMPARE(read->name, u"owl_cat_role"_s);
        QVERIFY(read->canLogin && read->createDb && read->inherit);
        QVERIFY(!read->superuser && !read->createRole && !read->replication && !read->bypassRls);
        QCOMPARE(read->connectionLimit, 3);
        QVERIFY2(read->validUntil.startsWith(u"2031-06-01"_s), qPrintable(read->validUntil));
        QVERIFY(read->password.isEmpty());
        QCOMPARE(read->comment, u"Catalog test"_s);
        QCOMPARE(read->memberOf,
                 (QList<RoleMembership>{{.role = u"owl_cat_group"_s, .admin = true}}));
        QCOMPARE(read->oid, login->ref.oid);
        Result<RoleDef> readGroup
            = cat().role(rolesPath.child(ref(kind::Role, u"owl_cat_group"_s)));
        QVERIFY(readGroup && !readGroup->canLogin);
        QCOMPARE(readGroup->members,
                 (QList<RoleMembership>{{.role = u"owl_cat_role"_s, .admin = true}}));

        // Memberships pick from every role, the predefined ones last.
        const Result<EditChoices> choices = cat().editChoices(rolePath);
        QVERIFY(choices);
        QVERIFY(choices->roles.contains(u"owl_cat_group"_s));
        QVERIFY(choices->roles.contains(u"pg_monitor"_s));
        QVERIFY(choices->roles.last().startsWith(u"pg_"_s));
        // The DDL makes it again, without its password.
        const Result<QString> ddl = cat().ddl(rolePath);
        QVERIFY2(ddl, qPrintable(ddl ? QString() : ddl.error().toString()));
        QVERIFY2(ddl->startsWith(u"CREATE ROLE \"owl_cat_role\" WITH LOGIN CREATEDB CONNECTION "
                                 "LIMIT 3 VALID UNTIL '2031-06-01"_s),
                 qPrintable(*ddl));
        QVERIFY(ddl->contains(u"GRANT \"owl_cat_group\" TO \"owl_cat_role\" WITH ADMIN OPTION;"_s));
        QVERIFY(!ddl->contains(u"PASSWORD"_s));

        // The hashed password logs in (the server compares it to the stored verifier).
        ConnectionParams params = m_server.params;
        params.user = u"owl_cat_role"_s;
        params.password = u"Owl pässword"_s;
        std::unique_ptr<IConnection> as = m_driver.createConnection();
        const Result<void> opened = as->open(params);
        QVERIFY2(opened, qPrintable(opened ? QString() : opened.error().toString()));
        as->close();
        params.password = u"wrong"_s;
        QVERIFY(!m_driver.createConnection()->open(params));

        // Renamed, by its OID; a membership given up.
        RoleDef renamed = *read;
        renamed.name = u"owl_cat_role2"_s;
        renamed.memberOf.clear();
        runPlan(m_driver.dialect().roleChanges({.before = *read, .after = renamed}));
        read = cat().role(rolePath);
        QVERIFY(read);
        QCOMPARE(read->name, u"owl_cat_role2"_s);
        QVERIFY(read->memberOf.isEmpty());

        // Owning a table, it can't be dropped; given away first, it can.
        exec(u"CREATE TABLE owl_cat_owned (id int)"_s);
        exec(u"ALTER TABLE owl_cat_owned OWNER TO owl_cat_role2"_s);
        Result<DdlPlan> drop
            = m_driver.dialect().dropRole(roleNamed(u"owl_cat_role2"_s), false, {}, {}, false);
        QVERIFY(drop);
        QVERIFY(!m_conn->execute(
            {.sql = drop->steps.first().sql, .params = {}, .origin = StatementOrigin::User}, {}));
        runPlan(m_driver.dialect().dropRole(roleNamed(u"owl_cat_role2"_s), false, {},
                                            m_server.params.user, true));
        QVERIFY(!cat().role(rolePath));
        runPlan(m_driver.dialect().dropRole(roleNamed(u"owl_cat_group"_s), false, {}, {}, false));
        exec(u"DROP TABLE owl_cat_owned"_s);
    }

    void privileges()
    {
        // Leftovers of a failed run: DROP OWNED takes their privileges along.
        exec(u"DROP SCHEMA IF EXISTS owl_cat_priv CASCADE"_s);
        exec(u"DO $$ BEGIN IF EXISTS (SELECT FROM pg_roles WHERE rolname = 'owl_cat_grantee') "
             "THEN DROP OWNED BY owl_cat_grantee; DROP ROLE owl_cat_grantee; END IF; "
             "IF EXISTS (SELECT FROM pg_roles WHERE rolname = 'owl_cat_maker') "
             "THEN DROP OWNED BY owl_cat_maker; DROP ROLE owl_cat_maker; END IF; END $$"_s);
        exec(u"CREATE ROLE owl_cat_maker"_s);
        exec(u"CREATE SCHEMA owl_cat_priv"_s);
        exec(u"CREATE TABLE owl_cat_priv.items (id int, note text)"_s);
        exec(u"CREATE SEQUENCE owl_cat_priv.counter"_s);
        exec(u"CREATE VIEW owl_cat_priv.recent AS SELECT id FROM owl_cat_priv.items"_s);
        exec(u"CREATE FUNCTION owl_cat_priv.twice(n integer) RETURNS integer LANGUAGE sql "
             "AS 'SELECT n * 2'"_s);
        const QString database = m_server.params.database;
        const ObjectPath rolesPath = ObjectPath{}.child(ref(kind::Group, group::Roles));

        // What the tab offers: each kind's privileges, this database's objects (not the system
        // ones), the schemas for default privileges.
        const Result<EditChoices> choices
            = cat().editChoices(rolesPath.child(ref(kind::Role, QString())));
        QVERIFY2(choices, qPrintable(choices ? QString() : choices.error().toString()));
        QCOMPARE(choices->privileges.value(kind::Sequence),
                 (QStringList{u"USAGE"_s, u"SELECT"_s, u"UPDATE"_s}));
        QCOMPARE(choices->privileges.value(kind::Database),
                 (QStringList{u"CREATE"_s, u"CONNECT"_s, u"TEMPORARY"_s}));
        QVERIFY(choices->privileges.value(kind::Table).startsWith(u"SELECT"_s));
        QCOMPARE(choices->defaultPrivileges.value(u"types"_s), QStringList{u"USAGE"_s});
        const PrivilegeObject items{
            .kind = u"table"_s, .schema = u"owl_cat_priv"_s, .name = u"items"_s, .arguments = {}};
        const PrivilegeObject twice{.kind = u"function"_s,
                                    .schema = u"owl_cat_priv"_s,
                                    .name = u"twice"_s,
                                    .arguments = u"n integer"_s};
        const PrivilegeObject db{
            .kind = u"database"_s, .schema = {}, .name = database, .arguments = {}};
        QVERIFY(choices->privilegeObjects.contains(items));
        QVERIFY(choices->privilegeObjects.contains(twice));
        QVERIFY(choices->privilegeObjects.contains(db));
        QVERIFY(choices->schemas.contains(u"owl_cat_priv"_s));
        QVERIFY(std::ranges::none_of(choices->privilegeObjects, [](const PrivilegeObject &o) {
            return o.schema == u"pg_catalog"_s || o.name == u"pg_catalog"_s;
        }));

        // A new role with privileges of every kind, defaults and the grant option.
        const auto grant = [](const PrivilegeObject &o, const QString &p, bool option = false) {
            return PrivilegeGrant{.object = o, .privilege = p, .grantOption = option};
        };
        const PrivilegeObject schema{
            .kind = u"schema"_s, .schema = {}, .name = u"owl_cat_priv"_s, .arguments = {}};
        const PrivilegeObject counter{.kind = u"sequence"_s,
                                      .schema = u"owl_cat_priv"_s,
                                      .name = u"counter"_s,
                                      .arguments = {}};
        const PrivilegeObject recent{
            .kind = u"view"_s, .schema = u"owl_cat_priv"_s, .name = u"recent"_s, .arguments = {}};
        RoleDef role;
        role.name = u"owl_cat_grantee"_s;
        role.privileges = {grant(db, u"CONNECT"_s, true), grant(schema, u"USAGE"_s),
                           grant(counter, u"USAGE"_s),    grant(counter, u"SELECT"_s),
                           grant(items, u"SELECT"_s),     grant(items, u"UPDATE"_s, true),
                           grant(recent, u"SELECT"_s),    grant(twice, u"EXECUTE"_s)};
        // (Every schema's first, as read.)
        role.defaultPrivileges = {DefaultPrivilege{.owner = u"owl_cat_maker"_s,
                                                   .schema = {},
                                                   .objects = u"functions"_s,
                                                   .privilege = u"EXECUTE"_s,
                                                   .grantOption = true},
                                  DefaultPrivilege{.owner = u"owl_cat_maker"_s,
                                                   .schema = u"owl_cat_priv"_s,
                                                   .objects = u"tables"_s,
                                                   .privilege = u"SELECT"_s,
                                                   .grantOption = false}};
        runPlan(m_driver.dialect().roleChanges({.before = {}, .after = role}));
        exec(u"GRANT SELECT (note), UPDATE (note) ON owl_cat_priv.items TO owl_cat_grantee"_s);

        // Read back as given (in the order the tab shows), the column privileges as lines.
        const ObjectPath rolePath = rolesPath.child(ref(kind::Role, u"owl_cat_grantee"_s));
        Result<RoleDef> read = cat().role(rolePath);
        QVERIFY2(read, qPrintable(read ? QString() : read.error().toString()));
        QCOMPARE(read->privileges, role.privileges);
        QCOMPARE(read->defaultPrivileges, role.defaultPrivileges);
        QCOMPARE(read->columnPrivileges,
                 QStringList{u"owl_cat_priv.items (note): SELECT, UPDATE"_s});
        // The DDL grants them too.
        const Result<QString> ddl = cat().ddl(rolePath);
        QVERIFY(ddl);
        QVERIFY2(ddl->contains(u"GRANT EXECUTE ON FUNCTION \"owl_cat_priv\".\"twice\"(n integer) "
                               "TO \"owl_cat_grantee\";"_s),
                 qPrintable(*ddl));
        // A table owl_cat_maker creates later comes with SELECT for it.
        exec(u"GRANT CREATE ON SCHEMA owl_cat_priv TO owl_cat_maker"_s);
        exec(u"SET ROLE owl_cat_maker"_s);
        exec(u"CREATE TABLE owl_cat_priv.later (id int)"_s);
        exec(u"RESET ROLE"_s);
        read = cat().role(rolePath);
        QVERIFY(read);
        const PrivilegeObject later{
            .kind = u"table"_s, .schema = u"owl_cat_priv"_s, .name = u"later"_s, .arguments = {}};
        QVERIFY(read->privileges.contains(grant(later, u"SELECT"_s)));

        // Changed: revoked, the grant option taken away and given, a default revoked.
        RoleDef changed = *read;
        changed.privileges
            = {grant(db, u"CONNECT"_s), grant(db, u"TEMPORARY"_s), grant(items, u"SELECT"_s, true),
               grant(items, u"UPDATE"_s), grant(twice, u"EXECUTE"_s)};
        changed.defaultPrivileges.removeFirst();
        runPlan(m_driver.dialect().roleChanges({.before = *read, .after = changed}));
        read = cat().role(rolePath);
        QVERIFY(read);
        QCOMPARE(read->privileges, changed.privileges);
        QCOMPARE(read->defaultPrivileges, changed.defaultPrivileges);

        // Its privileges and defaults go with DROP OWNED; then it drops.
        runPlan(m_driver.dialect().dropRole(roleNamed(u"owl_cat_grantee"_s), false, {}, {}, true));
        QVERIFY(!cat().role(rolePath));
        exec(u"DROP SCHEMA owl_cat_priv CASCADE"_s);
        exec(u"DROP OWNED BY owl_cat_maker"_s);
        exec(u"DROP ROLE owl_cat_maker"_s);
    }

    void extensions()
    {
        const IDialect &dialect = m_driver.dialect();
        exec(u"DROP EXTENSION IF EXISTS earthdistance, cube, hstore CASCADE"_s);
        const ObjectPath group = dbPath().child(ref(kind::Group, group::Extensions));
        const ObjectPath fresh = group.child(ref(kind::Extension, QString()));

        // New Extension…'s choices: hstore with its versions, not installed; the schemas.
        const Result<EditChoices> choices = cat().editChoices(fresh);
        QVERIFY2(choices, qPrintable(choices ? QString() : choices.error().toString()));
        const auto offered
            = std::ranges::find(choices->extensions, u"hstore"_s, &AvailableExtension::name);
        QVERIFY(offered != choices->extensions.end());
        QVERIFY(offered->installedVersion.isEmpty());
        QCOMPARE(offered->versions.first(), offered->defaultVersion);
        QVERIFY(offered->versions.contains(u"1.4"_s));
        QVERIFY(offered->schema.isEmpty());
        QVERIFY(choices->schemas.contains(u"owl_cat"_s) && choices->schemas.contains(u"public"_s));
        QVERIFY(!choices->schemas.contains(u"pg_catalog"_s));
        // Not offered for a path elsewhere.
        QVERIFY(cat().editChoices(schemaPath())->extensions.isEmpty());

        ExtensionDef created;
        created.name = u"hstore"_s;
        created.schema = u"public"_s;
        created.version = u"1.4"_s;
        created.comment = u"Pairs"_s;
        runPlan(dialect.extensionChanges({.before = {}, .after = created}));

        // Read by its name (a new one's path), then by its OID as the tree has it.
        Result<ExtensionDef> hstore
            = cat().extension(group.child(ref(kind::Extension, u"hstore"_s)));
        QVERIFY2(hstore, qPrintable(hstore ? QString() : hstore.error().toString()));
        const Result<QList<ObjectNode>> nodes = cat().children(group);
        QVERIFY(nodes);
        const ObjectNode *node = byName(*nodes, u"hstore"_s);
        QVERIFY(node);
        const ObjectPath path = group.child(node->ref);
        QCOMPARE(hstore->oid, node->ref.oid);
        QCOMPARE(hstore->schema, u"public"_s);
        QCOMPARE(hstore->version, u"1.4"_s);
        QCOMPARE(hstore->comment, u"Pairs"_s);
        QVERIFY(hstore->relocatable);
        QVERIFY(hstore->updates.contains(offered->defaultVersion));
        QVERIFY(!hstore->updates.contains(u"1.4"_s));
        // Its objects: the hstore type (a base type, not in the tree) and its functions (in the
        // tree's Functions group, read-only in their editor).
        const auto member = [&](const QString &name) -> const ExtensionMember * {
            const auto it = std::ranges::find(hstore->members, name, &ExtensionMember::name);
            return it == hstore->members.end() ? nullptr : &*it;
        };
        const ExtensionMember *type = member(u"public.hstore"_s);
        QVERIFY(type);
        QCOMPARE(type->kind, u"type"_s);
        QVERIFY(type->object.path.isRoot());
        const ExtensionMember *function = member(u"public.akeys(public.hstore)"_s);
        QVERIFY(function);
        QCOMPARE(function->kind, u"function"_s);
        QCOMPARE(function->object.path.last().kind, QString(kind::Function));
        QCOMPARE(function->object.path.last().name, u"akeys"_s);
        QCOMPARE(function->object.path.parts.at(2).name, QString(group::Functions));
        QCOMPARE(cat().extensionOf(function->object.path).value_or(QString()), u"hstore"_s);
        QCOMPARE(cat().extensionOf(nodePath(group::Tables, u"orders"_s)).value_or(u"?"_s),
                 QString());
        Result<QString> ddl = cat().ddl(path);
        QVERIFY(ddl);
        QCOMPARE(*ddl, u"CREATE EXTENSION hstore WITH SCHEMA public VERSION '1.4';"_s);

        // Updated to the default version, moved and commented in one transaction.
        ExtensionChange change{.before = *hstore, .after = *hstore};
        change.after.version = offered->defaultVersion;
        change.after.schema = u"owl_cat"_s;
        change.after.comment = u"Key-value pairs"_s;
        runPlan(dialect.extensionChanges(change));
        hstore = cat().extension(path);
        QVERIFY(hstore);
        QCOMPARE(hstore->version, offered->defaultVersion);
        QCOMPARE(hstore->schema, u"owl_cat"_s);
        QCOMPARE(hstore->comment, u"Key-value pairs"_s);
        QVERIFY(hstore->updates.isEmpty());
        QVERIFY(member(u"owl_cat.akeys(owl_cat.hstore)"_s));
        // An update it has no path to is refused before it runs.
        change = {.before = *hstore, .after = *hstore};
        change.after.version = u"1.4"_s;
        QVERIFY(!dialect.extensionChanges(change));

        // CASCADE creates what it requires; each lists the other.
        ExtensionDef distance;
        distance.name = u"earthdistance"_s;
        distance.cascade = true;
        runPlan(dialect.extensionChanges({.before = {}, .after = distance}));
        const auto dependencies = [&](const QString &name) {
            QStringList out;
            const Result<QList<DependencyDef>> found
                = cat().dependencies(group.child(ref(kind::Extension, name)));
            if (found) {
                for (const DependencyDef &d : *found)
                    out << (d.usedBy ? u"by "_s : u"uses "_s) + d.object.path.last().name;
            }
            return out;
        };
        QCOMPARE(dependencies(u"earthdistance"_s), QStringList{u"uses cube"_s});
        QCOMPARE(dependencies(u"cube"_s), QStringList{u"by earthdistance"_s});
        QCOMPARE(dependencies(u"hstore"_s), QStringList());

        // Dropped: cube only with CASCADE (earthdistance needs it).
        const ObjectPath cube = group.child(ref(kind::Extension, u"cube"_s));
        Statement refusedDrop;
        refusedDrop.sql = dialect.dropObject(cube, false)->steps.first().sql;
        QVERIFY(!m_conn->execute(refusedDrop, {}));
        runPlan(dialect.dropObject(cube, true));
        runPlan(dialect.dropObject(path, false));
        const Result<QList<ObjectNode>> left = cat().children(group);
        QVERIFY(left);
        QVERIFY(!byName(*left, u"earthdistance"_s) && !byName(*left, u"hstore"_s));
    }

    // Types (decision 262): each variety read (by OID and by name), created from what was
    // read and read back the same, changed on the server (enum values renamed and added in one
    // transaction, a domain's default and checks, a composite's attributes, a range dropped and
    // created again), renamed keeping the OID; what uses them.
    void types()
    {
        const IDialect &dialect = m_driver.dialect();
        exec(u"CREATE TYPE owl_cat.addr AS (street text, city text COLLATE \"C\", zip int)"_s);
        exec(u"COMMENT ON TYPE owl_cat.addr IS 'Where'"_s);
        exec(u"CREATE TYPE owl_cat.span AS RANGE (SUBTYPE = float8, SUBTYPE_DIFF = float8mi)"_s);
        exec(u"CREATE DOMAIN owl_cat.code AS varchar(8) COLLATE \"C\" DEFAULT 'AA' NOT NULL "
             "CONSTRAINT code_upper CHECK (VALUE = upper(VALUE))"_s);
        exec(u"CREATE TYPE owl_cat.feel AS ENUM ('sad', 'happy')"_s);
        exec(u"CREATE TABLE owl_cat.places (id int, at owl_cat.addr, c owl_cat.code, "
             "f owl_cat.feel)"_s);
        exec(u"CREATE FUNCTION owl_cat.city_of(a owl_cat.addr) RETURNS text LANGUAGE sql "
             "AS 'SELECT a.city'"_s);
        const auto read = [this](const QString &name) {
            const ObjectPath path = nodePath(group::Types, name);
            Result<TypeDef> t = cat().type(path);
            if (!t)
                qWarning() << name << t.error().toString();
            return t;
        };
        const auto member = [](const QString &name) {
            return TypeMember{
                .name = name, .type = {}, .collation = {}, .expression = {}, .origin = name};
        };

        Result<TypeDef> mood = read(u"feel"_s);
        QVERIFY(mood);
        QCOMPARE(mood->variety, u"enum"_s);
        QCOMPARE(mood->values, (QList<TypeMember>{member(u"sad"_s), member(u"happy"_s)}));
        QVERIFY(cat().type(groupPath(group::Types).child(ref(kind::Type, u"feel"_s))));

        Result<TypeDef> posint = read(u"posint"_s);
        QVERIFY(posint);
        QCOMPARE(posint->variety, u"domain"_s);
        QCOMPARE(posint->baseType, u"integer"_s);
        QVERIFY(posint->collation.isEmpty() && !posint->notNull);
        QCOMPARE(posint->checks.size(), 1);
        QCOMPARE(posint->checks.first().name, u"posint_check"_s);
        QCOMPARE(posint->checks.first().expression, u"VALUE > 0"_s);

        Result<TypeDef> code = read(u"code"_s);
        QVERIFY(code);
        QCOMPARE(code->baseType, u"character varying(8)"_s);
        QCOMPARE(code->collation, u"C"_s);
        QCOMPARE(code->defaultValue, u"'AA'::character varying"_s);
        QVERIFY(code->notNull);

        Result<TypeDef> addr = read(u"addr"_s);
        QVERIFY(addr);
        QCOMPARE(addr->variety, u"composite"_s);
        QCOMPARE(addr->comment, u"Where"_s);
        QCOMPARE(addr->attributes.size(), 3);
        QCOMPARE(addr->attributes.at(1).name, u"city"_s);
        QCOMPARE(addr->attributes.at(1).type, u"text"_s);
        QCOMPARE(addr->attributes.at(1).collation, u"C"_s);
        QVERIFY(addr->attributes.at(0).collation.isEmpty());

        Result<TypeDef> span = read(u"span"_s);
        QVERIFY(span);
        QCOMPARE(span->variety, u"range"_s);
        QCOMPARE(span->subtype, u"double precision"_s);
        QCOMPARE(span->subtypeDiff, u"float8mi"_s);
        QVERIFY(span->subtypeOpClass.isEmpty() && span->canonical.isEmpty());

        // The DDL: what creates it again.
        QCOMPARE(*cat().ddl(nodePath(group::Types, u"addr"_s)),
                 u"CREATE TYPE owl_cat.addr AS (\n    street text,\n    city text COLLATE \"C\",\n"
                 "    zip integer\n);\nCOMMENT ON TYPE owl_cat.addr IS 'Where';\n"_s);
        QCOMPARE(*cat().ddl(nodePath(group::Types, u"code"_s)),
                 u"CREATE DOMAIN owl_cat.code AS character varying(8) COLLATE \"C\" "
                 "DEFAULT 'AA'::character varying NOT NULL\n"
                 "    CONSTRAINT code_upper CHECK (VALUE::text = upper(VALUE::text));\n"_s);
        QCOMPARE(*cat().ddl(nodePath(group::Types, u"span"_s)),
                 u"CREATE TYPE owl_cat.span AS RANGE (SUBTYPE = double precision, "
                 "SUBTYPE_DIFF = float8mi);\n"_s);

        // Each copied under another name: read back the same.
        for (const Result<TypeDef> &original : {mood, code, addr, span}) {
            TypeDef copy = *original;
            copy.name += u"_copy"_s;
            TypeChange create;
            create.before.schema = copy.schema;
            create.after = copy;
            runPlan(dialect.typeChanges(create));
            Result<TypeDef> back = read(copy.name);
            QVERIFY(back);
            back->oid.clear();
            copy.oid.clear();
            for (TypeMember &m : copy.checks) // named as the server named them
                m.origin = m.name;
            QCOMPARE(*back, copy);
            QVERIFY(dialect.typeChanges({.before = *back, .after = *back})->steps.isEmpty());
            runPlan(dialect.dropObject(nodePath(group::Types, copy.name), false));
        }

        // An enum: one value renamed, two added around it, in one transaction; renamed, the
        // same OID.
        const QString moodOid = nodePath(group::Types, u"feel"_s).last().oid;
        TypeChange change{.before = *mood, .after = *mood};
        change.after.values
            = {TypeMember{
                   .name = u"awful"_s, .type = {}, .collation = {}, .expression = {}, .origin = {}},
               member(u"sad"_s), member(u"happy"_s)};
        change.after.values[1].name = u"unhappy"_s;
        change.after.values << TypeMember{
            .name = u"elated"_s, .type = {}, .collation = {}, .expression = {}, .origin = {}};
        change.after.name = u"feeling"_s;
        runPlan(dialect.typeChanges(change));
        Result<TypeDef> feeling = read(u"feeling"_s);
        QVERIFY(feeling);
        QCOMPARE(nodePath(group::Types, u"feeling"_s).last().oid, moodOid);
        QCOMPARE(feeling->values,
                 (QList<TypeMember>{member(u"awful"_s), member(u"unhappy"_s), member(u"happy"_s),
                                    member(u"elated"_s)}));

        // A domain: no default, a check changed, one added, the comment.
        change = {.before = *code, .after = *code};
        change.after.defaultValue.clear();
        change.after.notNull = false;
        change.after.checks.first().expression = u"VALUE = lower(VALUE)"_s;
        change.after.checks << TypeMember{.name = u"code_long"_s,
                                          .type = {},
                                          .collation = {},
                                          .expression = u"length(VALUE) > 1"_s,
                                          .origin = {}};
        change.after.comment = u"Codes"_s;
        runPlan(dialect.typeChanges(change));
        Result<TypeDef> lower = read(u"code"_s);
        QVERIFY(lower);
        QVERIFY(lower->defaultValue.isEmpty() && !lower->notNull);
        QCOMPARE(lower->checks.size(), 2);
        QCOMPARE(lower->checks.at(0).name, u"code_long"_s);
        QCOMPARE(lower->checks.at(1).expression, u"VALUE::text = lower(VALUE::text)"_s);
        QCOMPARE(lower->comment, u"Codes"_s);

        // A composite a column uses: an attribute dropped, one renamed, one added.
        change = {.before = *addr, .after = *addr};
        change.after.attributes.removeAt(2);
        change.after.attributes[0].name = u"line1"_s;
        change.after.attributes << TypeMember{.name = u"country"_s,
                                              .type = u"char(2)"_s,
                                              .collation = {},
                                              .expression = {},
                                              .origin = {}};
        runPlan(dialect.typeChanges(change));
        Result<TypeDef> where = read(u"addr"_s);
        QVERIFY(where);
        QStringList attributes;
        for (const TypeMember &m : where->attributes)
            attributes << m.name + u' ' + m.type + u' ' + m.collation;
        QCOMPARE(attributes,
                 (QStringList{u"line1 text "_s, u"city text C"_s, u"country character(2) "_s}));

        // A range: dropped and created again with a new subtype.
        change = {.before = *span, .after = *span};
        change.after.subtype = u"numeric"_s;
        change.after.subtypeDiff.clear();
        runPlan(dialect.typeChanges(change));
        Result<TypeDef> numeric = read(u"span"_s);
        QVERIFY(numeric);
        QCOMPARE(numeric->subtype, u"numeric"_s);

        // What uses the composite: the table with a column of it and the function taking it.
        const Result<QList<DependencyDef>> users
            = cat().dependencies(nodePath(group::Types, u"addr"_s));
        QVERIFY2(users, qPrintable(users ? QString() : users.error().toString()));
        QStringList usedBy;
        for (const DependencyDef &d : *users)
            usedBy << (d.usedBy ? u"by "_s : u"uses "_s) + d.object.path.last().kind + u' '
                    + d.object.path.last().name;
        QCOMPARE(usedBy, (QStringList{u"by function city_of"_s, u"by table places"_s}));
        // The domain and the renamed enum are used by the table, below its group; the domain
        // uses nothing of the database's own.
        for (const QString &name : {u"code"_s, u"feeling"_s}) {
            const Result<QList<DependencyDef>> found
                = cat().dependencies(nodePath(group::Types, name));
            QVERIFY(found);
            QCOMPARE(found->size(), 1);
            QVERIFY(found->first().usedBy);
            QCOMPARE(found->first().object.path.last().name, u"places"_s);
            QCOMPARE(found->first().object.path.parts.at(2).name, QString(group::Tables));
        }

        // Retyped: refused by the server while a column uses the type; once none does,
        // done.
        change = {.before = *where, .after = *where};
        change.after.attributes[1].type = u"varchar(80)"_s;
        change.after.attributes[1].collation.clear();
        Result<DdlPlan> retype = dialect.typeChanges(change);
        QVERIFY(retype);
        Statement refusedRetype;
        refusedRetype.sql = retype->steps.first().sql;
        QVERIFY(!m_conn->execute(refusedRetype, {}));
        exec(u"DROP TABLE owl_cat.places"_s);
        runPlan(retype);
        QCOMPARE(read(u"addr"_s)->attributes.at(1).type, u"character varying(80)"_s);

        exec(u"DROP FUNCTION owl_cat.city_of(owl_cat.addr)"_s);
        exec(u"DROP TYPE owl_cat.addr, owl_cat.span, owl_cat.feeling"_s);
        exec(u"DROP DOMAIN owl_cat.code"_s);
    }

    void routines()
    {
        const IDialect &dialect = m_driver.dialect();
        const auto routinePath = [&](QLatin1StringView group, const QString &display) {
            const Result<QList<ObjectNode>> nodes = cat().children(groupPath(group));
            if (nodes)
                for (const ObjectNode &n : *nodes)
                    if (n.displayName == display)
                        return groupPath(group).child(n.ref);
            return ObjectPath{};
        };
        const auto read = [&](QLatin1StringView group, const QString &display) {
            const ObjectPath path = routinePath(group, display);
            if (path.isRoot())
                qWarning("no routine %s", qPrintable(display));
            return cat().routine(path);
        };

        // As written by hand: overloads, defaults, OUT, VARIADIC, a table, options, SET.
        exec(u"CREATE FUNCTION owl_cat.add_one(a integer, b integer DEFAULT 1) RETURNS integer "
             "LANGUAGE sql IMMUTABLE STRICT PARALLEL SAFE AS $$ SELECT a + b $$"_s);
        exec(u"CREATE FUNCTION owl_cat.add_one(t text) RETURNS text LANGUAGE sql "
             "AS $$ SELECT t || '1' $$"_s);
        exec(u"COMMENT ON FUNCTION owl_cat.add_one(text) IS 'Text'"_s);
        exec(u"CREATE FUNCTION owl_cat.stats(VARIADIC v numeric[], OUT lo numeric, "
             "OUT hi numeric) LANGUAGE plpgsql STABLE SECURITY DEFINER "
             "SET search_path = owl_cat, pg_temp AS $f$ BEGIN lo := 0; hi := 1; END $f$"_s);
        exec(u"CREATE FUNCTION owl_cat.big(n integer) RETURNS TABLE (id integer, label text) "
             "LANGUAGE sql ROWS 50 AS $$ SELECT g, g::text FROM generate_series(1, n) g $$"_s);
        exec(u"CREATE PROCEDURE owl_cat.touch(INOUT n integer) LANGUAGE plpgsql "
             "AS $$ BEGIN n := n + 1; END $$"_s);

        Result<RoutineDef> addInt = read(group::Functions, u"add_one(a integer, b integer)"_s);
        QVERIFY2(addInt, qPrintable(addInt ? QString() : addInt.error().toString()));
        QCOMPARE(addInt->kind, QString(kind::Function));
        QCOMPARE(addInt->language, u"sql"_s);
        QCOMPARE(addInt->returnType, u"integer"_s);
        QCOMPARE(addInt->arguments.size(), 2);
        QCOMPARE(addInt->arguments.at(0).name, u"a"_s);
        QCOMPARE(addInt->arguments.at(0).mode, u"IN"_s);
        QCOMPARE(addInt->arguments.at(1).defaultValue, u"1"_s);
        QCOMPARE(addInt->volatility, u"IMMUTABLE"_s);
        QVERIFY(addInt->strict);
        QCOMPARE(addInt->parallel, u"SAFE"_s);
        QCOMPARE(addInt->cost, 100.0);
        QCOMPARE(addInt->body.trimmed(), u"SELECT a + b"_s);
        Result<RoutineDef> addText = read(group::Functions, u"add_one(t text)"_s);
        QVERIFY(addText);
        QCOMPARE(addText->comment, u"Text"_s);
        Result<RoutineDef> stats = read(
            group::Functions, u"stats(VARIADIC v numeric[], OUT lo numeric, OUT hi numeric)"_s);
        QVERIFY2(stats, qPrintable(stats ? QString() : stats.error().toString()));
        QCOMPARE(stats->arguments.size(), 3);
        QCOMPARE(stats->arguments.at(0).mode, u"VARIADIC"_s);
        QCOMPARE(stats->arguments.at(0).type, u"numeric[]"_s);
        QCOMPARE(stats->arguments.at(2).mode, u"OUT"_s);
        QCOMPARE(stats->returnType, u"record"_s);
        QVERIFY(stats->securityDefiner);
        QCOMPARE(stats->volatility, u"STABLE"_s);
        QCOMPARE(stats->config, QStringList{u"search_path=owl_cat, pg_temp"_s});
        Result<RoutineDef> big = read(group::Functions, u"big(n integer)"_s);
        QVERIFY(big);
        QVERIFY(big->returnType.isEmpty());
        QCOMPARE(big->returnsTable.size(), 2);
        QCOMPARE(big->returnsTable.at(1).name, u"label"_s);
        QCOMPARE(big->rows, 50.0);
        Result<RoutineDef> touch = read(group::Procedures, u"touch(INOUT n integer)"_s);
        QVERIFY2(touch, qPrintable(touch ? QString() : touch.error().toString()));
        QCOMPARE(touch->kind, QString(kind::Procedure));
        QCOMPARE(touch->arguments.first().mode, u"INOUT"_s);
        QVERIFY(touch->returnType.isEmpty());

        // Each one planned against itself changes nothing; recreated from what was read, it
        // reads back the same.
        for (const RoutineDef *r : {&*addInt, &*addText, &*stats, &*big, &*touch}) {
            const Result<DdlPlan> same = dialect.routineChanges({.before = *r, .after = *r});
            QVERIFY(same);
            QVERIFY(same->steps.isEmpty());
            RoutineDef copy = *r;
            copy.name += u"_copy"_s;
            RoutineChange create;
            create.before.schema = r->schema;
            create.after = copy;
            runPlan(dialect.routineChanges(create));
            Result<DdlPlan> drop = dialect.dropRoutine(copy, false);
            QVERIFY(drop);
            // Read back through its new name.
            const Result<QList<ObjectNode>> nodes = cat().children(
                groupPath(r->kind == kind::Function ? group::Functions : group::Procedures));
            QVERIFY(nodes);
            ObjectPath copyPath;
            for (const ObjectNode &n : *nodes)
                if (n.ref.name == copy.name)
                    copyPath = groupPath(r->kind == kind::Function ? group::Functions
                                                                   : group::Procedures)
                                   .child(n.ref);
            Result<RoutineDef> back = cat().routine(copyPath);
            QVERIFY2(back, qPrintable(back ? QString() : back.error().toString()));
            if (!r->standardBody)
                QCOMPARE(back->body.trimmed(), copy.body.trimmed());
            back->body = copy.body;
            back->oid = copy.oid;
            QCOMPARE(*back, copy);
            runPlan(drop);
        }

        // In place: body, options, comment and a rename; then a new argument recreates it.
        RoutineChange change{.before = *addInt, .after = *addInt};
        change.after.name = u"add_two"_s;
        change.after.body = u"SELECT a + b + 1"_s;
        change.after.volatility = u"STABLE"_s;
        change.after.comment = u"Adds"_s;
        change.after.config = {u"work_mem=64kB"_s};
        Result<DdlPlan> plan = dialect.routineChanges(change);
        QVERIFY(plan);
        QVERIFY(std::ranges::none_of(plan->steps, [](const DdlStep &s) { return s.destructive; }));
        runPlan(plan);
        Result<RoutineDef> two = read(group::Functions, u"add_two(a integer, b integer)"_s);
        QVERIFY2(two, qPrintable(two ? QString() : two.error().toString()));
        QCOMPARE(two->volatility, u"STABLE"_s);
        QCOMPARE(two->comment, u"Adds"_s);
        QCOMPARE(two->config, QStringList{u"work_mem=64kB"_s});
        QCOMPARE(two->body.trimmed(), u"SELECT a + b + 1"_s);
        change = RoutineChange{.before = *two, .after = *two};
        RoutineArgument c;
        c.name = u"c"_s;
        c.type = u"integer"_s;
        c.defaultValue = u"0"_s;
        change.after.arguments << c;
        change.after.body = u"SELECT a + b + c"_s;
        plan = dialect.routineChanges(change);
        QVERIFY(plan);
        QVERIFY(plan->steps.first().destructive);
        runPlan(plan);
        Result<RoutineDef> three
            = read(group::Functions, u"add_two(a integer, b integer, c integer)"_s);
        QVERIFY2(three, qPrintable(three ? QString() : three.error().toString()));
        QCOMPARE(three->comment, u"Adds"_s);
        QCOMPARE(three->arguments.at(2).defaultValue, u"0"_s);

        // Dropped by its signature, leaving the other overload.
        runPlan(dialect.dropRoutine(*addText, false));
        QVERIFY(routinePath(group::Functions, u"add_one(t text)"_s).isRoot());
        QVERIFY(!routinePath(group::Functions,
                             u"stats(VARIADIC v numeric[], OUT lo numeric, "
                             "OUT hi numeric)"_s)
                     .isRoot());

        // A SQL-standard body (PostgreSQL 14+) is read and written as it is, without quotes.
        if (m_conn->serverInfo().versionNumber >= 140000) {
            exec(u"CREATE FUNCTION owl_cat.twice(x integer) RETURNS integer LANGUAGE sql "
                 "BEGIN ATOMIC SELECT x * 2; END"_s);
            Result<RoutineDef> twice = read(group::Functions, u"twice(x integer)"_s);
            QVERIFY2(twice, qPrintable(twice ? QString() : twice.error().toString()));
            QVERIFY(twice->standardBody);
            QVERIFY2(twice->body.startsWith(u"BEGIN ATOMIC"_s), qPrintable(twice->body));
            change = RoutineChange{.before = *twice, .after = *twice};
            change.after.body = u"BEGIN ATOMIC\n SELECT x * 3;\nEND"_s;
            runPlan(dialect.routineChanges(change));
            twice = read(group::Functions, u"twice(x integer)"_s);
            QVERIFY(twice);
            QVERIFY2(twice->body.contains(u"x * 3"_s), qPrintable(twice->body));
        }

        // Run…: the call with one parameter per argument passed.
        QCOMPARE(dialect.routineCall(*three), u"SELECT \"owl_cat\".\"add_two\"(:a, :b, :c)"_s);
        QCOMPARE(dialect.routineCall(*big), u"SELECT * FROM \"owl_cat\".\"big\"(:n)"_s);
        QCOMPARE(dialect.routineCall(*touch), u"CALL \"owl_cat\".\"touch\"(:n)"_s);
    }

    void dependencies()
    {
        const auto names = [](const QList<DependencyDef> &list, bool usedBy) {
            QStringList out;
            for (const DependencyDef &d : list) {
                if (d.usedBy == usedBy)
                    out << d.object.path.last().kind + u':' + d.object.path.last().name;
            }
            return out;
        };
        Result<QList<DependencyDef>> deps
            = cat().dependencies(nodePath(group::Views, u"big_orders"_s));
        QVERIFY2(deps, qPrintable(deps ? QString() : deps.error().toString()));
        QCOMPARE(names(*deps, false), QStringList{u"table:orders"_s});
        QVERIFY(names(*deps, true).isEmpty());
        // Opened like a tree node.
        QCOMPARE(deps->first().object.path.find(kind::Schema), u"owl_cat"_s);
        QCOMPARE(deps->first().object.path.parts.at(2).name, QString(group::Tables));
        deps = cat().dependencies(nodePath(group::Tables, u"orders"_s));
        QVERIFY(deps);
        QVERIFY(names(*deps, false).isEmpty());
        QCOMPARE(names(*deps, true),
                 (QStringList{u"view:big_orders"_s, u"matview:order_totals"_s}));
    }

    void ddlOfEveryKind()
    {
        const Result<QString> customer = cat().ddl(nodePath(group::Tables, u"customer"_s));
        QVERIFY2(customer, qPrintable(customer ? QString() : customer.error().toString()));
        for (const QString &part :
             {u"CREATE TABLE owl_cat.customer ("_s, u"GENERATED ALWAYS AS IDENTITY"_s,
              u"COLLATE \"C\""_s, u"CONSTRAINT customer_pkey PRIMARY KEY (id)"_s,
              u"CONSTRAINT customer_email_key UNIQUE (email)"_s,
              u"COMMENT ON TABLE owl_cat.customer IS 'People';"_s,
              u"COMMENT ON COLUMN owl_cat.customer.email IS 'Login';"_s,
              u"CREATE INDEX customer_lower ON owl_cat.customer"_s,
              u"CREATE TRIGGER customer_touch BEFORE UPDATE ON owl_cat.customer"_s})
            QVERIFY2(customer->contains(part), qPrintable(part + u"\n---\n"_s + *customer));
        QVERIFY(!customer->contains(u"NOT NULL email"_s));

        // The generated DDL is valid: run it again for a copy in another schema.
        exec(u"CREATE SCHEMA owl_cat2"_s);
        const QString copy
            = QString(*customer).replace(u"owl_cat.customer"_s, u"owl_cat2.customer"_s);
        for (const StatementSpan &s : m_driver.dialect().split(copy))
            exec(s.in(copy).toString());

        QVERIFY(cat().ddl(nodePath(group::Tables, u"orders"_s))->contains(u"STORED"_s));
        QVERIFY(cat()
                    .ddl(nodePath(group::Tables, u"events"_s))
                    ->contains(u"PARTITION BY RANGE (at)"_s));
        QVERIFY(cat()
                    .ddl(nodePath(group::Views, u"big_orders"_s))
                    ->startsWith(u"CREATE OR REPLACE VIEW owl_cat.big_orders AS"_s));
        const Result<QString> mv = cat().ddl(nodePath(group::MaterializedViews, u"order_totals"_s));
        QVERIFY(mv->startsWith(u"CREATE MATERIALIZED VIEW owl_cat.order_totals AS"_s));
        QVERIFY(mv->contains(u"CREATE INDEX order_totals_customer"_s));
        QVERIFY(cat()
                    .ddl(nodePath(group::Sequences, u"ticket"_s))
                    ->startsWith(u"CREATE SEQUENCE owl_cat.ticket AS bigint INCREMENT BY 1"_s));
        QVERIFY(cat()
                    .ddl(nodePath(group::Procedures, u"noop"_s))
                    ->contains(u"CREATE OR REPLACE PROCEDURE owl_cat.noop()"_s));
        const Result<QList<ObjectNode>> functions = cat().children(groupPath(group::Functions));
        QVERIFY(cat()
                    .ddl(groupPath(group::Functions).child(functions->at(1).ref))
                    ->contains(u"owl_cat.add(a numeric, b numeric)"_s));
        QCOMPARE(*cat().ddl(nodePath(group::Types, u"mood"_s)),
                 u"CREATE TYPE owl_cat.mood AS ENUM ('sad', 'happy');\n"_s);
        QVERIFY(cat()
                    .ddl(nodePath(group::Types, u"posint"_s))
                    ->contains(u"CREATE DOMAIN owl_cat.posint AS integer"_s));

        const ObjectPath customerPath = nodePath(group::Tables, u"customer"_s);
        const auto leaf = [&](QLatin1StringView group, const QString &name) {
            const ObjectPath g = customerPath.child(ref(kind::Group, group));
            const Result<QList<ObjectNode>> nodes = cat().children(g);
            const ObjectNode *n = nodes ? byName(*nodes, name) : nullptr;
            return n ? cat().ddl(g.child(n->ref)) : Result<QString>(fail(DbError{}));
        };
        QVERIFY(leaf(group::Indexes, u"customer_lower"_s)
                    ->startsWith(u"CREATE INDEX customer_lower"_s));
        QVERIFY(leaf(group::Triggers, u"customer_touch"_s)->startsWith(u"CREATE TRIGGER"_s));
        QCOMPARE(*leaf(group::Constraints, u"customer_email_check"_s),
                 u"ALTER TABLE owl_cat.customer ADD CONSTRAINT customer_email_check "
                 u"CHECK (length(email) > 3);"_s);

        const Result<QList<ObjectNode>> schemas = cat().children(dbPath());
        const ObjectNode *schema = byName(*schemas, u"owl_cat"_s);
        QVERIFY(cat().ddl(dbPath().child(schema->ref))->startsWith(u"CREATE SCHEMA owl_cat"_s));
        QVERIFY(!cat().ddl(customerPath.child(ref(kind::Group, group::Columns))));
    }

    // Structure editing (decision 212): a column dropped, renamed, retyped, re-defaulted,
    // made nullable / NOT NULL and commented, one added, the table renamed and commented — in
    // one transaction; the rows survive.
    void tableChanges()
    {
        exec(u"CREATE TABLE owl_cat.edit_me (id int PRIMARY KEY, mail text NOT NULL, "
             u"legacy boolean, status text, created_on timestamp DEFAULT now())"_s);
        exec(
            u"INSERT INTO owl_cat.edit_me (id, mail, legacy, status) VALUES (1, 'a@b', true, 'x')"_s);
        const Result<TableDef> before = cat().table(nodePath(group::Tables, u"edit_me"_s));
        QVERIFY2(before, qPrintable(before ? QString() : before.error().toString()));
        verifyRoundTrip(*before);

        TableChange change = TableChange::unchanged(*before);
        change.after.columns.removeAt(2);
        change.origins.removeAt(2);
        change.after.columns[1].name = u"email"_s;
        change.after.columns[1].nullable = true;
        change.after.columns[1].comment = u"Login's address"_s;
        change.after.columns[2].type = u"varchar(20)"_s;
        change.after.columns[2].defaultExpr = u"'active'"_s;
        change.after.columns[2].nullable = false;
        ColumnDef note;
        note.name = u"note"_s;
        note.type = u"text"_s;
        note.defaultExpr = u"'n/a'"_s;
        change.after.columns << note;
        change.origins << QString();
        change.after.name = u"edited"_s;
        change.after.comment = u"Edited"_s;
        applyPlan(change);

        const Result<TableDef> after = cat().table(nodePath(group::Tables, u"edited"_s));
        QVERIFY2(after, qPrintable(after ? QString() : after.error().toString()));
        QCOMPARE(columnNames(*after),
                 (QStringList{u"id"_s, u"email"_s, u"status"_s, u"created_on"_s, u"note"_s}));
        QCOMPARE(after->comment, u"Edited"_s);
        QVERIFY(after->column(u"email")->nullable);
        QCOMPARE(after->column(u"email")->comment, u"Login's address"_s);
        QCOMPARE(after->column(u"status")->type, u"character varying(20)"_s);
        QVERIFY(after->column(u"status")->defaultExpr.startsWith(u"'active'"_s));
        QVERIFY(!after->column(u"status")->nullable);
        QVERIFY(after->column(u"note")->defaultExpr.startsWith(u"'n/a'"_s));
        QCOMPARE(after->primaryKey, QStringList{u"id"_s});
        verifyRoundTrip(*after);

        // A failing step rolls the whole plan back: nothing of it is left.
        change = TableChange::unchanged(*after);
        change.after.columns[1].name = u"mail"_s;
        change.after.columns[2].type = u"int"_s; // 'x' is no integer
        const Result<DdlPlan> plan = m_driver.dialect().tableChanges(change);
        QVERIFY(plan);
        exec(u"BEGIN"_s);
        bool failed = false;
        for (const DdlStep &step : plan->steps) {
            Statement s;
            s.sql = step.sql;
            Result<std::unique_ptr<IResultCursor>> c = m_conn->execute(s, {});
            if (!c) {
                failed = true;
                break;
            }
            (*c)->close();
        }
        exec(u"ROLLBACK"_s);
        QVERIFY(failed);
        const Result<TableDef> kept = cat().table(nodePath(group::Tables, u"edited"_s));
        QVERIFY(kept);
        QVERIFY(kept->column(u"email"));
        exec(u"DROP TABLE owl_cat.edited"_s);
    }

    // Keys, indexes, foreign keys and checks (decision 214) applied on the server, then read
    // back: what the catalog reports plans no change.
    void tableChangesKeys()
    {
        exec(u"CREATE TABLE owl_cat.parent (id int PRIMARY KEY)"_s);
        exec(
            u"CREATE TABLE owl_cat.child (id int, parent_id int, code text, amount numeric, "
            u"CONSTRAINT child_parent_fkey FOREIGN KEY (parent_id) REFERENCES owl_cat.parent (id), "
            u"CONSTRAINT child_amount_check CHECK (amount > 0), "
            u"CONSTRAINT child_code_key UNIQUE (code))"_s);
        exec(u"CREATE INDEX child_amount_idx ON owl_cat.child (amount)"_s);
        const Result<TableDef> before = cat().table(nodePath(group::Tables, u"child"_s));
        QVERIFY2(before, qPrintable(before ? QString() : before.error().toString()));
        verifyRoundTrip(*before);

        TableChange change = TableChange::unchanged(*before);
        change.after.primaryKey = {u"id"_s};
        change.after.primaryKeyName = u"child_pkey"_s;
        change.after.columns[0].nullable = false;
        for (ForeignKeyDef &fk : change.after.foreignKeys)
            fk.onDelete = u"CASCADE"_s;
        for (ConstraintDef &c : change.after.checks) {
            c.name = u"amount_positive"_s;
        }
        for (IndexDef &index : change.after.indexes) {
            if (index.name == u"child_amount_idx"_s) {
                index.name = u"child_amount_lower_idx"_s;
                index.columns = {u"amount"_s, u"lower(code)"_s};
            }
        }
        change.after.uniques.clear();
        change.uniqueOrigins.clear();
        change.after.checks << ConstraintDef{
            .name = u"child_code_check"_s, .columns = {}, .expression = u"code <> ''"_s};
        change.checkOrigins << QString();
        applyPlan(change);

        const Result<TableDef> after = cat().table(nodePath(group::Tables, u"child"_s));
        QVERIFY2(after, qPrintable(after ? QString() : after.error().toString()));
        QCOMPARE(after->primaryKey, QStringList{u"id"_s});
        QVERIFY(after->uniques.isEmpty());
        QCOMPARE(after->foreignKeys.size(), 1);
        QCOMPARE(after->foreignKeys.first().onDelete, u"CASCADE"_s);
        QStringList checks;
        for (const ConstraintDef &c : after->checks)
            checks << c.name;
        checks.sort();
        QCOMPARE(checks, (QStringList{u"amount_positive"_s, u"child_code_check"_s}));
        bool found = false;
        for (const IndexDef &i : after->indexes)
            found = found || (i.name == u"child_amount_lower_idx"_s && i.columns.size() == 2);
        QVERIFY(found);
        verifyRoundTrip(*after);

        // Created again from its definition: the same table under another name.
        applyPlan(createAs(*after, u"child_copy"_s));
        const Result<TableDef> copy = cat().table(nodePath(group::Tables, u"child_copy"_s));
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

QTEST_GUILESS_MAIN(TestPgCatalog)
#include "tst_pg_catalog.moc"
