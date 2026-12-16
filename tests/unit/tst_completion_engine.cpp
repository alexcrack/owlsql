// SPDX-License-Identifier: GPL-3.0-or-later
// Context-aware completion's engine (specs/sql-editor.md §4, decision 235) over a fake catalog:
// the context at the cursor, the tables in scope and their aliases, keywords by clause and engine,
// quoting, keyword case, ranking, and what it asks to load.
#include "mysqldialect.h"
#include "owl/core/catalog.h"
#include "owl/core/completion.h"
#include "pgdialect.h"

#include <QTest>

using namespace Qt::StringLiterals;
using owl::CompletionResult;
using Context = owl::CompletionResult::Context;
using owl::CompletionNeed;

Q_DECLARE_METATYPE(owl::CompletionResult::Context)

namespace {

// public: users, orders, active_users (a view); sales: invoices, "Customers". search_path: public.
class FakeSource : public owl::CompletionSource
{
public:
    bool loaded = true; // false: nothing is cached
    bool columnsLoaded = true;

    std::optional<QStringList> schemas() const override
    {
        if (!loaded)
            return std::nullopt;
        return QStringList{u"public"_s, u"sales"_s, u"pg_catalog"_s};
    }
    std::optional<QStringList> defaultSchemas() const override
    {
        if (!loaded)
            return std::nullopt;
        return QStringList{u"public"_s};
    }
    std::optional<QList<owl::CompletionObject>> objects(const QString &schema) const override
    {
        if (!loaded)
            return std::nullopt;
        const auto o = [&schema](const QString &name, QLatin1StringView kind) {
            return owl::CompletionObject{.schema = schema, .name = name, .kind = kind};
        };
        if (schema == u"public")
            return QList{o(u"users"_s, owl::kind::Table), o(u"orders"_s, owl::kind::Table),
                         o(u"active_users"_s, owl::kind::View)};
        if (schema == u"sales")
            return QList{o(u"invoices"_s, owl::kind::Table), o(u"Customers"_s, owl::kind::Table)};
        return QList<owl::CompletionObject>{};
    }
    std::optional<QList<owl::CompletionColumn>>
    columns(const owl::CompletionObject &object) const override
    {
        if (!columnsLoaded)
            return std::nullopt;
        const auto c = [](const QString &name, const QString &type) {
            return owl::CompletionColumn{.name = name, .type = type};
        };
        if (object.name == u"users")
            return QList{c(u"id"_s, u"integer"_s), c(u"name"_s, u"text"_s),
                         c(u"email"_s, u"text"_s)};
        if (object.name == u"orders")
            return QList{c(u"id"_s, u"integer"_s), c(u"user_id"_s, u"integer"_s),
                         c(u"total"_s, u"numeric"_s), c(u"order"_s, u"integer"_s)};
        if (object.name == u"active_users")
            return QList{c(u"id"_s, u"integer"_s), c(u"name"_s, u"text"_s)};
        if (object.name == u"invoices")
            return QList{c(u"id"_s, u"integer"_s), c(u"amount"_s, u"numeric"_s)};
        return QList<owl::CompletionColumn>{};
    }
};

QStringList labels(const CompletionResult &r)
{
    QStringList out;
    for (const owl::CompletionItem &i : r.items)
        out << i.label;
    return out;
}

const owl::CompletionItem *item(const CompletionResult &r, const QString &label)
{
    for (const owl::CompletionItem &i : r.items) {
        if (i.label == label)
            return &i;
    }
    return nullptr;
}

} // namespace

class TestCompletionEngine : public QObject
{
    Q_OBJECT

    owl::postgres::PgDialect m_pg;
    owl::mysql::MySqlDialect m_mysql;
    FakeSource m_source;

    // `sql` with the cursor marked by '|'.
    CompletionResult complete(const QString &sql, const owl::IDialect *dialect = nullptr,
                              owl::KeywordCase keywordCase = owl::KeywordCase::AsTyped) const
    {
        QString text = sql;
        const qsizetype cursor = text.indexOf(u'|');
        text.remove(cursor, 1);
        m_text = text;
        return owl::complete({.statement = m_text,
                              .cursor = cursor,
                              .dialect = dialect ? dialect : &m_pg,
                              .source = &m_source,
                              .keywordCase = keywordCase});
    }

