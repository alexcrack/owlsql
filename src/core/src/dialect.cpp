// SPDX-License-Identifier: GPL-3.0-or-later
#include "owl/core/dialect.h"

#include <QHash>
#include <QSet>

#include <algorithm>
#include <array>
#include <cmath>

using namespace Qt::StringLiterals;

namespace owl {

namespace {

bool is(QStringView word, QLatin1StringView keyword)
{
    return word.compare(keyword, Qt::CaseInsensitive) == 0;
}

bool isAnyOf(QStringView word, std::initializer_list<QLatin1StringView> keywords)
{
    for (const QLatin1StringView k : keywords) {
        if (is(word, k))
            return true;
    }
    return false;
}

// Non-trivia tokens of one statement, with their parenthesis depth.
struct Significant
{
    SqlToken token;
    int depth = 0;
};

QList<Significant> significant(QStringView sql, const QList<SqlToken> &tokens)
{
    Q_UNUSED(sql)
    QList<Significant> out;
    int depth = 0;
    for (const SqlToken &t : tokens) {
        if (t.isTrivia())
            continue;
        if (t.type == SqlToken::Type::CloseParen)
            depth = qMax(0, depth - 1);
        out.append({.token = t, .depth = depth});
        if (t.type == SqlToken::Type::OpenParen)
            ++depth;
    }
    return out;
}

bool hasTopLevelWord(QStringView sql, const QList<Significant> &tokens, qsizetype from,
                     QLatin1StringView word)
{
    for (qsizetype i = from; i < tokens.size(); ++i) {
        const Significant &s = tokens.at(i);
        if (s.depth == 0 && s.token.type == SqlToken::Type::Word && is(s.token.text(sql), word))
            return true;
    }
    return false;
}

bool hasTopLevelSymbol(QStringView sql, const QList<Significant> &tokens, QChar symbol)
{
    for (const Significant &s : tokens) {
        if (s.depth == 0 && s.token.type == SqlToken::Type::Symbol
            && s.token.text(sql) == QStringView(&symbol, 1))
            return true;
    }
    return false;
}

StatementClass classifyFrom(QStringView sql, const QList<Significant> &tokens, qsizetype index);

// UPDATE/DELETE at `index`: bounded when a WHERE follows at the same nesting level.
StatementClass updateOrDelete(QStringView sql, const QList<Significant> &tokens, qsizetype index)
{
    const int depth = tokens.at(index).depth;
    for (qsizetype i = index + 1; i < tokens.size(); ++i) {
        const Significant &s = tokens.at(i);
        if (s.depth < depth)
            break;
        if (s.depth == depth && s.token.type == SqlToken::Type::Word
            && is(s.token.text(sql), QLatin1StringView("WHERE")))
            return StatementClass::Write;
    }
    return StatementClass::WriteUnbounded;
}

// WITH … main-statement: data-modifying CTEs make it a write; otherwise classify the main part.
StatementClass withStatement(QStringView sql, const QList<Significant> &tokens, qsizetype index)
{
    const int depth = tokens.at(index).depth;
    bool modifyingCte = false;
    for (qsizetype i = index + 1; i < tokens.size(); ++i) {
        const Significant &s = tokens.at(i);
        if (s.token.type != SqlToken::Type::Word)
            continue;
        const QStringView w = s.token.text(sql);
        if (s.depth > depth) {
            if (isAnyOf(w,
                        {QLatin1StringView("INSERT"), QLatin1StringView("UPDATE"),
                         QLatin1StringView("DELETE"), QLatin1StringView("MERGE")}))
                modifyingCte = true;
            continue;
        }
        if (isAnyOf(w,
                    {QLatin1StringView("SELECT"), QLatin1StringView("INSERT"),
                     QLatin1StringView("UPDATE"), QLatin1StringView("DELETE"),
                     QLatin1StringView("MERGE"), QLatin1StringView("VALUES"),
                     QLatin1StringView("REPLACE"), QLatin1StringView("TABLE")})) {
            const StatementClass main = classifyFrom(sql, tokens, i);
            if (main == StatementClass::Read && modifyingCte)
                return StatementClass::Write;
            return main;
        }
    }
    return modifyingCte ? StatementClass::Write : StatementClass::Read;
}

StatementClass classifyFrom(QStringView sql, const QList<Significant> &tokens, qsizetype index)
{
    // Skip leading parentheses: "(SELECT …) UNION …"
    while (index < tokens.size() && tokens.at(index).token.type == SqlToken::Type::OpenParen)
        ++index;
    if (index >= tokens.size() || tokens.at(index).token.type != SqlToken::Type::Word)
        return StatementClass::Other;
    const QStringView w = tokens.at(index).token.text(sql);
    using L = QLatin1StringView;

    if (isAnyOf(w,
                {L("SELECT"), L("VALUES"), L("SHOW"), L("DESCRIBE"), L("DESC"), L("TABLE"),
                 L("FETCH")}))
        return StatementClass::Read;
    if (is(w, L("WITH")))
        return withStatement(sql, tokens, index);
    if (is(w, L("EXPLAIN"))) {
        // Plain EXPLAIN only plans; EXPLAIN ANALYZE (also inside an option list) executes.
        const int depth = tokens.at(index).depth;
        bool analyze = false;
        qsizetype i = index + 1;
        for (; i < tokens.size(); ++i) {
            const Significant &s = tokens.at(i);
            const bool word = s.token.type == SqlToken::Type::Word;
            const QStringView text = s.token.text(sql);
            if (word && isAnyOf(text, {L("ANALYZE"), L("ANALYSE")})) {
                analyze = true;
                continue;
            }
            if (s.depth > depth || s.token.type == SqlToken::Type::OpenParen
                || s.token.type == SqlToken::Type::CloseParen)
                continue; // PostgreSQL option list: (ANALYZE, BUFFERS, FORMAT JSON)
            if (word
                && isAnyOf(text,
                           {L("QUERY"), L("PLAN"), L("VERBOSE"), L("FORMAT"), L("JSON"), L("TEXT"),
                            L("XML"), L("YAML"), L("TREE"), L("TRADITIONAL"), L("EXTENDED"),
                            L("PARTITIONS")}))
                continue;
            if (s.token.type == SqlToken::Type::Symbol && text == u"=")
                continue; // MySQL FORMAT=JSON
            break;
        }
        if (i >= tokens.size())
            return StatementClass::Read;
        return analyze ? classifyFrom(sql, tokens, i) : StatementClass::Read;
    }
    if (isAnyOf(w,
                {L("INSERT"), L("REPLACE"), L("UPSERT"), L("MERGE"), L("CALL"), L("DO"), L("EXEC"),
                 L("EXECUTE"), L("VACUUM"), L("REINDEX"), L("CLUSTER"), L("REFRESH"), L("LOAD"),
                 L("IMPORT")}))
        return StatementClass::Write;
    if (is(w, L("COPY")))
        return hasTopLevelWord(sql, tokens, index + 1, L("FROM")) ? StatementClass::Write
                                                                  : StatementClass::Read;
    if (isAnyOf(w, {L("UPDATE"), L("DELETE")}))
        return updateOrDelete(sql, tokens, index);
    if (is(w, L("TRUNCATE")))
        return StatementClass::WriteUnbounded;
    if (isAnyOf(w,
                {L("CREATE"), L("ALTER"), L("DROP"), L("RENAME"), L("COMMENT"), L("GRANT"),
                 L("REVOKE"), L("SECURITY")}))
        return StatementClass::Ddl;
    if (isAnyOf(w,
                {L("BEGIN"), L("START"), L("COMMIT"), L("END"), L("ROLLBACK"), L("SAVEPOINT"),
                 L("RELEASE"), L("ABORT"), L("PREPARE")})) {
        // PREPARE TRANSACTION is Tx; PREPARE name AS … is a statement definition.
        if (is(w, L("PREPARE")))
            return hasTopLevelWord(sql, tokens, index + 1, L("TRANSACTION"))
                ? StatementClass::Tx
                : StatementClass::Other;
        return StatementClass::Tx;
    }
    if (is(w, L("PRAGMA")))
        return hasTopLevelSymbol(sql, tokens, u'=') ? StatementClass::Other : StatementClass::Read;
    return StatementClass::Other;
}

QString quoteString(QStringView text)
{
    QString out;
    out.reserve(text.size() + 2);
    out += u'\'';
    for (const QChar c : text) {
        if (c == u'\'')
            out += u'\'';
        out += c;
    }
    out += u'\'';
    return out;
}

} // namespace

QString statementClassName(StatementClass c)
{
    switch (c) {
    case StatementClass::Read:
        return QStringLiteral("read");
    case StatementClass::Write:
        return QStringLiteral("write");
    case StatementClass::WriteUnbounded:
        return QStringLiteral("write-unbounded");
    case StatementClass::Ddl:
        return QStringLiteral("ddl");
    case StatementClass::Tx:
        return QStringLiteral("tx");
    case StatementClass::Other:
        return QStringLiteral("other");
    }
    return {};
}

QList<SqlToken> SqlDialect::tokenize(QStringView sql) const
{
    return tokenizeSql(sql, m_options);
}

bool SqlDialect::qualifiesWith(QStringView kind) const
{
    return kind == kind::Database || kind == kind::Schema;
}

QString SqlDialect::qualifiedName(const ObjectPath &path) const
{
    QStringList parts;
    for (const ObjectRef &r : path.parts) {
        if (r.kind == kind::Group)
            continue;
        if ((r.kind == kind::Database || r.kind == kind::Schema) && !qualifiesWith(r.kind))
            continue;
        parts << quoteIdentifier(r.name);
    }
    return parts.join(u'.');
}

namespace {

QString whereClause(const BrowseRequest &request)
{
    const QString where = request.where.trimmed();
    return where.isEmpty() ? QString() : QStringLiteral(" WHERE ") + where;
}

} // namespace

QString SqlDialect::browseQuery(const BrowseRequest &request) const
{
    QString sql
        = QStringLiteral("SELECT * FROM ") + qualifiedName(request.object) + whereClause(request);
    if (!request.orderBy.isEmpty()) {
        QStringList keys;
        for (const SortKey &k : request.orderBy)
            keys << quoteIdentifier(k.column) + (k.descending ? u" DESC"_s : QString());
        sql += QStringLiteral(" ORDER BY ") + keys.join(u", ");
    }
    if (request.limit >= 0)
        sql += QStringLiteral(" LIMIT %1").arg(request.limit);
    if (request.offset > 0)
        sql += QStringLiteral(" OFFSET %1").arg(request.offset);
    return sql;
}

QString SqlDialect::countQuery(const BrowseRequest &request) const
{
    return QStringLiteral("SELECT count(*) FROM ") + qualifiedName(request.object)
        + whereClause(request);
}

QString SqlDialect::quoteIdentifier(QStringView name) const
{
    QString out;
    out.reserve(name.size() + 2);
    out += u'"';
    for (const QChar c : name) {
        if (c == u'"')
            out += u'"';
        out += c;
    }
    out += u'"';
    return out;
}

QString SqlDialect::quoteBytes(const QByteArray &bytes) const
{
    return QStringLiteral("X'") + QString::fromLatin1(bytes.toHex()) + u'\'';
}

QString SqlDialect::rowChangeSql(const RowChange &change) const
{
    const QString table = qualifiedName(change.table);
    const auto where = [this, &change] {
        QStringList parts;
        for (const auto &[column, value] : change.key)
            parts << quoteIdentifier(column)
                    + (value.isNull() ? u" IS NULL"_s : u" = "_s + quoteLiteral(value));
        return QStringLiteral(" WHERE ") + parts.join(u" AND "_s);
    };
    switch (change.kind) {
    case RowChange::Kind::Insert: {
        if (change.values.isEmpty())
            return insertDefaultsSql(table);
        QStringList columns;
        QStringList values;
        for (const auto &[column, value] : change.values) {
            columns << quoteIdentifier(column);
            values << quoteLiteral(value);
        }
        return QStringLiteral("INSERT INTO %1 (%2) VALUES (%3)")
            .arg(table, columns.join(u", "_s), values.join(u", "_s));
    }
    case RowChange::Kind::Update: {
        QStringList sets;
        for (const auto &[column, value] : change.values)
            sets << quoteIdentifier(column) + u" = "_s + quoteLiteral(value);
        return QStringLiteral("UPDATE ") + table + QStringLiteral(" SET ") + sets.join(u", "_s)
            + where();
    }
    case RowChange::Kind::Delete:
        return QStringLiteral("DELETE FROM ") + table + where();
    }
    return {};
}

QString SqlDialect::beginTransactionSql() const
{
    return QStringLiteral("BEGIN");
}

QString SqlDialect::insertDefaultsSql(const QString &qualifiedTable) const
{
    return QStringLiteral("INSERT INTO ") + qualifiedTable + QStringLiteral(" DEFAULT VALUES");
}

QString SqlDialect::quoteLiteral(const Value &value) const
{
    switch (value.kind()) {
    case ValueKind::Null:
        return QStringLiteral("NULL");
    case ValueKind::Bool:
        return value.toBool() ? QStringLiteral("TRUE") : QStringLiteral("FALSE");
    case ValueKind::Int:
        return QString::number(value.toInt());
    case ValueKind::UInt:
        return QString::number(value.toUInt());
    case ValueKind::Double: {
        const double d = value.toDouble();
        if (std::isnan(d))
            return QStringLiteral("NULL");
        if (std::isinf(d))
            return d > 0 ? QStringLiteral("9e999") : QStringLiteral("-9e999");
        return QString::number(d, 'g', 17);
    }
    case ValueKind::Decimal:
        return value.toText();
    case ValueKind::Bytes:
        return quoteBytes(value.toBytes());
    case ValueKind::Uuid:
        return quoteString(value.toUuid().toString(QUuid::WithoutBraces));
    case ValueKind::Array: {
        QStringList parts; // PostgreSQL-style array literal as text; engines override
        for (const Value &v : value.toArray())
            parts << (v.isNull() ? QStringLiteral("NULL") : v.toText());
        return quoteString(QString(u'{' + parts.join(u',') + u'}'));
    }
    default:
        return quoteString(value.toText());
    }
}

bool SqlDialect::opensCompoundBody(const QList<QStringView> &leadingWords) const
{
    // CREATE [TEMP|TEMPORARY] TRIGGER … BEGIN … END
    qsizetype i = 0;
    if (i < leadingWords.size() && is(leadingWords.at(i), QLatin1StringView("CREATE")))
        ++i;
    else
        return false;
    if (i < leadingWords.size()
        && isAnyOf(leadingWords.at(i), {QLatin1StringView("TEMP"), QLatin1StringView("TEMPORARY")}))
        ++i;
    return i < leadingWords.size() && is(leadingWords.at(i), QLatin1StringView("TRIGGER"));
}

QList<StatementSpan> SqlDialect::split(QStringView script) const
{
    const QList<SqlToken> tokens = tokenize(script);
    QList<StatementSpan> spans;

    qsizetype first = -1; // first significant token of the current statement
    qsizetype last = -1;
    QList<QStringView> leadingWords;
    bool compound = false;
    bool atomicSeen = false;
    int blockDepth = 0;

    const auto flush = [&] {
        if (first >= 0) {
            const qsizetype start = tokens.at(first).start;
            const qsizetype end = tokens.at(last).start + tokens.at(last).length;
            spans.append({.start = start, .length = end - start});
        }
        first = last = -1;
        leadingWords.clear();
        compound = atomicSeen = false;
        blockDepth = 0;
    };

    for (qsizetype i = 0; i < tokens.size(); ++i) {
        const SqlToken &t = tokens.at(i);
        if (t.type == SqlToken::Type::Semicolon && blockDepth == 0) {
            flush();
            continue;
        }
        if (t.type == SqlToken::Type::Whitespace)
            continue;
        if (t.isTrivia()) {
            if (first < 0)
                continue; // comments before a statement belong to no statement
            last = i;
            continue;
        }
        if (first < 0)
            first = i;
        last = i;

        if (t.type != SqlToken::Type::Word)
            continue;
        const QStringView word = t.text(script);
        if (leadingWords.size() < 4) {
            leadingWords.append(word);
            if (!compound && opensCompoundBody(leadingWords))
                compound = true;
        }
        const bool beginAtomic = atomicSeen && is(word, QLatin1StringView("ATOMIC"));
        atomicSeen = is(word, QLatin1StringView("BEGIN"));
        if (beginAtomic && !compound) {
            compound = true; // BEGIN ATOMIC … END (SQL-standard function body)
            ++blockDepth; // for the BEGIN just before, which was not counted
            continue;
        }
        if (!compound)
            continue;
        if (is(word, QLatin1StringView("BEGIN")) || is(word, QLatin1StringView("CASE")))
            ++blockDepth;
        else if (is(word, QLatin1StringView("END")) && blockDepth > 0)
            --blockDepth;
    }
    flush();
    return spans;
}

StatementClass SqlDialect::classify(QStringView statement) const
{
    const QList<SqlToken> tokens = tokenize(statement);
    return classifyFrom(statement, significant(statement, tokens), 0);
}

bool SqlDialect::runsInTransaction(QStringView statement) const
{
    const QList<SqlToken> tokens = tokenize(statement);
    QList<QStringView> words;
    for (const SqlToken &t : tokens) {
        if (t.type == SqlToken::Type::Word && words.size() < 4)
            words << t.text(statement);
    }
    return !words.isEmpty() && classify(statement) != StatementClass::Tx
        && allowedInTransaction(words);
}

bool SqlDialect::allowedInTransaction(const QList<QStringView> &leadingWords) const
{
    (void)leadingWords;
    return true;
}

QList<Placeholder> SqlDialect::placeholders(QStringView statement) const
{
    QList<Placeholder> out;
    const QList<SqlToken> tokens = tokenize(statement);
    for (const SqlToken &t : tokens) {
        if (t.type != SqlToken::Type::Placeholder)
            continue;
        const QStringView text = t.text(statement);
        out.append({.start = t.start, .length = t.length, .name = text.mid(1).toString()});
    }
    return out;
}

TableChange TableChange::unchanged(const TableDef &table)
{
    TableChange change{.before = table,
                       .after = table,
                       .origins = {},
                       .indexOrigins = {},
                       .uniqueOrigins = {},
                       .foreignKeyOrigins = {},
                       .checkOrigins = {}};
    for (const ColumnDef &c : table.columns)
        change.origins << c.name;
    for (const IndexDef &i : table.indexes)
        change.indexOrigins << i.name;
    for (const ConstraintDef &u : table.uniques)
        change.uniqueOrigins << u.name;
    for (const ForeignKeyDef &fk : table.foreignKeys)
        change.foreignKeyOrigins << fk.name;
    for (const ConstraintDef &c : table.checks)
        change.checkOrigins << c.name;
    return change;
}

namespace {

// Each origin names an item of `before` once, or is empty (new).
template<typename T>
Result<void> checkOrigins(const QList<T> &before, const QStringList &origins, qsizetype count,
                          const QString &what)
{
    if (origins.size() != count)
        return fail(DbError::Category::Other,
                    u"Every %1 needs its origin (empty for a new one)."_s.arg(what));
    QSet<QString> seen;
    for (const QString &origin : origins) {
        if (origin.isEmpty())
            continue;
        const bool known
            = std::ranges::any_of(before, [&](const T &t) { return t.name == origin; });
        if (!known || seen.contains(origin))
            return fail(DbError::Category::Other,
                        u"The %1 “%2” is not in the table, or appears twice."_s.arg(what, origin));
        seen.insert(origin);
    }
    return {};
}

} // namespace

Result<void> checkTableChange(const TableChange &change, bool typesRequired)
{
    const auto invalid = [](const QString &message) {
        return fail(DbError::Category::Other, message);
    };
    const TableDef &after = change.after;
    if (after.name.trimmed().isEmpty())
        return invalid(u"The table needs a name."_s);
    if (change.origins.size() != after.columns.size())
        return invalid(u"Every column needs its origin (empty for a new one)."_s);
    if (after.columns.isEmpty())
        return invalid(u"A table needs at least one column."_s);
    QSet<QString> names;
    QSet<QString> origins;
    for (qsizetype i = 0; i < after.columns.size(); ++i) {
        const ColumnDef &c = after.columns.at(i);
        if (c.name.trimmed().isEmpty())
            return invalid(u"Column %1 needs a name."_s.arg(i + 1));
        if (names.contains(c.name.toLower()))
            return invalid(u"Two columns are named “%1”."_s.arg(c.name));
        names.insert(c.name.toLower());
        if (typesRequired && c.type.trimmed().isEmpty() && c.generatedExpr.isEmpty())
            return invalid(u"Column “%1” needs a type."_s.arg(c.name));
        const QString &origin = change.origins.at(i);
        if (origin.isEmpty())
            continue;
        if (!change.before.column(origin))
            return invalid(u"Column “%1” is not in the table."_s.arg(origin));
        if (origins.contains(origin))
            return invalid(u"Column “%1” appears twice."_s.arg(origin));
        origins.insert(origin);
    }

    // Keys and constraints name columns of the table (index parts may be expressions).
    const auto columnsOf = [&](const QStringList &columns, const QString &owner) -> Result<void> {
        if (columns.isEmpty())
            return invalid(u"“%1” needs at least one column."_s.arg(owner));
        for (const QString &c : columns) {
            if (!after.column(c))
                return invalid(
                    u"“%1” names “%2”, which is not a column of the table."_s.arg(owner, c));
        }
        return {};
    };
    const auto named
        = [&](const QString &name, QSet<QString> &seen, const QString &what) -> Result<void> {
        if (name.trimmed().isEmpty())
            return invalid(u"Every %1 needs a name."_s.arg(what));
        if (seen.contains(name.toLower()))
            return invalid(u"Two %1s are named “%2”."_s.arg(what, name));
        seen.insert(name.toLower());
        return {};
    };
    if (!after.primaryKey.isEmpty()) {
        if (Result<void> ok = columnsOf(after.primaryKey, u"PRIMARY KEY"_s); !ok)
            return ok;
    }
    QSet<QString> indexNames;
    for (const ConstraintDef &u : after.uniques) {
        if (Result<void> ok = named(u.name, indexNames, u"key or index"_s); !ok)
            return ok;
        if (Result<void> ok = columnsOf(u.columns, u.name); !ok)
            return ok;
    }
    for (const IndexDef &i : after.indexes) {
        if (after.isConstraintIndex(i))
            continue;
        if (Result<void> ok = named(i.name, indexNames, u"key or index"_s); !ok)
            return ok;
        if (i.columns.isEmpty() || std::ranges::any_of(i.columns, [](const QString &c) {
                return c.trimmed().isEmpty();
            }))
            return invalid(u"Index “%1” needs its columns."_s.arg(i.name));
    }
    QSet<QString> fkNames;
    for (const ForeignKeyDef &fk : after.foreignKeys) {
        if (Result<void> ok = named(fk.name, fkNames, u"foreign key"_s); !ok)
            return ok;
        if (Result<void> ok = columnsOf(fk.columns, fk.name); !ok)
            return ok;
        if (fk.refTable.trimmed().isEmpty())
            return invalid(u"Foreign key “%1” needs the table it references."_s.arg(fk.name));
        if (fk.refColumns.size() != fk.columns.size())
            return invalid(
                u"Foreign key “%1” needs as many referenced columns as columns."_s.arg(fk.name));
    }
    QSet<QString> checkNames;
    for (const ConstraintDef &c : after.checks) {
        if (Result<void> ok = named(c.name, checkNames, u"check"_s); !ok)
            return ok;
        if (c.expression.trimmed().isEmpty())
            return invalid(u"Check “%1” needs an expression."_s.arg(c.name));
    }
    if (Result<void> ok = checkOrigins(change.before.indexes, change.indexOrigins,
                                       after.indexes.size(), u"index"_s);
        !ok)
        return ok;
    if (Result<void> ok = checkOrigins(change.before.uniques, change.uniqueOrigins,
                                       after.uniques.size(), u"unique key"_s);
        !ok)
        return ok;
    if (Result<void> ok = checkOrigins(change.before.foreignKeys, change.foreignKeyOrigins,
                                       after.foreignKeys.size(), u"foreign key"_s);
        !ok)
        return ok;
    return checkOrigins(change.before.checks, change.checkOrigins, after.checks.size(), u"check"_s);
}

bool TableObjectChanges::isEmpty() const
{
    return dropPrimary.isEmpty() && !addPrimary && renamePrimary.first.isEmpty()
        && dropIndexes.isEmpty() && addIndexes.isEmpty() && renameIndexes.isEmpty()
        && dropUniques.isEmpty() && addUniques.isEmpty() && renameUniques.isEmpty()
        && dropForeignKeys.isEmpty() && addForeignKeys.isEmpty() && renameForeignKeys.isEmpty()
        && dropChecks.isEmpty() && addChecks.isEmpty() && renameChecks.isEmpty();
}

namespace {

// Pairs `after` items with the `before` item their origin names: unchanged, renamed, or
// changed (dropped and added again); `before` items nothing names are dropped.
template<typename T, typename Same>
void diffItems(const QList<T> &before, const QList<T> &after, const QStringList &origins, Same same,
               QList<T> &drop, QList<T> &add, QList<TableObjectChanges::Rename> &rename)
{
    QSet<QString> kept;
    for (qsizetype i = 0; i < after.size(); ++i) {
        const T &now = after.at(i);
        const QString origin = origins.value(i);
        const auto was = std::ranges::find(before, origin, &T::name);
        if (origin.isEmpty() || was == before.end()) {
            add << now;
            continue;
        }
        kept.insert(origin);
        if (!same(*was, now)) {
            drop << *was;
            add << now;
        } else if (was->name != now.name) {
            rename << TableObjectChanges::Rename{was->name, now.name};
        }
    }
    for (const T &was : before) {
        if (!kept.contains(was.name))
            drop << was;
    }
}

QString normalizedAction(const QString &action)
{
    const QString a = action.trimmed().toUpper();
    return a.isEmpty() ? u"NO ACTION"_s : a;
}

} // namespace

TableObjectChanges tableObjectChanges(const TableChange &change)
{
    const TableDef &before = change.before;
    const TableDef &after = change.after;
    // Column names of `before` as the change renames them.
    QHash<QString, QString> renamed;
    for (qsizetype i = 0; i < after.columns.size(); ++i) {
        const QString origin = change.origins.value(i);
        if (!origin.isEmpty())
            renamed.insert(origin, after.columns.at(i).name);
    }
    const auto columns = [&renamed](const QStringList &list) {
        QStringList out;
        out.reserve(list.size());
        for (const QString &c : list)
            out << renamed.value(c, c);
        return out;
    };

    TableObjectChanges out;
    const QStringList primaryWas = columns(before.primaryKey);
    if (primaryWas != after.primaryKey) {
        out.dropPrimary = before.primaryKey.isEmpty()
            ? QString()
            : (before.primaryKeyName.isEmpty() ? u"PRIMARY"_s : before.primaryKeyName);
        out.addPrimary = !after.primaryKey.isEmpty();
    } else if (!after.primaryKey.isEmpty() && !after.primaryKeyName.isEmpty()
               && after.primaryKeyName != before.primaryKeyName) {
        out.renamePrimary = {before.primaryKeyName, after.primaryKeyName};
    }

    // Plain indexes only, with their origins.
    QList<IndexDef> indexesBefore;
    for (const IndexDef &i : before.indexes) {
        if (!before.isConstraintIndex(i))
            indexesBefore << i;
    }
    QList<IndexDef> indexesAfter;
    QStringList indexOrigins;
    for (qsizetype i = 0; i < after.indexes.size(); ++i) {
        // An index that backed a key in `before` stays the key's, whatever it is called now.
        const QString origin = change.indexOrigins.value(i);
        const auto was = std::ranges::find(before.indexes, origin, &IndexDef::name);
        const bool keyIndex
            = !origin.isEmpty() && was != before.indexes.end() && before.isConstraintIndex(*was);
        if (!keyIndex && !after.isConstraintIndex(after.indexes.at(i))) {
            indexesAfter << after.indexes.at(i);
            indexOrigins << change.indexOrigins.value(i);
        }
    }
    diffItems(
        indexesBefore, indexesAfter, indexOrigins,
        [&](const IndexDef &was, const IndexDef &now) {
            return columns(was.columns) == now.columns && was.unique == now.unique
                && (now.method.isEmpty()
                    || was.method.compare(now.method, Qt::CaseInsensitive) == 0)
                && was.predicate.trimmed() == now.predicate.trimmed();
        },
        out.dropIndexes, out.addIndexes, out.renameIndexes);
    diffItems(
        before.uniques, after.uniques, change.uniqueOrigins,
        [&](const ConstraintDef &was, const ConstraintDef &now) {
            return columns(was.columns) == now.columns;
        },
        out.dropUniques, out.addUniques, out.renameUniques);
    diffItems(
        before.foreignKeys, after.foreignKeys, change.foreignKeyOrigins,
        [&](const ForeignKeyDef &was, const ForeignKeyDef &now) {
            const QString wasSchema = was.refSchema.isEmpty() ? before.schema : was.refSchema;
            const QString nowSchema = now.refSchema.isEmpty() ? before.schema : now.refSchema;
            return columns(was.columns) == now.columns && wasSchema == nowSchema
                && was.refTable == now.refTable && was.refColumns == now.refColumns
                && normalizedAction(was.onUpdate) == normalizedAction(now.onUpdate)
                && normalizedAction(was.onDelete) == normalizedAction(now.onDelete);
        },
        out.dropForeignKeys, out.addForeignKeys, out.renameForeignKeys);
    diffItems(
        before.checks, after.checks, change.checkOrigins,
        [](const ConstraintDef &was, const ConstraintDef &now) {
            return was.expression.trimmed() == now.expression.trimmed();
        },
        out.dropChecks, out.addChecks, out.renameChecks);
    return out;
}

Result<DdlPlan> SqlDialect::tableChanges(const TableChange &) const
{
    return fail(DbError::Category::Unsupported,
                u"Structure editing is not available for this engine yet."_s);
}

Result<void> checkViewChange(const ViewChange &change)
{
    const auto invalid = [](const QString &message) {
        return fail(DbError::Category::Other, message);
    };
    const ViewDef &after = change.after;
    if (after.name.trimmed().isEmpty())
        return invalid(u"The view needs a name."_s);
    if (after.query.trimmed().isEmpty())
        return invalid(u"The view needs a query."_s);
    static const QStringList checkOptions{QString(), u"LOCAL"_s, u"CASCADED"_s};
    if (!checkOptions.contains(after.checkOption))
        return invalid(u"Unknown check option \"%1\"."_s.arg(after.checkOption));
    if (!change.creates()) {
        if (after.kind != change.before.kind)
            return invalid(u"A view can't change its kind."_s);
        if (after.schema != change.before.schema)
            return invalid(u"Moving a view to another schema is not supported."_s);
    }
    QSet<QString> seen;
    for (const QString &column : after.columnNames) {
        if (column.trimmed().isEmpty())
            return invalid(u"Every column of the view's column list needs a name."_s);
        const QString key = column.toLower();
        if (seen.contains(key))
            return invalid(u"The column \"%1\" is listed twice."_s.arg(column));
        seen.insert(key);
    }
    QSet<QString> indexNames;
    for (const IndexDef &index : after.indexes) {
        if (index.name.trimmed().isEmpty())
            return invalid(u"Every index needs a name."_s);
        if (index.columns.isEmpty())
            return invalid(u"The index \"%1\" needs a column or an expression."_s.arg(index.name));
        const QString key = index.name.toLower();
        if (indexNames.contains(key))
            return invalid(u"The index name \"%1\" is used twice."_s.arg(index.name));
        indexNames.insert(key);
    }
    return {};
}

Result<void> checkRoutineChange(const RoutineChange &change)
{
    const auto invalid = [](const QString &message) {
        return fail(DbError::Category::Other, message);
    };
    const RoutineDef &after = change.after;
    const bool function = after.kind == kind::Function;
    if (!function && after.kind != kind::Procedure)
        return invalid(u"Unknown routine kind \"%1\"."_s.arg(after.kind));
    const QString noun = function ? u"function"_s : u"procedure"_s;
    if (after.name.trimmed().isEmpty())
        return invalid(u"The %1 needs a name."_s.arg(noun));
    if (after.body.trimmed().isEmpty())
        return invalid(u"The %1 needs a body."_s.arg(noun));
    if (!change.creates()) {
        if (after.kind != change.before.kind)
            return invalid(u"A function can't become a procedure, or the other way."_s);
        if (after.schema != change.before.schema)
            return invalid(u"Moving a %1 to another schema is not supported."_s.arg(noun));
    }
    static const QStringList modes{u"IN"_s, u"OUT"_s, u"INOUT"_s, u"VARIADIC"_s};
    QSet<QString> names;
    for (const RoutineArgument &argument : after.arguments) {
        if (!modes.contains(argument.mode))
            return invalid(u"Unknown argument mode \"%1\"."_s.arg(argument.mode));
        if (argument.type.trimmed().isEmpty())
            return invalid(argument.name.isEmpty()
                               ? u"Every argument needs a type."_s
                               : u"The argument \"%1\" needs a type."_s.arg(argument.name));
        if (argument.name.isEmpty())
            continue;
        const QString key = argument.name.toLower();
        if (names.contains(key))
            return invalid(u"The argument name \"%1\" is used twice."_s.arg(argument.name));
        names.insert(key);
    }
    if (function) {
        if (after.returnType.trimmed().isEmpty() && after.returnsTable.isEmpty())
            return invalid(u"The function needs a return type."_s);
        if (!after.returnType.trimmed().isEmpty() && !after.returnsTable.isEmpty())
            return invalid(u"A function returns a type or a table, not both."_s);
        for (const RoutineArgument &column : after.returnsTable) {
            if (column.name.trimmed().isEmpty() || column.type.trimmed().isEmpty())
                return invalid(u"Every column of the returned table needs a name and a type."_s);
            const QString key = column.name.toLower();
            if (names.contains(key))
                return invalid(u"The name \"%1\" is used twice."_s.arg(column.name));
            names.insert(key);
        }
    } else if (!after.returnType.isEmpty() || !after.returnsTable.isEmpty()) {
        return invalid(u"A procedure returns nothing."_s);
    }
    return {};
}

QString routineArguments(const IDialect &dialect, const QList<RoutineArgument> &arguments,
                         bool defaults, bool modes)
{
    QStringList parts;
    for (const RoutineArgument &argument : arguments) {
        QStringList words;
        if (modes)
            words << argument.mode;
        if (!argument.name.isEmpty())
            words << dialect.quoteIdentifier(argument.name);
        words << argument.type.trimmed();
        QString part = words.join(u' ');
        if (defaults && !argument.defaultValue.trimmed().isEmpty())
            part += u" DEFAULT "_s + argument.defaultValue.trimmed();
        parts << part;
    }
    return u'(' + parts.join(u", "_s) + u')';
}

Result<void> checkTriggerChange(const TriggerChange &change, const ObjectEditFeatures &features)
{
    const auto invalid = [](const QString &message) {
        return fail(DbError::Category::Other, message);
    };
    const TriggerDef &after = change.after;
    if (after.name.trimmed().isEmpty())
        return invalid(u"The trigger needs a name."_s);
    if (after.table.trimmed().isEmpty())
        return invalid(u"The trigger needs a table."_s);
    if (!change.creates() && after.schema != change.before.schema)
        return invalid(u"Moving a trigger to another schema is not supported."_s);
    static const QStringList timings{u"BEFORE"_s, u"AFTER"_s, u"INSTEAD OF"_s};
    if (!timings.contains(after.timing))
        return invalid(u"Unknown trigger timing \"%1\"."_s.arg(after.timing));
    if (after.events.isEmpty())
        return invalid(u"The trigger needs an event: insert, update or delete."_s);
    if (after.events.size() > 1 && !features.triggerEvents)
        return invalid(u"A trigger here runs on one event: insert, update or delete."_s);
    QStringList known{u"INSERT"_s, u"UPDATE"_s, u"DELETE"_s};
    if (features.triggerTruncate)
        known << u"TRUNCATE"_s;
    for (const QString &event : after.events) {
        if (!known.contains(event))
            return invalid(u"Unknown trigger event \"%1\"."_s.arg(event));
        if (after.events.count(event) > 1)
            return invalid(u"The event %1 is named twice."_s.arg(event));
    }
    if (!after.forEachRow && !features.triggerStatements)
        return invalid(u"Triggers here run for each row."_s);
    if (after.timing == u"INSTEAD OF" && !features.triggerInsteadOf)
        return invalid(u"INSTEAD OF triggers are not available for this engine."_s);
    if (after.timing == u"INSTEAD OF" && !after.forEachRow)
        return invalid(u"INSTEAD OF triggers run for each row."_s);
    if (!after.updateColumns.isEmpty()) {
        if (!features.triggerColumns)
            return invalid(u"Update columns are not available for this engine."_s);
        if (!after.events.contains(u"UPDATE"_s))
            return invalid(u"Update columns need the update event."_s);
    }
    if (!after.when.trimmed().isEmpty() && !features.triggerWhen)
        return invalid(u"WHEN conditions are not available for this engine."_s);
    if (features.triggerFunction) {
        if (after.function.trimmed().isEmpty())
            return invalid(u"The trigger needs a function to execute."_s);
    } else if (after.body.trimmed().isEmpty()) {
        return invalid(u"The trigger needs a body."_s);
    }
    if (!after.oldTable.isEmpty() || !after.newTable.isEmpty()) {
        if (!features.triggerTransitionTables)
            return invalid(u"Transition tables are not available for this engine."_s);
        if (after.timing != u"AFTER")
            return invalid(u"Transition tables are for AFTER triggers."_s);
        if (!after.oldTable.isEmpty() && !after.events.contains(u"UPDATE"_s)
            && !after.events.contains(u"DELETE"_s))
            return invalid(u"The old table needs the update or delete event."_s);
        if (!after.newTable.isEmpty() && !after.events.contains(u"UPDATE"_s)
            && !after.events.contains(u"INSERT"_s))
            return invalid(u"The new table needs the insert or update event."_s);
    }
    static const QStringList enabled{u"ORIGIN"_s, u"ALWAYS"_s, u"REPLICA"_s, u"DISABLED"_s};
    if (!enabled.contains(after.enabled))
        return invalid(u"Unknown trigger state \"%1\"."_s.arg(after.enabled));
    if (!after.order.isEmpty()) {
        if (!features.triggerOrder)
            return invalid(u"Trigger order is not available for this engine."_s);
        if (after.order != u"FOLLOWS" && after.order != u"PRECEDES")
            return invalid(u"The order is FOLLOWS or PRECEDES another trigger."_s);
        if (after.orderTrigger.trimmed().isEmpty())
            return invalid(u"The order needs the other trigger."_s);
    }
    return {};
}

namespace {

bool isIntervalUnit(const QString &unit)
{
    static const QStringList units{
        u"YEAR"_s,       u"QUARTER"_s,    u"MONTH"_s,       u"WEEK"_s,        u"DAY"_s,
        u"HOUR"_s,       u"MINUTE"_s,     u"SECOND"_s,      u"YEAR_MONTH"_s,  u"DAY_HOUR"_s,
        u"DAY_MINUTE"_s, u"DAY_SECOND"_s, u"HOUR_MINUTE"_s, u"HOUR_SECOND"_s, u"MINUTE_SECOND"_s};
    return units.contains(unit);
}

} // namespace

Result<void> checkEventChange(const EventChange &change)
{
    const auto invalid = [](const QString &message) {
        return fail(DbError::Category::Other, message);
    };
    const EventDef &after = change.after;
    if (after.name.trimmed().isEmpty())
        return invalid(u"The event needs a name."_s);
    if (after.body.trimmed().isEmpty())
        return invalid(u"The event needs a body."_s);
    if (!change.creates() && after.schema != change.before.schema)
        return invalid(u"Moving an event to another database is not supported."_s);
    const bool once = !after.at.trimmed().isEmpty();
    const bool every = !after.interval.trimmed().isEmpty();
    if (once == every)
        return invalid(u"The event runs at a time, or every interval."_s);
    if (every && !isIntervalUnit(after.unit))
        return invalid(u"Unknown interval unit \"%1\"."_s.arg(after.unit));
    if (once && (!after.starts.trimmed().isEmpty() || !after.ends.trimmed().isEmpty()))
        return invalid(u"Starts and ends are for a recurring event."_s);
    static const QStringList statuses{u"ENABLED"_s, u"DISABLED"_s, u"REPLICA"_s};
    if (!statuses.contains(after.status))
        return invalid(u"Unknown event status \"%1\"."_s.arg(after.status));
    return {};
}

namespace {

// A whole number as a sequence takes it: digits with an optional sign.
bool isWholeNumber(const QString &text)
{
    QStringView t = QStringView(text).trimmed();
    if (t.startsWith(u'-') || t.startsWith(u'+'))
        t = t.mid(1);
    return !t.isEmpty() && std::ranges::all_of(t, [](QChar c) { return c.isDigit(); });
}

// Compares whole numbers written as text, whatever their size: -1, 0 or 1.
int compareWhole(const QString &a, const QString &b)
{
    const auto parts = [](const QString &text) {
        QString t = text.trimmed();
        const bool negative = t.startsWith(u'-');
        if (negative || t.startsWith(u'+'))
            t.remove(0, 1);
        while (t.size() > 1 && t.startsWith(u'0'))
            t.remove(0, 1);
        return std::pair{negative && t != u"0", t};
    };
    const auto [aNegative, aDigits] = parts(a);
    const auto [bNegative, bDigits] = parts(b);
    if (aNegative != bNegative)
        return aNegative ? -1 : 1;
    int magnitude = aDigits.size() != bDigits.size() ? (aDigits.size() < bDigits.size() ? -1 : 1)
                                                     : aDigits.compare(bDigits);
    magnitude = magnitude < 0 ? -1 : (magnitude > 0 ? 1 : 0);
    return aNegative ? -magnitude : magnitude;
}

} // namespace

Result<void> checkSequenceChange(const SequenceChange &change)
{
    const auto invalid = [](const QString &message) {
        return fail(DbError::Category::Other, message);
    };
    const SequenceDef &after = change.after;
    if (after.name.trimmed().isEmpty())
        return invalid(u"The sequence needs a name."_s);
    if (!change.creates() && after.schema != change.before.schema)
        return invalid(u"Moving a sequence to another schema is not supported."_s);
    const std::array<std::pair<QString, QString>, 3> numbers{
        {{u"Start"_s, after.start}, {u"Minimum"_s, after.minimum}, {u"Maximum"_s, after.maximum}}};
    for (const auto &[label, value] : numbers) {
        if (!value.trimmed().isEmpty() && !isWholeNumber(value))
            return invalid(u"%1 must be a whole number."_s.arg(label));
    }
    if (!isWholeNumber(after.increment) || compareWhole(after.increment, u"0"_s) == 0)
        return invalid(u"Increment must be a whole number other than 0."_s);
    if (!isWholeNumber(after.cache) || compareWhole(after.cache, u"1"_s) < 0)
        return invalid(u"Cache must be a whole number, 1 or more."_s);
    const bool hasMin = !after.minimum.trimmed().isEmpty();
    const bool hasMax = !after.maximum.trimmed().isEmpty();
    if (hasMin && hasMax && compareWhole(after.minimum, after.maximum) >= 0)
        return invalid(u"The minimum must be below the maximum."_s);
    if (!after.start.trimmed().isEmpty()) {
        if (hasMin && compareWhole(after.start, after.minimum) < 0)
            return invalid(u"The start can't be below the minimum."_s);
        if (hasMax && compareWhole(after.start, after.maximum) > 0)
            return invalid(u"The start can't be above the maximum."_s);
    }
    if (after.ownedByTable.trimmed().isEmpty() != after.ownedByColumn.trimmed().isEmpty())
        return invalid(u"Owned by needs a table and a column."_s);
    return {};
}

QStringList sequenceOptions(const SequenceChange &change, const QString &noCycle)
{
    const SequenceDef &a = change.after;
    const SequenceDef &b = change.before;
    const bool create = change.creates();
    // Changed: emptied or set, or another number.
    const auto differs = [](const QString &x, const QString &y) {
        const bool xSet = !x.trimmed().isEmpty();
        const bool ySet = !y.trimmed().isEmpty();
        return xSet != ySet || (xSet && compareWhole(x, y) != 0);
    };
    const auto number = [](const QString &text) {
        const QString t = text.trimmed();
        return t.startsWith(u'+') ? t.mid(1) : t;
    };
    QStringList out;
    if (create ? compareWhole(a.increment, u"1"_s) != 0 : differs(a.increment, b.increment))
        out << u"INCREMENT BY "_s + number(a.increment);
    if (create ? !a.minimum.trimmed().isEmpty() : differs(a.minimum, b.minimum))
        out << (a.minimum.trimmed().isEmpty() ? u"NO MINVALUE"_s
                                              : u"MINVALUE "_s + number(a.minimum));
    if (create ? !a.maximum.trimmed().isEmpty() : differs(a.maximum, b.maximum))
        out << (a.maximum.trimmed().isEmpty() ? u"NO MAXVALUE"_s
                                              : u"MAXVALUE "_s + number(a.maximum));
    // An emptied start isn't written: the sequence keeps the one it has.
    if (!a.start.trimmed().isEmpty() && (create || differs(a.start, b.start)))
        out << u"START WITH "_s + number(a.start);
    if (create ? compareWhole(a.cache, u"1"_s) != 0 : differs(a.cache, b.cache))
        out << u"CACHE "_s + number(a.cache);
    if (create ? a.cycle : a.cycle != b.cycle)
        out << (a.cycle ? u"CYCLE"_s : noCycle);
    return out;
}

Result<DdlPlan> SqlDialect::sequenceChanges(const SequenceChange &) const
{
    return fail(DbError::Category::Unsupported, u"Sequences are not available for this engine."_s);
}

Result<DdlPlan> SqlDialect::restartSequence(const ObjectPath &path, const QString &value) const
{
    if (!objectEditFeatures().sequences)
        return fail(DbError::Category::Unsupported,
                    u"Sequences are not available for this engine."_s);
    if (path.isRoot() || path.last().kind != kind::Sequence || path.last().name.isEmpty())
        return fail(DbError::Category::Other, u"Only a sequence is restarted."_s);
    const QString given = value.trimmed();
    if (!given.isEmpty() && !isWholeNumber(given))
        return fail(DbError::Category::Other, u"The value must be a whole number."_s);
    DdlStep step;
    step.sql = u"ALTER SEQUENCE %1 RESTART"_s.arg(qualifiedName(path));
    if (!given.isEmpty())
        step.sql += u" WITH "_s + given;
    step.destructive = true;
    step.note = u"Restarts sequence %1: values it already gave out may be given again"_s.arg(
        path.last().name);
    DdlPlan plan;
    plan.steps << step;
    return plan;
}

Result<void> checkTypeChange(const TypeChange &change)
{
    const auto invalid = [](const QString &message) {
        return fail(DbError::Category::Other, message);
    };
    const TypeDef &before = change.before;
    const TypeDef &after = change.after;
    static const QStringList varieties{u"enum"_s, u"domain"_s, u"composite"_s, u"range"_s};
    if (after.name.trimmed().isEmpty())
        return invalid(u"The type needs a name."_s);
    if (!varieties.contains(after.variety))
        return invalid(u"Unknown kind of type \"%1\"."_s.arg(after.variety));
    if (!change.creates() && after.variety != before.variety)
        return invalid(u"A type stays the kind it was created as."_s);
    if (!change.creates() && after.schema != before.schema)
        return invalid(u"Moving a type to another schema is not supported."_s);
    // Names once each (case kept: PostgreSQL's names and labels are case-sensitive once quoted).
    const auto duplicate = [](const QList<TypeMember> &members) -> QString {
        QSet<QString> seen;
        for (const TypeMember &m : members) {
            if (!m.name.isEmpty() && seen.contains(m.name))
                return m.name;
            seen.insert(m.name);
        }
        return {};
    };
    if (after.variety == u"enum") {
        if (std::ranges::any_of(after.values, [](const TypeMember &m) { return m.name.isEmpty(); }))
            return invalid(u"Every value of the enum needs a label."_s);
        if (const QString name = duplicate(after.values); !name.isEmpty())
            return invalid(u"The value \"%1\" is in the enum twice."_s.arg(name));
        // The values that were there stay, in their order: PostgreSQL can't remove or move one.
        QStringList kept;
        for (const TypeMember &m : after.values) {
            if (!m.origin.isEmpty())
                kept << m.origin;
        }
        QStringList read;
        for (const TypeMember &m : before.values)
            read << m.name;
        for (const QString &name : std::as_const(read)) {
            if (!change.creates() && !kept.contains(name))
                return invalid(
                    u"PostgreSQL can't remove a value from an enum (\"%1\")."_s.arg(name));
        }
        if (!change.creates() && kept != read)
            return invalid(u"PostgreSQL can't reorder the values an enum has."_s);
    } else if (after.variety == u"domain") {
        if (after.baseType.trimmed().isEmpty())
            return invalid(u"The domain needs a base type."_s);
        if (std::ranges::any_of(
                after.checks, [](const TypeMember &m) { return m.expression.trimmed().isEmpty(); }))
            return invalid(u"Every check needs an expression."_s);
        if (const QString name = duplicate(after.checks); !name.isEmpty())
            return invalid(u"Two checks are named \"%1\"."_s.arg(name));
    } else if (after.variety == u"composite") {
        if (std::ranges::any_of(after.attributes, [](const TypeMember &m) {
                return m.name.isEmpty() || m.type.trimmed().isEmpty();
            }))
            return invalid(u"Every attribute needs a name and a type."_s);
        if (const QString name = duplicate(after.attributes); !name.isEmpty())
            return invalid(u"Two attributes are named \"%1\"."_s.arg(name));
        // ADD ATTRIBUTE appends: new attributes come after the ones there are.
        bool added = false;
        for (const TypeMember &m : after.attributes) {
            if (m.origin.isEmpty() || change.creates())
                added = true;
            else if (added)
                return invalid(u"New attributes go after the existing ones."_s);
        }
        if (!change.creates()) {
            QStringList kept;
            for (const TypeMember &m : after.attributes) {
                if (!m.origin.isEmpty())
                    kept << m.origin;
            }
            QStringList read;
            for (const TypeMember &m : before.attributes) {
                if (kept.contains(m.name))
                    read << m.name;
            }
            if (kept != read)
                return invalid(u"PostgreSQL can't reorder a type's attributes."_s);
        }
    } else if (after.subtype.trimmed().isEmpty()) {
        return invalid(u"The range needs a subtype."_s);
    }
    return {};
}

Result<DdlPlan> SqlDialect::typeChanges(const TypeChange &) const
{
    return fail(DbError::Category::Unsupported, u"Types are not available for this engine."_s);
}

Result<void> checkExtensionChange(const ExtensionChange &change)
{
    const auto invalid = [](const QString &message) {
        return fail(DbError::Category::Other, message);
    };
    const ExtensionDef &before = change.before;
    const ExtensionDef &after = change.after;
    if (after.name.trimmed().isEmpty())
        return invalid(u"Pick the extension to create."_s);
    if (change.creates())
        return {};
    if (after.name != before.name)
        return invalid(u"PostgreSQL can't rename an extension."_s);
    if (after.schema.trimmed().isEmpty())
        return invalid(u"The extension needs a schema."_s);
    if (after.schema != before.schema && !before.relocatable)
        return invalid(u"Extension %1 can't move to another schema."_s.arg(after.name));
    if (after.version != before.version && !before.updates.contains(after.version))
        return invalid(u"Extension %1 has no update from version %2 to %3."_s.arg(
            after.name, before.version, after.version));
    return {};
}

Result<DdlPlan> SqlDialect::extensionChanges(const ExtensionChange &) const
{
    return fail(DbError::Category::Unsupported, u"Extensions are not available for this engine."_s);
}

Result<void> checkRoleChange(const RoleChange &change)
{
    const auto invalid = [](const QString &message) {
        return fail(DbError::Category::Other, message);
    };
    const RoleDef &before = change.before;
    const RoleDef &after = change.after;
    const AccountFeatures &f = change.features;
    const QString what = change.user ? u"user"_s : u"role"_s;
    if (after.name.trimmed().isEmpty())
        return invalid(u"The %1 needs a name."_s.arg(what));
    if (after.connectionLimit < -1)
        return invalid(u"The connection limit is -1 (none) or more."_s);
    const bool hosted = change.user ? f.hosts : f.roleHosts;
    if (hosted && after.host.trimmed().isEmpty())
        return invalid(u"The %1 needs a host (%: any)."_s.arg(what));
    if (!hosted && !after.host.isEmpty())
        return invalid(u"A role on this server has no host."_s);
    if (after.maxQueries < 0 || after.maxUpdates < 0 || after.maxConnections < 0
        || after.maxUserConnections < 0)
        return invalid(u"Limits are 0 (none) or more."_s);
    if (after.passwordLifetime < -1)
        return invalid(u"The password lifetime is a number of days, 0 for never."_s);
    const QString self = accountName(after);
    const QString was = accountName(before);
    for (const QList<RoleMembership> *list : {&after.memberOf, &after.members}) {
        QStringList seen;
        for (const RoleMembership &m : *list) {
            if (m.role.trimmed().isEmpty())
                return invalid(u"Pick the role of each membership."_s);
            if (m.role == self || (!change.creates() && m.role == was))
                return invalid(u"A role can't be a member of itself."_s);
            if (seen.contains(m.role))
                return invalid(u"Role %1 is listed twice."_s.arg(m.role));
            seen << m.role;
        }
    }
    if (!after.defaultRoles.isEmpty()) {
        if (!f.defaultRoles)
            return invalid(u"This server has no default roles."_s);
        if (f.singleDefaultRole && after.defaultRoles.size() > 1)
            return invalid(u"MariaDB starts sessions with one default role."_s);
        for (const QString &role : after.defaultRoles) {
            const bool granted = std::ranges::any_of(
                after.memberOf, [&role](const RoleMembership &m) { return m.role == role; });
            if (!granted)
                return invalid(u"Default role %1 isn't granted."_s.arg(role));
        }
    }
    if (f.hosts) {
        if (after.comment != before.comment && !f.comments)
            return invalid(u"This server keeps no comments on accounts."_s);
        if (!change.creates() && before.passwordExpired && !after.passwordExpired
            && after.password.isEmpty())
            return invalid(u"Type a new password to end its expiry."_s);
        const bool socket = after.authPlugin.contains(u"socket"_s);
        if (!change.creates() && after.authPlugin != before.authPlugin && !socket
            && after.password.isEmpty())
            return invalid(u"Type a password for the new authentication plugin."_s);
        if (after.passwordLifetime != before.passwordLifetime && !f.passwordLifetime)
            return invalid(u"This server has no password lifetimes."_s);
    }
    return {};
}

Result<DdlPlan> SqlDialect::roleChanges(const RoleChange &) const
{
    return fail(DbError::Category::Unsupported, u"Roles are not available for this engine."_s);
}

Result<DdlPlan> SqlDialect::dropRole(const RoleDef &, bool, const AccountFeatures &,
                                     const QString &, bool) const
{
    return fail(DbError::Category::Unsupported, u"Roles are not available for this engine."_s);
}

Result<DdlPlan> SqlDialect::triggerChanges(const TriggerChange &) const
{
    return fail(DbError::Category::Unsupported,
                u"Editing triggers is not available for this engine."_s);
}

Result<DdlPlan> SqlDialect::eventChanges(const EventChange &) const
{
    return fail(DbError::Category::Unsupported, u"Events are not available for this engine."_s);
}

Result<DdlPlan> SqlDialect::routineChanges(const RoutineChange &) const
{
    return fail(DbError::Category::Unsupported,
                u"Editing functions and procedures is not available for this engine."_s);
}

Result<DdlPlan> SqlDialect::dropRoutine(const RoutineDef &routine, bool cascade) const
{
    if (!objectEditFeatures().routines)
        return fail(DbError::Category::Unsupported,
                    u"Dropping functions and procedures is not available for this engine."_s);
    if (routine.name.isEmpty())
        return fail(DbError::Category::Other, u"Nothing to drop."_s);
    if (cascade && !objectEditFeatures().dropCascade)
        return fail(DbError::Category::Unsupported, u"This engine has no DROP … CASCADE."_s);
    const bool function = routine.kind == kind::Function;
    DdlStep step;
    step.sql
        = u"DROP %1 %2.%3"_s.arg(function ? u"FUNCTION"_s : u"PROCEDURE"_s,
                                 quoteIdentifier(routine.schema), quoteIdentifier(routine.name));
    if (objectEditFeatures().routineOverloads) // the arguments tell them apart
        step.sql += routineArguments(*this, routine.arguments, false);
    if (cascade)
        step.sql += u" CASCADE"_s;
    step.destructive = true;
    const QString noun = function ? u"function"_s : u"procedure"_s;
    step.note = cascade ? u"Drops %1 %2 and everything that depends on it"_s.arg(noun, routine.name)
                        : u"Drops %1 %2"_s.arg(noun, routine.name);
    DdlPlan plan;
    plan.steps << step;
    return plan;
}

QString SqlDialect::routineCall(const RoutineDef &routine) const
{
    const bool function = routine.kind == kind::Function;
    QStringList passed;
    int unnamed = 0;
    for (const RoutineArgument &argument : routine.arguments) {
        if (argument.mode == u"OUT") {
            if (!function)
                passed << u"NULL"_s;
            continue;
        }
        ++unnamed;
        QString name = argument.name;
        // A parameter name: letters, digits and '_' (the editor's :name placeholders).
        if (name.isEmpty() || !std::ranges::all_of(name, [](QChar c) {
                return c.isLetterOrNumber() || c == u'_';
            }))
            name = u"arg%1"_s.arg(unnamed);
        passed << u':' + name;
    }
    const QString call = u"%1.%2(%3)"_s.arg(quoteIdentifier(routine.schema),
                                            quoteIdentifier(routine.name), passed.join(u", "_s));
    if (!function)
        return u"CALL "_s + call;
    const bool set = !routine.returnsTable.isEmpty()
        || routine.returnType.trimmed().startsWith(u"SETOF "_s, Qt::CaseInsensitive);
    return set ? u"SELECT * FROM "_s + call : u"SELECT "_s + call;
}

Result<DdlPlan> SqlDialect::refreshMaterializedView(const ObjectPath &, bool) const
{
    return fail(DbError::Category::Unsupported, u"This engine has no materialized views."_s);
}

Result<DdlPlan> SqlDialect::viewChanges(const ViewChange &) const
{
    return fail(DbError::Category::Unsupported,
                u"Editing views is not available for this engine."_s);
}

Result<DdlPlan> SqlDialect::dropObject(const ObjectPath &path, bool cascade) const
{
    if (path.isRoot() || path.last().name.isEmpty())
        return fail(DbError::Category::Other, u"Nothing to drop."_s);
    const ObjectRef &last = path.last();
    QString what;
    QString noun;
    if (last.kind == kind::View) {
        what = u"VIEW"_s;
        noun = u"view"_s;
    } else if (last.kind == kind::MaterializedView) {
        what = u"MATERIALIZED VIEW"_s;
        noun = u"materialized view"_s;
    } else if (last.kind == kind::Table) {
        what = u"TABLE"_s;
        noun = u"table"_s;
    } else if (last.kind == kind::Sequence) {
        what = u"SEQUENCE"_s;
        noun = u"sequence"_s;
    } else if (last.kind == kind::Type) {
        // DROP TYPE takes a domain too.
        what = u"TYPE"_s;
        noun = u"type"_s;
    } else if (last.kind == kind::Extension) {
        // Its objects go with it.
        what = u"EXTENSION"_s;
        noun = u"extension"_s;
    } else if (last.kind == kind::Trigger || last.kind == kind::Event) {
        // Named in their schema or database, wherever the path reached them from.
        const bool trigger = last.kind == kind::Trigger;
        if (cascade)
            return fail(DbError::Category::Unsupported,
                        u"A trigger or event has nothing that depends on it."_s);
        QStringList parts;
        for (const QLatin1StringView container : {kind::Database, kind::Schema}) {
            const QString name = path.find(container);
            if (qualifiesWith(QString(container)) && !name.isEmpty())
                parts << quoteIdentifier(name);
        }
        parts << quoteIdentifier(last.name);
        DdlStep step;
        step.sql = (trigger ? u"DROP TRIGGER "_s : u"DROP EVENT "_s) + parts.join(u'.');
        step.destructive = true;
        step.note = (trigger ? u"Drops trigger %1"_s : u"Drops event %1"_s).arg(last.name);
        DdlPlan plan;
        plan.steps << step;
        return plan;
    } else {
        return fail(DbError::Category::Unsupported,
                    u"Dropping a %1 is not supported."_s.arg(last.kind));
    }
    if (cascade && !objectEditFeatures().dropCascade)
        return fail(DbError::Category::Unsupported, u"This engine has no DROP … CASCADE."_s);
    DdlStep step;
    step.sql = u"DROP %1 %2"_s.arg(what, qualifiedName(path));
    if (cascade)
        step.sql += u" CASCADE"_s;
    step.destructive = true;
    step.note = cascade ? u"Drops %1 %2 and everything that depends on it"_s.arg(noun, last.name)
        : last.kind == kind::Extension ? u"Drops extension %1 with its objects"_s.arg(last.name)
                                       : u"Drops %1 %2"_s.arg(noun, last.name);
    DdlPlan plan;
    plan.steps << step;
    return plan;
}

bool isReservedWord(QStringView word)
{
    // Reserved in PostgreSQL, MySQL and SQLite alike, or in two of them where a name would read
    // ambiguously in the third.
    static const QSet<QString> reserved{
        u"ALL"_s,          u"ALTER"_s,        u"AND"_s,          u"ANY"_s,
        u"AS"_s,           u"ASC"_s,          u"BETWEEN"_s,      u"BOTH"_s,
        u"BY"_s,           u"CASE"_s,         u"CAST"_s,         u"CHECK"_s,
        u"COLLATE"_s,      u"COLUMN"_s,       u"CONSTRAINT"_s,   u"CREATE"_s,
        u"CROSS"_s,        u"CURRENT_DATE"_s, u"CURRENT_TIME"_s, u"CURRENT_TIMESTAMP"_s,
        u"CURRENT_USER"_s, u"DEFAULT"_s,      u"DELETE"_s,       u"DESC"_s,
        u"DISTINCT"_s,     u"DROP"_s,         u"ELSE"_s,         u"END"_s,
        u"EXCEPT"_s,       u"EXISTS"_s,       u"FALSE"_s,        u"FETCH"_s,
        u"FOR"_s,          u"FOREIGN"_s,      u"FROM"_s,         u"FULL"_s,
        u"GRANT"_s,        u"GROUP"_s,        u"HAVING"_s,       u"IN"_s,
        u"INNER"_s,        u"INSERT"_s,       u"INTERSECT"_s,    u"INTO"_s,
        u"IS"_s,           u"JOIN"_s,         u"LEADING"_s,      u"LEFT"_s,
        u"LIKE"_s,         u"LIMIT"_s,        u"NATURAL"_s,      u"NOT"_s,
        u"NULL"_s,         u"OFFSET"_s,       u"ON"_s,           u"OR"_s,
        u"ORDER"_s,        u"OUTER"_s,        u"PRIMARY"_s,      u"REFERENCES"_s,
        u"RIGHT"_s,        u"SELECT"_s,       u"SET"_s,          u"TABLE"_s,
        u"THEN"_s,         u"TO"_s,           u"TRUE"_s,         u"UNION"_s,
        u"UNIQUE"_s,       u"UPDATE"_s,       u"USER"_s,         u"USING"_s,
        u"VALUES"_s,       u"WHEN"_s,         u"WHERE"_s,        u"WITH"_s,
    };
    return reserved.contains(word.toString().toUpper());
}

bool SqlDialect::needsQuoting(QStringView name) const
{
    if (name.isEmpty())
        return true;
    const QChar first = name.front();
    if (!first.isLetter() && first != u'_')
        return true;
    for (const QChar c : name) {
        if (!c.isLetterOrNumber() && c != u'_' && c != u'$')
            return true;
    }
    return isReservedWord(name);
}

QList<CompletionFunction> SqlDialect::completionFunctions() const
{
    return {};
}

QStringList SqlDialect::completionKeywords(QStringView where) const
{
    (void)where;
    return {};
}

QString escapeLike(QStringView text, QChar escape)
{
    QString out;
    out.reserve(text.size());
    for (const QChar c : text) {
        if (c == escape || c == u'%' || c == u'_')
            out += escape;
        out += c;
    }
    return out;
}

QString SqlDialect::findTextCondition(QStringView column, ValueKind kind, const QString &text,
                                      TextMatch match, bool matchCase) const
{
    (void)kind;
    const QString c = quoteIdentifier(column);
    if (match == TextMatch::Exact) {
        return matchCase
            ? QStringLiteral("%1 = %2").arg(c, quoteLiteral(Value::text(text)))
            : QStringLiteral("LOWER(%1) = LOWER(%2)").arg(c, quoteLiteral(Value::text(text)));
    }
    const QString pattern = (match == TextMatch::Contains ? QStringLiteral("%") : QString())
        + escapeLike(text) + QStringLiteral("%");
    const QString literal = quoteLiteral(Value::text(pattern));
    return matchCase ? QStringLiteral("%1 LIKE %2 ESCAPE '!'").arg(c, literal)
                     : QStringLiteral("LOWER(%1) LIKE LOWER(%2) ESCAPE '!'").arg(c, literal);
}

} // namespace owl
