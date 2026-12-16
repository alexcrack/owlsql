// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QList>
#include <QString>
#include <QStringList>
#include <QStringView>

#include <optional>

// Context-aware SQL completion (docs/specs/sql-editor.md §4, decision 235): what can be typed at
// the cursor of one statement, from the tokens around it and what the catalog has cached. Pure:
// no I/O, no threads — what isn't cached comes back in CompletionResult::missing for the caller to
// load, and the caller asks again.

namespace owl {

class IDialect;

// How completion writes keywords (`editor.keywordCase`).
enum class KeywordCase : quint8 {
    AsTyped, // "sel" → select, "SEL" / "Sel" → SELECT; upper case when nothing is typed
    Upper,
    Lower,
};

struct CompletionItem
{
    enum class Kind : quint8 {
        Keyword,
        Schema,
        Table,
        View,
        MaterializedView,
        Column,
        Function,
        Join, // a JOIN condition from a foreign key
    };

    Kind kind = Kind::Keyword;
    QString label; // shown, and matched against what is typed
    QString insertText; // replaces CompletionResult's [replaceStart, replaceEnd)
    QString detail; // a column's type, an object's schema…
    int score = 0;
    QList<int> matches; // positions in `label` that match the typed text
    // The popup's detail strip: "lower(text) → text", "orders.user_id → users.id"…
    QString signature;
    QString description;
    qsizetype cursor = -1; // where the cursor goes in insertText ("lower(|)"); -1: after it
};

// The key recently accepted items are remembered by (CompletionRequest::recent).
QString completionKey(const CompletionItem &item);

// A function: a dialect's built-in, or one of the catalog's.
struct CompletionFunction
{
    QString name;
    QString arguments; // "text, n integer"
    QString returns;
    QString description;
    bool bare = false; // written without parentheses: CURRENT_DATE
    bool argumentsKnown = true; // false: the catalog doesn't say (MySQL)
};

// Built-in functions from a JSON file ({"functions": [{"name", "args", "returns", "description",
// "bare"}]}), usually a driver's resource; empty if it can't be read.
QList<CompletionFunction> loadCompletionFunctions(const QString &fileName);

// A table, view or materialized view (kind::Table, kind::View, kind::MaterializedView).
struct CompletionObject
{
    QString schema; // the schema (PostgreSQL) or database (MySQL, SQLite) it is in
    QString name;
    QString kind;

    bool operator==(const CompletionObject &) const = default;
};

struct CompletionColumn
{
    QString name;
    QString type;
    QString comment;
};

// A foreign key of a table: its columns reference `target`'s.
struct CompletionForeignKey
{
    QString name;
    QStringList columns;
    CompletionObject target;
    QStringList targetColumns;
};

// What completion reads: the catalog of the editor's database, as far as it is cached. Each call
// answers std::nullopt for what isn't loaded yet.
class CompletionSource
{
public:
    virtual ~CompletionSource() = default;
    // The names that qualify an object: schemas (PostgreSQL), databases (MySQL, SQLite).
    virtual std::optional<QStringList> schemas() const = 0;
    // Where an unqualified name is looked up, in order: PostgreSQL's search_path, the current
    // database elsewhere.
    virtual std::optional<QStringList> defaultSchemas() const = 0;
    // The tables, views and materialized views of a schema; an unknown schema has none.
    virtual std::optional<QList<CompletionObject>> objects(const QString &schema) const = 0;
    virtual std::optional<QList<CompletionColumn>> columns(const CompletionObject &object) const
        = 0;
    // Loaded with the columns (CompletionNeed::What::Columns). None by default.
    virtual std::optional<QList<CompletionForeignKey>>
    foreignKeys(const CompletionObject &object) const;
    // The user functions of a schema. None by default.
    virtual std::optional<QList<CompletionFunction>> functions(const QString &schema) const;
    // Tables, views and materialized views of any schema whose name has `text`'s characters in
    // order (case ignored): the ones outside the default schemas are offered qualified. None by
    // default.
    virtual std::optional<QList<CompletionObject>> search(const QString &text) const;
};

// Something the source didn't have: load it, then complete again.
struct CompletionNeed
{
    enum class What : quint8 { Schemas, DefaultSchemas, Objects, Columns, Functions, Search };

    What what = What::Schemas;
    QString schema; // Objects, Columns, Functions
    QString name; // Columns: the object; Search: the text

    bool operator==(const CompletionNeed &) const = default;
};

struct CompletionRequest
{
    QStringView statement; // the cursor's statement (it may be unfinished)
    qsizetype cursor = 0; // offset in `statement`
    const IDialect *dialect = nullptr;
    const CompletionSource *source = nullptr; // null: keywords only
    KeywordCase keywordCase = KeywordCase::AsTyped;
    QStringList recent; // completionKey()s of items accepted lately, the latest first
};

struct CompletionResult
{
    enum class Context : quint8 {
        None, // nothing to offer here: a string, a comment, a new name, an alias
        Keyword, // the start of a statement, or after a complete clause item
        ObjectName, // FROM, JOIN, UPDATE, INTO…: schemas, tables, views
        QualifiedMember, // after "x.": columns of table / alias x, or objects of schema x
        ColumnName, // SELECT list, WHERE, ON, GROUP / ORDER BY, HAVING, SET…
        JoinCondition, // right after JOIN t ON: conditions from foreign keys, then as ColumnName
    };

    Context context = Context::None;
    qsizetype replaceStart = 0; // in the statement: the word at the cursor, or the cursor
    qsizetype replaceEnd = 0;
    QString typed; // what is typed of that word, up to the cursor (without a quote)
    QList<CompletionItem> items; // best first
    QList<CompletionNeed> missing;
};

CompletionResult complete(const CompletionRequest &request);

// Keyword places (IDialect::completionKeywords()).
namespace completion {
inline constexpr QLatin1StringView Start("start"); // the start of a statement
inline constexpr QLatin1StringView Operand("operand"); // where an expression starts
inline constexpr QLatin1StringView Select("select"); // after a SELECT list item
inline constexpr QLatin1StringView From("from"); // after a FROM / JOIN item
inline constexpr QLatin1StringView Condition("condition"); // after an operand in WHERE, ON…
inline constexpr QLatin1StringView GroupBy("groupBy"); // after a GROUP BY item
inline constexpr QLatin1StringView OrderBy("orderBy"); // after an ORDER BY item
inline constexpr QLatin1StringView Limit("limit"); // after LIMIT n
inline constexpr QLatin1StringView Update("update"); // after UPDATE t
inline constexpr QLatin1StringView Set("set"); // after a SET item
inline constexpr QLatin1StringView Into("into"); // after INSERT INTO t
inline constexpr QLatin1StringView Values("values"); // after VALUES (…)
inline constexpr QLatin1StringView Delete("delete"); // after DELETE FROM t
} // namespace completion

} // namespace owl