    mutable QString m_text; // keeps the statement alive for the result's views

private slots:
    void contexts_data()
    {
        QTest::addColumn<QString>("sql");
        QTest::addColumn<Context>("context");
        QTest::addColumn<QStringList>("present");
        QTest::addColumn<QStringList>("absent");

        const auto row = [](const char *name, const QString &sql, Context context,
                            const QStringList &present = {}, const QStringList &absent = {}) {
            QTest::newRow(name) << sql << context << present << absent;
        };
        row("empty", u"|"_s, Context::Keyword, {u"SELECT"_s, u"INSERT INTO"_s, u"VACUUM"_s});
        row("typing a keyword", u"sel|"_s, Context::Keyword, {u"select"_s});
        row("after FROM", u"SELECT * FROM |"_s, Context::ObjectName,
            {u"users"_s, u"orders"_s, u"active_users"_s, u"sales"_s, u"public"_s},
            {u"id"_s, u"invoices"_s});
        row("schema-qualified", u"SELECT * FROM sales.|"_s, Context::ObjectName,
            {u"invoices"_s, u"Customers"_s}, {u"users"_s, u"sales"_s});
        row("after a comma", u"SELECT * FROM users u, |"_s, Context::ObjectName, {u"orders"_s});
        row("after JOIN", u"SELECT * FROM users u LEFT JOIN |"_s, Context::ObjectName,
            {u"orders"_s});
        row("SELECT list", u"SELECT | FROM users"_s, Context::ColumnName,
            {u"id"_s, u"name"_s, u"email"_s, u"DISTINCT"_s, u"CASE"_s}, {u"total"_s});
        row("second select item", u"SELECT id, | FROM orders"_s, Context::ColumnName,
            {u"user_id"_s, u"total"_s}, {u"DISTINCT"_s, u"email"_s});
        row("alias member", u"SELECT u.| FROM users u"_s, Context::QualifiedMember,
            {u"id"_s, u"name"_s, u"email"_s}, {u"CASE"_s, u"total"_s});
        row("table member", u"SELECT * FROM public.users WHERE users.|"_s, Context::QualifiedMember,
            {u"email"_s});
        row("schema.table member", u"SELECT public.orders.| FROM public.orders"_s,
            Context::QualifiedMember, {u"total"_s});
        row("ON", u"SELECT * FROM users u JOIN orders o ON o.|"_s, Context::QualifiedMember,
            {u"user_id"_s}, {u"email"_s});
        row("WHERE", u"SELECT * FROM users WHERE |"_s, Context::ColumnName, {u"email"_s});
        row("WHERE, after AND", u"SELECT * FROM users u WHERE u.id = 1 AND |"_s,
            Context::ColumnName, {u"email"_s});
        row("after an operand", u"SELECT * FROM users WHERE id |"_s, Context::Keyword,
            {u"IS NULL"_s, u"AND"_s, u"ILIKE"_s, u"ORDER BY"_s}, {u"email"_s});
        row("after a table", u"SELECT * FROM users |"_s, Context::Keyword,
            {u"WHERE"_s, u"LEFT JOIN"_s, u"FULL JOIN"_s, u"ORDER BY"_s}, {u"ON"_s});
        row("after a joined table", u"SELECT * FROM users u JOIN orders o |"_s, Context::Keyword,
            {u"ON"_s, u"USING"_s});
        row("ORDER BY item", u"SELECT * FROM users ORDER BY name |"_s, Context::Keyword,
            {u"ASC"_s, u"DESC"_s, u"NULLS FIRST"_s});
        row("in a string", u"SELECT 'ab|c'"_s, Context::None);
        row("in a comment", u"SELECT 1 -- note|"_s, Context::None);
        row("a new alias", u"SELECT * FROM users AS |"_s, Context::None);
        row("UPDATE", u"UPDATE |"_s, Context::ObjectName, {u"users"_s});
        row("UPDATE t", u"UPDATE users |"_s, Context::Keyword, {u"SET"_s});
        row("SET", u"UPDATE users SET |"_s, Context::ColumnName, {u"name"_s}, {u"total"_s});
        row("INSERT INTO", u"INSERT INTO |"_s, Context::ObjectName, {u"orders"_s});
        row("INSERT INTO t", u"INSERT INTO orders |"_s, Context::Keyword, {u"VALUES"_s});
        row("INSERT column list", u"INSERT INTO orders (id, |"_s, Context::ColumnName,
            {u"user_id"_s, u"total"_s}, {u"CASE"_s, u"email"_s});
        row("after VALUES", u"INSERT INTO orders (id) VALUES (1) |"_s, Context::Keyword,
            {u"ON CONFLICT"_s, u"RETURNING"_s});
        row("DELETE", u"DELETE FROM users |"_s, Context::Keyword, {u"WHERE"_s, u"RETURNING"_s},
            {u"JOIN"_s});
        row("subquery", u"SELECT (SELECT | FROM orders) FROM users"_s, Context::ColumnName,
            {u"total"_s, u"email"_s}); // the outer query's too (correlated)
        row("outer query", u"SELECT | FROM users WHERE id IN (SELECT user_id FROM orders)"_s,
            Context::ColumnName, {u"email"_s}, {u"total"_s});
        row("correlated", u"SELECT * FROM users u WHERE EXISTS (SELECT 1 FROM orders WHERE |)"_s,
            Context::ColumnName, {u"total"_s, u"email"_s});
        row("function argument", u"SELECT count(|) FROM orders"_s, Context::ColumnName,
            {u"total"_s});
        row("CTE", u"WITH recent AS (SELECT * FROM orders) SELECT * FROM |"_s, Context::ObjectName,
            {u"recent"_s, u"users"_s});
        row("DROP TABLE", u"DROP TABLE IF EXISTS |"_s, Context::ObjectName, {u"users"_s});
        row("CREATE TABLE", u"CREATE TABLE |"_s, Context::None);
        row("unfinished", u"SELECT u.na| FROM users u JOIN orders o ON o.user_id = u.id"_s,
            Context::QualifiedMember, {u"name"_s}, {u"email"_s});
    }

    void contexts()
    {
        QFETCH(QString, sql);
        QFETCH(Context, context);
        QFETCH(QStringList, present);
        QFETCH(QStringList, absent);
        const CompletionResult r = complete(sql);
        QCOMPARE(r.context, context);
        const QStringList got = labels(r);
        for (const QString &p : std::as_const(present))
            QVERIFY2(got.contains(p), qPrintable(p + u" not in: "_s + got.join(u", ")));
        for (const QString &a : std::as_const(absent))
            QVERIFY2(!got.contains(a), qPrintable(a + u" in: "_s + got.join(u", ")));
    }

    // The word at the cursor is what gets replaced, ranked by how it matches.
    void replacesTheWordAndRanks()
    {
        CompletionResult r = complete(u"SELECT * FROM us|ers_old"_s);
        QCOMPARE(r.typed, u"us"_s);
        QCOMPARE(r.replaceStart, 14);
        QCOMPARE(r.replaceEnd, 23);
        QCOMPARE(r.items.value(0).label, u"users"_s); // a prefix beats active_users
        QVERIFY(item(r, u"active_users"_s));

        r = complete(u"SELECT * FROM o|"_s);
        QCOMPARE(r.items.value(0).label, u"orders"_s);
        const owl::CompletionItem *orders = item(r, u"orders"_s);
        QVERIFY(orders);
        QCOMPARE(orders->matches, QList<int>{0});
        QCOMPARE(orders->detail, u"public"_s);
        QCOMPARE(orders->kind, owl::CompletionItem::Kind::Table);
        QCOMPARE(item(complete(u"SELECT * FROM |"_s), u"active_users"_s)->kind,
                 owl::CompletionItem::Kind::View);

        // The subquery's own columns before the outer query's.
        r = complete(u"SELECT (SELECT | FROM orders) FROM users"_s);
        QVERIFY(labels(r).indexOf(u"total"_s) < labels(r).indexOf(u"email"_s));

        // Columns first, then keywords; nothing typed keeps every item.
        r = complete(u"SELECT | FROM users"_s);
        QCOMPARE(r.items.value(0).kind, owl::CompletionItem::Kind::Column);
        QCOMPARE(r.items.constLast().kind, owl::CompletionItem::Kind::Keyword);
    }

    // A column two tables have is inserted with its table's alias.
    void ambiguousColumnsAreQualified()
    {
        const CompletionResult r = complete(u"SELECT | FROM users u JOIN orders o ON true"_s);
        QStringList inserts;
        for (const owl::CompletionItem &i : r.items) {
            if (i.label == u"id")
                inserts << i.insertText;
        }
        inserts.sort();
        QCOMPARE(inserts, (QStringList{u"o.id"_s, u"u.id"_s}));
        const owl::CompletionItem *email = item(r, u"email"_s);
        QVERIFY(email);
        QCOMPARE(email->insertText, u"email"_s);
        QCOMPARE(email->detail, u"text · u"_s);
    }

    void quoting()
    {
        // Upper case and reserved words need quotes on PostgreSQL.
        CompletionResult r = complete(u"SELECT * FROM sales.Cu|"_s);
        QCOMPARE(item(r, u"Customers"_s)->insertText, u"\"Customers\""_s);
        r = complete(u"SELECT | FROM orders"_s);
        QCOMPARE(item(r, u"order"_s)->insertText, u"\"order\""_s);
        QCOMPARE(item(r, u"total"_s)->insertText, u"total"_s);
        // Typing inside quotes keeps them.
        r = complete(u"SELECT * FROM \"us|"_s);
        QCOMPARE(r.typed, u"us"_s);
        QCOMPARE(item(r, u"users"_s)->insertText, u"\"users\""_s);
        QCOMPARE(r.replaceStart, 14);
        // MySQL: backticks, and its own keywords.
        r = complete(u"SELECT | FROM orders"_s, &m_mysql);
        QCOMPARE(item(r, u"order"_s)->insertText, u"`order`"_s);
        r = complete(u"INSERT INTO orders (id) VALUES (1) |"_s, &m_mysql);
        QVERIFY(item(r, u"ON DUPLICATE KEY UPDATE"_s));
        QVERIFY(!item(r, u"ON CONFLICT"_s));
    }

    void keywordCase()
    {
        using owl::KeywordCase;
        QCOMPARE(complete(u"sel|"_s).items.value(0).label, u"select"_s);
        QCOMPARE(complete(u"Sel|"_s).items.value(0).label, u"SELECT"_s);
        QCOMPARE(complete(u"SEL|"_s).items.value(0).label, u"SELECT"_s);
        QCOMPARE(complete(u"sel|"_s, nullptr, KeywordCase::Upper).items.value(0).label,
                 u"SELECT"_s);
        QCOMPARE(complete(u"SEL|"_s, nullptr, KeywordCase::Lower).items.value(0).label,
                 u"select"_s);
        QVERIFY(item(complete(u"|"_s), u"SELECT"_s)); // nothing typed: upper case
        QVERIFY(item(complete(u"select * from users |"_s), u"WHERE"_s));
    }

    // What isn't cached comes back as `missing`, and nothing is offered for it.
    void asksForWhatIsMissing()
    {
        m_source.loaded = false;
        CompletionResult r = complete(u"SELECT * FROM |"_s);
        QVERIFY(r.missing.contains(CompletionNeed{
            .what = CompletionNeed::What::DefaultSchemas, .schema = {}, .name = {}}));
        QVERIFY(r.missing.contains(
            CompletionNeed{.what = CompletionNeed::What::Schemas, .schema = {}, .name = {}}));
        m_source.loaded = true;

        m_source.columnsLoaded = false;
        r = complete(u"SELECT | FROM users u JOIN sales.invoices i ON true"_s);
        QCOMPARE(r.missing.size(), 2);
        QVERIFY(r.missing.contains(CompletionNeed{
            .what = CompletionNeed::What::Columns, .schema = u"public"_s, .name = u"users"_s}));
        QVERIFY(r.missing.contains(CompletionNeed{
            .what = CompletionNeed::What::Columns, .schema = u"sales"_s, .name = u"invoices"_s}));
        QVERIFY(item(r, u"CASE"_s)); // keywords meanwhile
        m_source.columnsLoaded = true;
        QVERIFY(complete(u"SELECT | FROM users"_s).missing.isEmpty());
    }
};

QTEST_GUILESS_MAIN(TestCompletionEngine)
#include "tst_completion_engine.moc"
