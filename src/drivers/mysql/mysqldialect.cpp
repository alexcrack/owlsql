// SPDX-License-Identifier: GPL-3.0-or-later
#include "mysqldialect.h"

#include "owl/core/completion.h"

#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <optional>

using namespace Qt::StringLiterals;

namespace owl::mysql {

namespace {

SqlLexerOptions mysqlOptions()
{
    SqlLexerOptions o;
    o.backtickIdentifiers = true;
    o.hashComments = true;
    o.backslashEscapes = true;
    o.doubleQuotedStrings = true;
    o.dashCommentNeedsSpace = true;
    o.questionPlaceholders = true;
    return o;
}

bool is(QStringView word, QLatin1StringView keyword)
{
    return word.compare(keyword, Qt::CaseInsensitive) == 0;
}

bool isWord(QStringView sql, const SqlToken &t, QLatin1StringView keyword)
{
    return t.type == SqlToken::Type::Word && is(t.text(sql), keyword);
}

// '' and \ escaping: valid whether or not NO_BACKSLASH_ESCAPES is set.
QString quoteString(QStringView text)
{
    QString out;
    out.reserve(text.size() + 2);
    out += u'\'';
    for (const QChar c : text) {
        if (c == u'\'')
            out += u'\'';
        else if (c == u'\\' || c == QChar(0))
            out += u'\\';
        out += c == QChar(0) ? QChar(u'0') : c;
    }
    out += u'\'';
    return out;
}

// True when only spaces/tabs precede `pos` on its line.
bool atLineStart(QStringView script, qsizetype pos)
{
    for (qsizetype i = pos - 1; i >= 0; --i) {
        const QChar c = script.at(i);
        if (c == u'\n')
            return true;
        if (c != u' ' && c != u'\t' && c != u'\r')
            return false;
    }
    return true;
}

} // namespace

MySqlDialect::MySqlDialect()
    : SqlDialect(mysqlOptions())
{ }

QString MySqlDialect::quoteIdentifier(QStringView name) const
{
    QString out;
    out.reserve(name.size() + 2);
    out += u'`';
    for (const QChar c : name) {
        if (c == u'`')
            out += u'`';
        out += c;
    }
    out += u'`';
    return out;
}

QString MySqlDialect::quoteLiteral(const Value &value) const
{
    switch (value.kind()) {
    case ValueKind::Null:
    case ValueKind::Bool:
    case ValueKind::Int:
    case ValueKind::UInt:
    case ValueKind::Double:
    case ValueKind::Decimal:
    case ValueKind::Bytes:
        return SqlDialect::quoteLiteral(value);
    case ValueKind::Uuid:
        return quoteString(value.toUuid().toString(QUuid::WithoutBraces));
    default:
        return quoteString(value.toText());
    }
}

QList<StatementSpan> MySqlDialect::split(QStringView script) const
{
    const QList<SqlToken> tokens = tokenize(script);
    QList<StatementSpan> spans;
    QString delimiter = QStringLiteral(";");

    qsizetype first = -1; // first significant token of the current statement
    qsizetype last = -1;
    int significantWords = 0;
    bool compound = false; // stored-program body: ';' inside BEGIN … END does not end it
    int blockDepth = 0;
    QStringView previousWord;

    const auto flush = [&] {
        if (first >= 0) {
            const qsizetype start = tokens.at(first).start;
            const qsizetype end = tokens.at(last).start + tokens.at(last).length;
            spans.append({.start = start, .length = end - start});
        }
        first = last = -1;
        significantWords = 0;
        compound = false;
        blockDepth = 0;
        previousWord = {};
    };
    const auto nextWord = [&](qsizetype i) -> QStringView {
        for (qsizetype j = i + 1; j < tokens.size(); ++j) {
            if (tokens.at(j).isTrivia())
                continue;
            return tokens.at(j).type == SqlToken::Type::Word ? tokens.at(j).text(script)
                                                             : QStringView();
        }
        return {};
    };

    for (qsizetype i = 0; i < tokens.size(); ++i) {
        const SqlToken &t = tokens.at(i);

        // Client command "DELIMITER x" on a line of its own, between statements.
        if (first < 0 && isWord(script, t, QLatin1StringView("DELIMITER"))
            && atLineStart(script, t.start)) {
            qsizetype pos = t.start + t.length;
            while (pos < script.size() && (script.at(pos) == u' ' || script.at(pos) == u'\t'))
                ++pos;
            qsizetype end = pos;
            while (end < script.size() && !script.at(end).isSpace())
                ++end;
            if (end > pos)
                delimiter = script.mid(pos, end - pos).toString();
            while (end < script.size() && script.at(end) != u'\n')
                ++end;
            while (i + 1 < tokens.size() && tokens.at(i + 1).start < end)
                ++i;
            continue;
        }

        const bool code = t.type != SqlToken::Type::String
            && t.type != SqlToken::Type::QuotedIdentifier && !t.isTrivia();
        if (delimiter == u";") {
            if (t.type == SqlToken::Type::Semicolon && blockDepth == 0) {
                flush();
                continue;
            }
        } else if (code && script.mid(t.start).startsWith(delimiter)) {
            flush();
            while (i + 1 < tokens.size() && tokens.at(i + 1).start < t.start + delimiter.size())
                ++i;
            continue;
        }

        if (t.type == SqlToken::Type::Whitespace)
            continue;
        if (t.isTrivia()) {
            if (first >= 0)
                last = i;
            continue;
        }
        if (first < 0)
            first = i;
        last = i;

        if (t.type != SqlToken::Type::Word)
            continue;
        const QStringView word = t.text(script);
        ++significantWords;
        // CREATE [OR REPLACE] [DEFINER = …] [AGGREGATE] PROCEDURE|FUNCTION|TRIGGER|EVENT,
        // or MariaDB's anonymous BEGIN NOT ATOMIC block.
        if (!compound && significantWords <= 12
            && is(tokens.at(first).text(script), QLatin1StringView("CREATE"))
            && (is(word, QLatin1StringView("PROCEDURE")) || is(word, QLatin1StringView("FUNCTION"))
                || is(word, QLatin1StringView("TRIGGER")) || is(word, QLatin1StringView("EVENT"))))
            compound = true;
        if (!compound && significantWords == 2 && is(previousWord, QLatin1StringView("BEGIN"))
            && is(word, QLatin1StringView("NOT"))) {
            compound = true;
            blockDepth = 1;
        }
        if (compound) {
            // BEGIN, and CASE unless it is the CASE of END CASE, open a block.
            if (is(word, QLatin1StringView("BEGIN"))
                || (is(word, QLatin1StringView("CASE"))
                    && !is(previousWord, QLatin1StringView("END")))) {
                ++blockDepth;
            } else if (is(word, QLatin1StringView("END")) && blockDepth > 0) {
                const QStringView next = nextWord(i);
                // END IF / END LOOP / END WHILE / END REPEAT close blocks we do not count.
                if (!(is(next, QLatin1StringView("IF")) || is(next, QLatin1StringView("LOOP"))
                      || is(next, QLatin1StringView("WHILE"))
                      || is(next, QLatin1StringView("REPEAT"))))
                    --blockDepth;
            }
        }
        previousWord = word;
    }
    flush();
    return spans;
}

StatementClass MySqlDialect::classify(QStringView statement) const
{
    const StatementClass base = SqlDialect::classify(statement);
    if (base != StatementClass::Read)
        return base;
    // SELECT … INTO OUTFILE / DUMPFILE writes a file on the server (INTO @var does not).
    const QList<SqlToken> tokens = tokenize(statement);
    int depth = 0;
    bool into = false;
    for (const SqlToken &t : tokens) {
        if (t.isTrivia())
            continue;
        if (t.type == SqlToken::Type::OpenParen) {
            ++depth;
        } else if (t.type == SqlToken::Type::CloseParen) {
            depth = qMax(0, depth - 1);
        } else if (depth == 0 && into
                   && (isWord(statement, t, QLatin1StringView("OUTFILE"))
                       || isWord(statement, t, QLatin1StringView("DUMPFILE")))) {
            return StatementClass::Write;
        }
        into = depth == 0 && isWord(statement, t, QLatin1StringView("INTO"));
    }
    return base;
}

QString MySqlDialect::beginTransactionSql() const
{
    return QStringLiteral("START TRANSACTION");
}

QString MySqlDialect::insertDefaultsSql(const QString &qualifiedTable) const
{
    return QStringLiteral("INSERT INTO ") + qualifiedTable + QStringLiteral(" () VALUES ()");
}

TableEditFeatures MySqlDialect::tableEditFeatures() const
{
    return {.columns = true,
            .reorder = true,
            .keys = true,
            .foreignKeys = true,
            .checks = true,
            .comments = true};
}

namespace {

// An index part as ADD INDEX takes it: a column quoted, a prefix (`name(10)`) with its length,
// an expression in parentheses (MySQL 8.0.13+). The catalog can't report an expression part
// ("<expression>"): such an index can be dropped, not created again.
Result<QString> indexPart(const MySqlDialect &dialect, const TableDef &table, const QString &part)
{
    static const QRegularExpression prefix(uR"(^`?([^`(]+)`?\((\d+)\)$)"_s);
    const QString p = part.trimmed();
    if (table.column(p))
        return dialect.quoteIdentifier(p);
    if (p == u"<expression>"_s)
        return fail(DbError::Category::Unsupported,
                    QStringLiteral("An index on an expression can't be changed here: the server "
                                   "doesn't report the expression."));
    if (const QRegularExpressionMatch m = prefix.match(p);
        m.hasMatch() && table.column(m.captured(1)))
        return dialect.quoteIdentifier(m.captured(1)) + u'(' + m.captured(2) + u')';
    return u'(' + p + u')';
}

QString quoteList(const MySqlDialect &dialect, const QStringList &names)
{
    QStringList out;
    for (const QString &n : names)
        out << dialect.quoteIdentifier(n);
    return out.join(u", "_s);
}

// A column as CREATE TABLE, ADD COLUMN and CHANGE COLUMN take it.
QString columnDefinition(const MySqlDialect &dialect, const ColumnDef &c)
{
    QString out = dialect.quoteIdentifier(c.name) + u' ' + c.type.trimmed();
    if (!c.collation.isEmpty())
        out += QStringLiteral(" COLLATE ") + c.collation;
    if (!c.generatedExpr.isEmpty()) {
        out += QStringLiteral(" AS (%1)").arg(c.generatedExpr);
    } else {
        out += c.nullable ? QStringLiteral(" NULL") : QStringLiteral(" NOT NULL");
        if (!c.defaultExpr.trimmed().isEmpty())
            out += QStringLiteral(" DEFAULT ") + c.defaultExpr.trimmed();
        if (c.autoIncrement)
            out += QStringLiteral(" AUTO_INCREMENT");
        if (!c.onUpdate.isEmpty())
            out += QStringLiteral(" ON UPDATE ") + c.onUpdate;
    }
    if (!c.comment.isEmpty())
        out += QStringLiteral(" COMMENT ") + dialect.quoteLiteral(Value::text(c.comment));
    return out;
}

// Keys, indexes and constraints as CREATE TABLE lists them and ADD takes them.
QString uniqueClause(const MySqlDialect &dialect, const ConstraintDef &u)
{
    return QStringLiteral("UNIQUE INDEX %1 (%2)")
        .arg(dialect.quoteIdentifier(u.name), quoteList(dialect, u.columns));
}

Result<QString> indexClause(const MySqlDialect &dialect, const TableDef &table,
                            const IndexDef &index)
{
    QStringList parts;
    for (const QString &part : index.columns) {
        Result<QString> p = indexPart(dialect, table, part);
        if (!p)
            return fail(p.error());
        parts << *p;
    }
    const QString method = index.method.toUpper();
    const QString kind = method == u"FULLTEXT"_s ? u"FULLTEXT "_s
        : method == u"SPATIAL"_s                 ? u"SPATIAL "_s
        : index.unique                           ? u"UNIQUE "_s
                                                 : QString();
    QString clause = QStringLiteral("%1INDEX %2 (%3)")
                         .arg(kind, dialect.quoteIdentifier(index.name), parts.join(u", "_s));
    if (method == u"HASH"_s)
        clause += QStringLiteral(" USING HASH");
    return clause;
}

QString checkClause(const MySqlDialect &dialect, const ConstraintDef &c)
{
    return QStringLiteral("CONSTRAINT %1 CHECK (%2)")
        .arg(dialect.quoteIdentifier(c.name), c.expression.trimmed());
}

QString foreignKeyClause(const MySqlDialect &dialect, const ForeignKeyDef &fk,
                         const QString &schema)
{
    QString clause
        = QStringLiteral("CONSTRAINT %1 FOREIGN KEY (%2) REFERENCES %3.%4 (%5)")
              .arg(dialect.quoteIdentifier(fk.name), quoteList(dialect, fk.columns),
                   dialect.quoteIdentifier(fk.refSchema.isEmpty() ? schema : fk.refSchema),
                   dialect.quoteIdentifier(fk.refTable), quoteList(dialect, fk.refColumns));
    for (const auto &[what, action] :
         {std::pair{u"UPDATE"_s, fk.onUpdate}, std::pair{u"DELETE"_s, fk.onDelete}}) {
        const QString a = action.trimmed().toUpper();
        if (!a.isEmpty() && a != u"NO ACTION"_s && a != u"RESTRICT"_s)
            clause += QStringLiteral(" ON %1 %2").arg(what, a);
    }
    return clause;
}

// A new table (decision 216): one CREATE TABLE with everything in it.
Result<DdlPlan> createTable(const MySqlDialect &dialect, const TableDef &after)
{
    QStringList lines;
    for (const ColumnDef &c : after.columns)
        lines << columnDefinition(dialect, c);
    if (!after.primaryKey.isEmpty())
        lines << QStringLiteral("PRIMARY KEY (%1)").arg(quoteList(dialect, after.primaryKey));
    for (const ConstraintDef &u : after.uniques)
        lines << uniqueClause(dialect, u);
    for (const IndexDef &index : after.indexes) {
        if (after.isConstraintIndex(index))
            continue;
        Result<QString> clause = indexClause(dialect, after, index);
        if (!clause)
            return fail(clause.error());
        lines << *clause;
    }
    for (const ConstraintDef &c : after.checks)
        lines << checkClause(dialect, c);
    for (const ForeignKeyDef &fk : after.foreignKeys)
        lines << foreignKeyClause(dialect, fk, after.schema);
    QString sql = QStringLiteral("CREATE TABLE %1.%2 (\n    %3\n)")
                      .arg(dialect.quoteIdentifier(after.schema),
                           dialect.quoteIdentifier(after.name), lines.join(u",\n    "_s));
    if (!after.comment.isEmpty())
        sql += QStringLiteral(" COMMENT = ") + dialect.quoteLiteral(Value::text(after.comment));
    DdlPlan plan;
    plan.steps.append(DdlStep{.sql = sql, .destructive = false, .note = {}, .failIfRows = false});
    return plan;
}

} // namespace

Result<DdlPlan> MySqlDialect::tableChanges(const TableChange &change) const
{
    if (Result<void> ok = checkTableChange(change); !ok)
        return fail(ok.error());
    const TableDef &before = change.before;
    const TableDef &after = change.after;
    if (change.creates())
        return createTable(*this, after);
    if (after.schema != before.schema)
        return fail(DbError::Category::Unsupported,
                    QStringLiteral("Moving a table to another database is not supported."));
    const auto definition = [this](const ColumnDef &c) {
        return columnDefinition(*this, c);
    };

    // Fewest moves: the longest run of surviving columns already in their new relative order
    // stays; every other one is placed after its new predecessor. The clauses run in the new
    // order, so each lands next to one already in place. A column restated only to move it
    // costs a table copy (and fails for some defaults under statement-based binlogs).
    QStringList keptBefore;
    for (const ColumnDef &c : before.columns) {
        if (change.origins.contains(c.name))
            keptBefore << c.name;
    }
    QList<qsizetype> order; // the surviving columns' old places, in their new order
    QStringList keptAfter;
    for (const QString &origin : change.origins) {
        if (!origin.isEmpty()) {
            keptAfter << origin;
            order << keptBefore.indexOf(origin);
        }
    }
    QSet<QString> staying;
    {
        QList<qsizetype> length(order.size(), 1);
        QList<qsizetype> previous(order.size(), -1);
        qsizetype best = -1;
        for (qsizetype i = 0; i < order.size(); ++i) {
            for (qsizetype j = 0; j < i; ++j) {
                if (order.at(j) < order.at(i) && length.at(j) + 1 > length.at(i)) {
                    length[i] = length.at(j) + 1;
                    previous[i] = j;
                }
            }
            if (best < 0 || length.at(i) > length.at(best))
                best = i;
        }
        for (qsizetype i = best; i >= 0; i = previous.at(i))
            staying.insert(keptAfter.at(i));
    }

    // Keys and constraints: dropped first, added after the columns. MySQL renames indexes
    // only; a renamed FK or check is dropped and added again.
    TableObjectChanges objects = tableObjectChanges(change);
    for (const auto &[from, to] : objects.renameForeignKeys) {
        const auto was = std::ranges::find(before.foreignKeys, from, &ForeignKeyDef::name);
        const auto now = std::ranges::find(after.foreignKeys, to, &ForeignKeyDef::name);
        if (was != before.foreignKeys.end() && now != after.foreignKeys.end()) {
            objects.dropForeignKeys << *was;
            objects.addForeignKeys << *now;
        }
    }
    for (const auto &[from, to] : objects.renameChecks) {
        const auto was = std::ranges::find(before.checks, from, &ConstraintDef::name);
        const auto now = std::ranges::find(after.checks, to, &ConstraintDef::name);
        if (was != before.checks.end() && now != after.checks.end()) {
            objects.dropChecks << *was;
            objects.addChecks << *now;
        }
    }
    QStringList clauses;
    QStringList dropped;
    QStringList lost; // keys whose guarantee goes
    QStringList renames; // FK columns, renamed first
    QSet<QString> fkColumns;
    for (const ForeignKeyDef &fk : before.foreignKeys) {
        if (std::ranges::none_of(objects.dropForeignKeys,
                                 [&](const ForeignKeyDef &d) { return d.name == fk.name; })) {
            for (const QString &c : fk.columns)
                fkColumns.insert(c);
        }
    }
    // MySQL can't drop a foreign key and add one by the same name in one statement: those
    // drops run first, on their own.
    QStringList firstDrops;
    for (const ForeignKeyDef &fk : objects.dropForeignKeys) {
        const QString clause = QStringLiteral("DROP FOREIGN KEY %1").arg(quoteIdentifier(fk.name));
        if (std::ranges::any_of(objects.addForeignKeys,
                                [&](const ForeignKeyDef &a) { return a.name == fk.name; }))
            firstDrops << clause;
        else
            clauses << clause;
    }
    for (const ConstraintDef &c : objects.dropChecks)
        clauses << QStringLiteral("DROP CONSTRAINT %1").arg(quoteIdentifier(c.name));
    if (!objects.dropPrimary.isEmpty()) {
        clauses << QStringLiteral("DROP PRIMARY KEY");
        if (!objects.addPrimary)
            lost << QStringLiteral("the primary key");
    }
    for (const ConstraintDef &u : objects.dropUniques) {
        clauses << QStringLiteral("DROP INDEX %1").arg(quoteIdentifier(u.name));
        if (std::ranges::none_of(objects.addUniques,
                                 [&](const ConstraintDef &a) { return a.name == u.name; }))
            lost << QStringLiteral("unique key “%1”").arg(u.name);
    }
    for (const IndexDef &i : objects.dropIndexes)
        clauses << QStringLiteral("DROP INDEX %1").arg(quoteIdentifier(i.name));
    for (const ColumnDef &c : before.columns) {
        if (!change.origins.contains(c.name)) {
            clauses << QStringLiteral("DROP COLUMN %1").arg(quoteIdentifier(c.name));
            dropped << c.name;
        }
    }
    for (qsizetype i = 0; i < after.columns.size(); ++i) {
        const ColumnDef &now = after.columns.at(i);
        const QString &origin = change.origins.at(i);
        const QString position = i == 0
            ? QStringLiteral(" FIRST")
            : QStringLiteral(" AFTER %1").arg(quoteIdentifier(after.columns.at(i - 1).name));
        if (origin.isEmpty()) {
            // Appended when only new columns follow it.
            bool last = true;
            for (qsizetype j = i + 1; j < after.columns.size(); ++j)
                last = last && change.origins.at(j).isEmpty();
            clauses << QStringLiteral("ADD COLUMN ") + definition(now)
                    + (last ? QString() : position);
            continue;
        }
        const ColumnDef *was = before.column(origin);
        if (!was)
            continue; // checkTableChange() made sure it is there
        const bool moved = !staying.contains(origin);
        ColumnDef same = now;
        same.name = was->name;
        if (!was->generatedExpr.isEmpty() && !(same == *was))
            return fail(
                DbError::Category::Unsupported,
                QStringLiteral("Generated column “%1” can't be changed yet.").arg(was->name));
        // A column of a foreign key that stays is renamed in a statement of its own: MySQL
        // renames those only in place, and other clauses may need a table copy.
        ColumnDef current = *was;
        if (now.name != was->name && fkColumns.contains(was->name)) {
            current.name = now.name;
            renames << QStringLiteral("CHANGE COLUMN %1 %2")
                           .arg(quoteIdentifier(was->name), definition(current));
        }
        if (now == current && !moved)
            continue; // a rename alone is a change too
        clauses << QStringLiteral("CHANGE COLUMN %1 %2")
                       .arg(quoteIdentifier(current.name), definition(now))
                + (moved ? position : QString());
    }
    if (objects.addPrimary)
        clauses << QStringLiteral("ADD PRIMARY KEY (%1)").arg(quoteList(*this, after.primaryKey));
    for (const ConstraintDef &u : objects.addUniques)
        clauses << u"ADD "_s + uniqueClause(*this, u);
    for (const IndexDef &index : objects.addIndexes) {
        Result<QString> clause = indexClause(*this, after, index);
        if (!clause)
            return fail(clause.error());
        clauses << u"ADD "_s + *clause;
    }
    for (const auto &[from, to] : objects.renameIndexes + objects.renameUniques)
        clauses << QStringLiteral("RENAME INDEX %1 TO %2")
                       .arg(quoteIdentifier(from), quoteIdentifier(to));
    for (const ConstraintDef &c : objects.addChecks)
        clauses << u"ADD "_s + checkClause(*this, c);
    for (const ForeignKeyDef &fk : objects.addForeignKeys)
        clauses << u"ADD "_s + foreignKeyClause(*this, fk, before.schema);
    if (after.comment != before.comment)
        clauses << QStringLiteral("COMMENT = ") + quoteLiteral(Value::text(after.comment));
    if (after.name != before.name)
        clauses << QStringLiteral("RENAME TO %1.%2")
                       .arg(quoteIdentifier(after.schema), quoteIdentifier(after.name));

    DdlPlan plan;
    const QString table = QStringLiteral("ALTER TABLE %1.%2\n    ")
                              .arg(quoteIdentifier(before.schema), quoteIdentifier(before.name));
    if (!firstDrops.isEmpty())
        plan.steps.append(DdlStep{.sql = table + firstDrops.join(QStringLiteral(",\n    ")),
                                  .destructive = false,
                                  .note = {}});
    if (!renames.isEmpty())
        plan.steps.append(DdlStep{.sql = table + renames.join(QStringLiteral(",\n    ")),
                                  .destructive = false,
                                  .note = {}});
    if (clauses.isEmpty())
        return plan;
    DdlStep step;
    step.sql = table + clauses.join(QStringLiteral(",\n    "));
    step.destructive = !dropped.isEmpty() || !lost.isEmpty();
    QStringList notes;
    if (!dropped.isEmpty())
        notes << QStringLiteral("Deletes column(s) %1 and their values.")
                     .arg(dropped.join(QStringLiteral(", ")));
    if (!lost.isEmpty())
        notes << QStringLiteral("Drops %1: values are no longer kept unique by it.")
                     .arg(lost.join(QStringLiteral(", ")));
    step.note = notes.join(u' ');
    plan.steps.append(step);
    return plan;
}

ObjectEditFeatures MySqlDialect::objectEditFeatures() const
{
    return {.dropCascade = false,
            .views = true,
            .viewComments = false,
            .checkOption = true,
            .securityBarrier = false,
            .securityInvoker = false,
            .algorithm = true,
            .definer = true,
            .replaceView = true,
            .materializedViews = false,
            .routines = true,
            .routineOptions = false,
            .routineCharacteristics = true,
            .replaceRoutine = false,
            .routineRename = false,
            .routineOverloads = false,
            .triggers = true,
            .triggerFunction = false,
            .triggerEvents = false,
            .triggerTruncate = false,
            .triggerStatements = false,
            .triggerWhen = false,
            .triggerColumns = false,
            .triggerEnable = false,
            .triggerTransitionTables = false,
            .triggerComments = false,
            .triggerOrder = true,
            .triggerDefiner = true,
            .triggerRename = false,
            .events = true,
            .triggerInsteadOf = false,
            .sequences = true,
            .sequenceTypes = false,
            .sequenceOwner = false,
            .types = false,
            .extensions = false,
            .roles = true,
            .users = true};
}

namespace {

// A step that only runs `sql`.
DdlStep step(const QString &sql)
{
    return DdlStep{.sql = sql, .destructive = false, .note = {}, .failIfRows = false};
}

// "user@host" (as information_schema has it) as DEFINER takes it: `user`@`host`; CURRENT_USER
// as it is.
QString definerClause(const MySqlDialect &dialect, const QString &definer)
{
    if (definer.compare(u"CURRENT_USER"_s, Qt::CaseInsensitive) == 0
        || definer.compare(u"CURRENT_USER()"_s, Qt::CaseInsensitive) == 0)
        return u"CURRENT_USER"_s;
    const qsizetype at = definer.lastIndexOf(u'@');
    if (at < 0)
        return dialect.quoteIdentifier(definer);
    return dialect.quoteIdentifier(definer.left(at)) + u'@'
        + dialect.quoteIdentifier(definer.mid(at + 1));
}

QString createView(const MySqlDialect &dialect, const ViewDef &v, bool orReplace)
{
    QString sql = orReplace ? u"CREATE OR REPLACE"_s : u"CREATE"_s;
    if (!v.algorithm.isEmpty())
        sql += u" ALGORITHM = "_s + v.algorithm;
    if (!v.definer.isEmpty())
        sql += u" DEFINER = "_s + definerClause(dialect, v.definer);
    if (!v.sqlSecurity.isEmpty())
        sql += u" SQL SECURITY "_s + v.sqlSecurity;
    sql += u" VIEW %1.%2"_s.arg(dialect.quoteIdentifier(v.schema), dialect.quoteIdentifier(v.name));
    if (!v.columnNames.isEmpty())
        sql += u" (%1)"_s.arg(quoteList(dialect, v.columnNames));
    QString query = v.query.trimmed();
    while (query.endsWith(u';'))
        query = query.chopped(1).trimmed();
    sql += u" AS\n"_s + query;
    if (!v.checkOption.isEmpty())
        sql += u"\nWITH %1 CHECK OPTION"_s.arg(v.checkOption);
    return sql;
}

} // namespace

Result<DdlPlan> MySqlDialect::viewChanges(const ViewChange &change) const
{
    if (Result<void> ok = checkViewChange(change); !ok)
        return fail(ok.error());
    const ViewDef &before = change.before;
    const ViewDef &after = change.after;
    static const QStringList algorithms{QString(), u"UNDEFINED"_s, u"MERGE"_s, u"TEMPTABLE"_s};
    if (!algorithms.contains(after.algorithm))
        return fail(DbError::Category::Other, u"Unknown algorithm \"%1\"."_s.arg(after.algorithm));
    static const QStringList securities{QString(), u"DEFINER"_s, u"INVOKER"_s};
    if (!securities.contains(after.sqlSecurity))
        return fail(DbError::Category::Other,
                    u"Unknown SQL security \"%1\"."_s.arg(after.sqlSecurity));
    if (after.comment != before.comment && !after.comment.isEmpty())
        return fail(DbError::Category::Unsupported, u"MySQL views have no comments."_s);
    DdlPlan plan;
    if (change.creates()) {
        plan.steps << step(createView(*this, after, false));
        return plan;
    }
    if (after.name != before.name)
        plan.steps << step(u"RENAME TABLE %1.%2 TO %1.%3"_s.arg(quoteIdentifier(before.schema),
                                                                quoteIdentifier(before.name),
                                                                quoteIdentifier(after.name)));
    if (change.recreate) {
        plan.steps << DdlStep{.sql = u"DROP VIEW %1.%2"_s.arg(quoteIdentifier(after.schema),
                                                              quoteIdentifier(after.name)),
                              .destructive = true,
                              .note = u"Drops view %1 and creates it again: what was granted on "
                                      "it is lost"_s.arg(after.name),
                              .failIfRows = false};
        plan.steps << step(createView(*this, after, false));
        return plan;
    }
    const bool defined = after.query.trimmed() != before.query.trimmed()
        || after.columnNames != before.columnNames || after.checkOption != before.checkOption
        || after.algorithm != before.algorithm || after.definer != before.definer
        || after.sqlSecurity != before.sqlSecurity;
    if (defined)
        plan.steps << step(createView(*this, after, true));
    return plan;
}

namespace {

// COMMENT, [NOT] DETERMINISTIC, data access and SQL SECURITY, as CREATE and ALTER take them
// (ALTER takes no DETERMINISTIC).
QString characteristics(const MySqlDialect &dialect, const RoutineDef &r, bool create)
{
    QStringList out;
    if (!r.comment.isEmpty() || !create)
        out << u"COMMENT "_s + dialect.quoteLiteral(Value::text(r.comment));
    if (create)
        out << (r.deterministic ? u"DETERMINISTIC"_s : u"NOT DETERMINISTIC"_s);
    if (!r.dataAccess.isEmpty())
        out << r.dataAccess;
    if (!r.sqlSecurity.isEmpty())
        out << u"SQL SECURITY "_s + r.sqlSecurity;
    return out.join(u' ');
}

QString createRoutine(const MySqlDialect &dialect, const RoutineDef &r)
{
    const bool function = r.kind == kind::Function;
    QString sql = u"CREATE"_s;
    if (!r.definer.isEmpty())
        sql += u" DEFINER = "_s + definerClause(dialect, r.definer);
    sql += u" %1 %2.%3%4"_s.arg(function ? u"FUNCTION"_s : u"PROCEDURE"_s,
                                dialect.quoteIdentifier(r.schema), dialect.quoteIdentifier(r.name),
                                routineArguments(dialect, r.arguments, false, !function));
    if (function)
        sql += u" RETURNS "_s + r.returnType.trimmed();
    sql += u'\n' + characteristics(dialect, r, true);
    QString body = r.body.trimmed();
    while (body.endsWith(u';'))
        body = body.chopped(1).trimmed();
    return sql + u'\n' + body;
}

} // namespace

Result<DdlPlan> MySqlDialect::routineChanges(const RoutineChange &change) const
{
    if (Result<void> ok = checkRoutineChange(change); !ok)
        return fail(ok.error());
    const RoutineDef &before = change.before;
    const RoutineDef &after = change.after;
    const bool function = after.kind == kind::Function;
    const auto invalid = [](const QString &message) {
        return fail(DbError::Category::Other, message);
    };
    for (const RoutineArgument &a : after.arguments) {
        if (a.mode == u"VARIADIC")
            return invalid(u"MySQL has no VARIADIC arguments."_s);
        if (function && a.mode != u"IN")
            return invalid(u"A MySQL function takes IN arguments only."_s);
        if (!a.defaultValue.trimmed().isEmpty())
            return invalid(u"MySQL arguments have no defaults."_s);
        if (a.name.trimmed().isEmpty())
            return invalid(u"Every argument needs a name."_s);
    }
    if (!after.returnsTable.isEmpty())
        return invalid(u"A MySQL function returns one value, not a table."_s);
    static const QStringList accesses{QString(), u"CONTAINS SQL"_s, u"NO SQL"_s,
                                      u"READS SQL DATA"_s, u"MODIFIES SQL DATA"_s};
    if (!accesses.contains(after.dataAccess))
        return invalid(u"Unknown data access \"%1\"."_s.arg(after.dataAccess));
    static const QStringList securities{QString(), u"DEFINER"_s, u"INVOKER"_s};
    if (!securities.contains(after.sqlSecurity))
        return invalid(u"Unknown SQL security \"%1\"."_s.arg(after.sqlSecurity));
    DdlPlan plan;
    if (change.creates()) {
        plan.steps << step(createRoutine(*this, after));
        return plan;
    }
    // Only what ALTER FUNCTION / PROCEDURE takes changed: alter it in place.
    RoutineDef altered = before;
    altered.comment = after.comment;
    altered.dataAccess = after.dataAccess;
    altered.sqlSecurity = after.sqlSecurity;
    if (altered == after) {
        if (after != before)
            plan.steps << step(u"ALTER %1 %2.%3 %4"_s.arg(
                function ? u"FUNCTION"_s : u"PROCEDURE"_s, quoteIdentifier(before.schema),
                quoteIdentifier(before.name), characteristics(*this, after, false)));
        return plan;
    }
    const QString noun = function ? u"function"_s : u"procedure"_s;
    plan.steps << DdlStep{.sql = u"DROP %1 %2.%3"_s.arg(function ? u"FUNCTION"_s : u"PROCEDURE"_s,
                                                        quoteIdentifier(before.schema),
                                                        quoteIdentifier(before.name)),
                          .destructive = true,
                          .note = u"Drops %1 %2 and creates it again (MySQL can't replace one): "
                                  "what was granted on it is lost, and if the new one fails the "
                                  "old one is gone"_s.arg(noun, before.name),
                          .failIfRows = false};
    plan.steps << step(createRoutine(*this, after));
    return plan;
}

namespace {

// A trigger's or event's statement, without the ';' that would end CREATE early.
QString bodyText(const QString &body)
{
    QString out = body.trimmed();
    while (out.endsWith(u';'))
        out = out.chopped(1).trimmed();
    return out;
}

QString createTrigger(const MySqlDialect &dialect, const TriggerDef &t)
{
    QString sql = u"CREATE"_s;
    if (!t.definer.isEmpty())
        sql += u" DEFINER = "_s + definerClause(dialect, t.definer);
    sql += u" TRIGGER %1.%2 %3 %4 ON %1.%5 FOR EACH ROW"_s.arg(
        dialect.quoteIdentifier(t.schema), dialect.quoteIdentifier(t.name), t.timing,
        t.events.first(), dialect.quoteIdentifier(t.table));
    if (!t.order.isEmpty())
        sql += u' ' + t.order + u' ' + dialect.quoteIdentifier(t.orderTrigger.trimmed());
    return sql + u'\n' + bodyText(t.body);
}

// A time as the server shows it ("2027-01-01 00:00:00") is quoted; anything else is an
// expression, written as it is.
QString eventTime(const MySqlDialect &dialect, const QString &time)
{
    static const QRegularExpression timestamp(
        u"^\\d{4}-\\d{2}-\\d{2}( \\d{2}:\\d{2}(:\\d{2}(\\.\\d+)?)?)?$"_s);
    const QString t = time.trimmed();
    return timestamp.match(t).hasMatch() ? dialect.quoteLiteral(Value::text(t)) : t;
}

QString eventSchedule(const MySqlDialect &dialect, const EventDef &e)
{
    if (!e.at.trimmed().isEmpty())
        return u"ON SCHEDULE AT "_s + eventTime(dialect, e.at);
    // A number as it is; "1:30" (HOUR_MINUTE…) quoted.
    static const QRegularExpression number(u"^\\d+(\\.\\d+)?$"_s);
    const QString interval = e.interval.trimmed();
    QString sql = u"ON SCHEDULE EVERY %1 %2"_s.arg(
        number.match(interval).hasMatch() || interval.startsWith(u'\'')
            ? interval
            : dialect.quoteLiteral(Value::text(interval)),
        e.unit);
    if (!e.starts.trimmed().isEmpty())
        sql += u" STARTS "_s + eventTime(dialect, e.starts);
    if (!e.ends.trimmed().isEmpty())
        sql += u" ENDS "_s + eventTime(dialect, e.ends);
    return sql;
}

QString eventStatus(const EventDef &e)
{
    return e.status == u"DISABLED" ? u"DISABLE"_s
        : e.status == u"REPLICA"   ? u"DISABLE ON SLAVE"_s
                                   : u"ENABLE"_s;
}

QString eventCompletion(const EventDef &e)
{
    return e.preserve ? u"ON COMPLETION PRESERVE"_s : u"ON COMPLETION NOT PRESERVE"_s;
}

} // namespace

Result<DdlPlan> MySqlDialect::triggerChanges(const TriggerChange &change) const
{
    if (Result<void> ok = checkTriggerChange(change, objectEditFeatures()); !ok)
        return fail(ok.error());
    const TriggerDef &before = change.before;
    const TriggerDef &after = change.after;
    if (!after.comment.isEmpty())
        return fail(DbError::Category::Unsupported, u"MySQL triggers have no comments."_s);
    DdlPlan plan;
    if (!change.creates() && after == before)
        return plan;
    if (!change.creates()) {
        // No ALTER TRIGGER and no rename: drop it and create it again.
        plan.steps << DdlStep{.sql = u"DROP TRIGGER %1.%2"_s.arg(quoteIdentifier(before.schema),
                                                                 quoteIdentifier(before.name)),
                              .destructive = true,
                              .note = u"Drops trigger %1 and creates it again (MySQL can't "
                                      "change one): if the new one fails, the old one is "
                                      "gone"_s.arg(before.name),
                              .failIfRows = false};
    }
    plan.steps << step(createTrigger(*this, after));
    return plan;
}

Result<DdlPlan> MySqlDialect::eventChanges(const EventChange &change) const
{
    if (Result<void> ok = checkEventChange(change); !ok)
        return fail(ok.error());
    const EventDef &before = change.before;
    const EventDef &after = change.after;
    const QString name = quoteIdentifier(after.schema) + u'.' + quoteIdentifier(after.name);
    DdlPlan plan;
    if (change.creates()) {
        QString sql = u"CREATE"_s;
        if (!after.definer.isEmpty())
            sql += u" DEFINER = "_s + definerClause(*this, after.definer);
        sql += u" EVENT "_s + name + u'\n' + eventSchedule(*this, after) + u'\n'
            + eventCompletion(after) + u'\n' + eventStatus(after);
        if (!after.comment.isEmpty())
            sql += u"\nCOMMENT "_s + quoteLiteral(Value::text(after.comment));
        plan.steps << step(sql + u"\nDO "_s + bodyText(after.body));
        return plan;
    }
    // ALTER EVENT takes every change, the name's too: only what changed.
    QStringList clauses;
    if (after.at != before.at || after.interval != before.interval || after.unit != before.unit
        || after.starts != before.starts || after.ends != before.ends)
        clauses << eventSchedule(*this, after);
    if (after.preserve != before.preserve)
        clauses << eventCompletion(after);
    if (after.name != before.name)
        clauses << u"RENAME TO "_s + name;
    if (after.status != before.status)
        clauses << eventStatus(after);
    if (after.comment != before.comment)
        clauses << u"COMMENT "_s + quoteLiteral(Value::text(after.comment));
    if (bodyText(after.body) != bodyText(before.body))
        clauses << u"DO "_s + bodyText(after.body);
    const bool definer = after.definer != before.definer && !after.definer.isEmpty();
    if (clauses.isEmpty() && !definer)
        return plan;
    QString sql = u"ALTER"_s;
    if (definer)
        sql += u" DEFINER = "_s + definerClause(*this, after.definer);
    sql += u" EVENT "_s + quoteIdentifier(before.schema) + u'.' + quoteIdentifier(before.name);
    if (!clauses.isEmpty())
        sql += u'\n' + clauses.join(u'\n');
    plan.steps << step(sql);
    return plan;
}

Result<DdlPlan> MySqlDialect::sequenceChanges(const SequenceChange &change) const
{
    if (Result<void> ok = checkSequenceChange(change); !ok)
        return fail(ok.error());
    const SequenceDef &before = change.before;
    const SequenceDef &after = change.after;
    if (!after.dataType.trimmed().isEmpty() && after.dataType != before.dataType)
        return fail(DbError::Category::Unsupported,
                    u"A sequence's data type isn't changed on this engine."_s);
    if (!after.ownedByTable.trimmed().isEmpty() || !after.ownedByColumn.trimmed().isEmpty())
        return fail(DbError::Category::Unsupported,
                    u"Sequences belong to no column on this engine."_s);
    const QString name = quoteIdentifier(after.schema) + u'.' + quoteIdentifier(after.name);
    const QString comment = u"COMMENT = "_s + quoteLiteral(Value::text(after.comment));
    const QStringList options = sequenceOptions(change, u"NOCYCLE"_s);
    DdlPlan plan;
    if (change.creates()) {
        QString sql = u"CREATE SEQUENCE "_s + name;
        if (!options.isEmpty())
            sql += u'\n' + options.join(u'\n');
        if (!after.comment.isEmpty())
            sql += u'\n' + comment;
        plan.steps << step(sql);
        return plan;
    }
    // Each statement commits: the options, the name (RENAME TABLE: ALTER SEQUENCE has no
    // RENAME), then the comment, a table option.
    const QString old = quoteIdentifier(before.schema) + u'.' + quoteIdentifier(before.name);
    if (!options.isEmpty())
        plan.steps << step(u"ALTER SEQUENCE "_s + old + u'\n' + options.join(u'\n'));
    if (after.name != before.name)
        plan.steps << step(u"RENAME TABLE %1 TO %2"_s.arg(old, name));
    if (after.comment != before.comment)
        plan.steps << step(u"ALTER TABLE %1 %2"_s.arg(name, comment));
    return plan;
}

namespace {

// An account as GRANT and ALTER USER take it: 'name'@'host', or 'name' for one without a host
// (MariaDB's roles). `account` as the tree names it (name@host).
QString accountSql(const MySqlDialect &dialect, const QString &account, bool hosted)
{
    const auto [name, host] = hosted ? splitAccountName(account) : std::pair{account, QString()};
    QString sql = dialect.quoteLiteral(Value::text(name));
    if (hosted)
        sql += u'@' + dialect.quoteLiteral(Value::text(host));
    return sql;
}

// IDENTIFIED … for a new password and / or plugin; `password` is what the statement carries
// (the real one, or the mask for its display text).
QString identified(const MySqlDialect &dialect, const RoleDef &after, bool pluginChanged,
                   const QString &password, bool via)
{
    const QString plugin = after.authPlugin;
    const QString pw = dialect.quoteLiteral(Value::text(password));
    if (plugin.isEmpty() || !pluginChanged)
        return password.isEmpty() && !pluginChanged ? QString() : u"IDENTIFIED BY "_s + pw;
    if (via)
        return password.isEmpty() ? u"IDENTIFIED VIA "_s + plugin
                                  : u"IDENTIFIED VIA %1 USING PASSWORD(%2)"_s.arg(plugin, pw);
    return password.isEmpty() ? u"IDENTIFIED WITH "_s + plugin
                              : u"IDENTIFIED WITH %1 BY %2"_s.arg(plugin, pw);
}

QString passwordLifetime(int days)
{
    if (days < 0)
        return u"PASSWORD EXPIRE DEFAULT"_s;
    if (days == 0)
        return u"PASSWORD EXPIRE NEVER"_s;
    return u"PASSWORD EXPIRE INTERVAL %1 DAY"_s.arg(days);
}

QStringList sorted(QStringList list)
{
    list.sort();
    return list;
}

// What GRANT and REVOKE name an object by (decision 269): *.*, `db`.*, `db`.`t`, FUNCTION
// `db`.`f`, PROCEDURE `db`.`p`.
QString privilegeTarget(const MySqlDialect &dialect, const PrivilegeObject &o)
{
    if (o.kind == kind::Global)
        return u"*.*"_s;
    if (o.kind == kind::Database)
        return dialect.quoteIdentifier(o.name) + u".*"_s;
    QString qualified = dialect.quoteIdentifier(o.schema) + u'.' + dialect.quoteIdentifier(o.name);
    if (o.kind == kind::Function)
        return u"FUNCTION "_s + qualified;
    if (o.kind == kind::Procedure)
        return u"PROCEDURE "_s + qualified;
    return qualified;
}

Result<void> checkPrivileges(const RoleDef &role)
{
    for (const PrivilegeGrant &g : role.privileges) {
        const PrivilegeObject &o = g.object;
        if (o.kind != kind::Global && o.kind != kind::Database && o.kind != kind::Table
            && o.kind != kind::View && o.kind != kind::Function && o.kind != kind::Procedure)
            return fail(DbError::Category::Other,
                        u"Privileges on a %1 aren't granted here."_s.arg(o.kind));
        const bool named = o.kind != kind::Global;
        const bool inDatabase = named && o.kind != kind::Database;
        if ((named && o.name.isEmpty()) || (inDatabase && o.schema.isEmpty()))
            return fail(DbError::Category::Other, u"A privilege needs its object."_s);
        if (g.privilege.trimmed().isEmpty())
            return fail(DbError::Category::Other, u"A privilege needs its name."_s);
        if (g.grantOption)
            return fail(DbError::Category::Other,
                        u"MySQL and MariaDB give the grant option per object: GRANT OPTION."_s);
    }
    if (!role.defaultPrivileges.isEmpty())
        return fail(DbError::Category::Other, u"MySQL and MariaDB have no default privileges."_s);
    return {};
}

// REVOKE what went, then GRANT what came, per object (GRANT OPTION one privilege among the
// others), in the order the privileges come.
void privilegeChanges(const MySqlDialect &dialect, const QList<PrivilegeGrant> &was,
                      const QList<PrivilegeGrant> &now, const QString &account,
                      QList<DdlStep> &steps)
{
    QList<PrivilegeObject> objects;
    for (const QList<PrivilegeGrant> *list : {&was, &now}) {
        for (const PrivilegeGrant &g : *list) {
            if (!objects.contains(g.object))
                objects << g.object;
        }
    }
    const auto has = [](const QList<PrivilegeGrant> &list, const PrivilegeObject &o,
                        const QString &privilege) {
        return std::ranges::any_of(list, [&](const PrivilegeGrant &g) {
            return g.object == o && g.privilege == privilege;
        });
    };
    QList<DdlStep> revokes;
    QList<DdlStep> grants;
    for (const PrivilegeObject &o : std::as_const(objects)) {
        QStringList taken;
        QStringList given;
        for (const PrivilegeGrant &g : was) {
            if (g.object == o && !has(now, o, g.privilege) && !taken.contains(g.privilege))
                taken << g.privilege;
        }
        for (const PrivilegeGrant &g : now) {
            if (g.object == o && !has(was, o, g.privilege) && !given.contains(g.privilege))
                given << g.privilege;
        }
        const QString target = privilegeTarget(dialect, o);
        if (!taken.isEmpty())
            revokes << step(u"REVOKE %1 ON %2 FROM %3"_s.arg(taken.join(u", "_s), target, account));
        if (!given.isEmpty())
            grants << step(u"GRANT %1 ON %2 TO %3"_s.arg(given.join(u", "_s), target, account));
    }
    steps << revokes << grants;
}

} // namespace

Result<DdlPlan> MySqlDialect::roleChanges(const RoleChange &change) const
{
    if (Result<void> ok = checkRoleChange(change); !ok)
        return fail(ok.error());
    if (Result<void> ok = checkPrivileges(change.after); !ok)
        return fail(ok.error());
    const AccountFeatures &f = change.features;
    const bool user = change.user;
    const bool hosted = user ? f.hosts : f.roleHosts;
    const RoleDef &after = change.after;
    // What a new account has without saying.
    const RoleDef before = change.creates() ? RoleDef{} : change.before;
    const QString self = accountSql(*this, accountName(after), hosted);
    const QString what = user ? u"USER"_s : u"ROLE"_s;
    DdlPlan plan;
    plan.transactional = false;
    if (!change.creates() && accountName(after) != accountName(change.before)) {
        if (!user) // MySQL 8.4: "Renaming of a role identifier is forbidden"
            return fail(DbError::Category::Unsupported,
                        u"MySQL and MariaDB can't rename a role."_s);
        plan.steps << step(u"RENAME USER %1 TO %2"_s.arg(
            accountSql(*this, accountName(change.before), hosted), self));
    }

    // One CREATE / ALTER with the clauses that changed: identification, limits, lock, the
    // password's lifetime and the comment, in the order both servers take them.
    QStringList clauses;
    QStringList shown;
    if (user) {
        const bool pluginChanged = after.authPlugin != before.authPlugin;
        const QString real = identified(*this, after, pluginChanged, after.password, f.pluginVia);
        if (!real.isEmpty()) {
            clauses << real;
            shown << identified(*this, after, pluginChanged,
                                after.password.isEmpty() ? QString() : maskedPassword.toString(),
                                f.pluginVia);
        }
        QStringList limits;
        const auto limit = [&limits](int now, int was, const QString &keyword) {
            if (now != was)
                limits << u"%1 %2"_s.arg(keyword).arg(now);
        };
        limit(after.maxQueries, before.maxQueries, u"MAX_QUERIES_PER_HOUR"_s);
        limit(after.maxUpdates, before.maxUpdates, u"MAX_UPDATES_PER_HOUR"_s);
        limit(after.maxConnections, before.maxConnections, u"MAX_CONNECTIONS_PER_HOUR"_s);
        limit(after.maxUserConnections, before.maxUserConnections, u"MAX_USER_CONNECTIONS"_s);
        QStringList rest;
        if (!limits.isEmpty())
            rest << u"WITH "_s + limits.join(u' ');
        if (after.locked != before.locked)
            rest << (after.locked ? u"ACCOUNT LOCK"_s : u"ACCOUNT UNLOCK"_s);
        if (after.passwordLifetime != before.passwordLifetime)
            rest << passwordLifetime(after.passwordLifetime);
        clauses << rest;
        shown << rest;
    }
    if (after.comment != before.comment && f.comments) {
        const QString comment = u"COMMENT "_s + quoteLiteral(Value::text(after.comment));
        if (user || !change.creates()) {
            clauses << comment;
            shown << comment;
        }
    }
    if (change.creates()) {
        const QString head = u"CREATE %1 %2"_s.arg(what, self);
        DdlStep create = step(clauses.isEmpty() || !user ? head : head + u' ' + clauses.join(u' '));
        if (user && !after.password.isEmpty())
            create.display = head + u' ' + shown.join(u' ');
        plan.steps << create;
        if (!user && after.comment != before.comment && f.comments)
            plan.steps << step(
                u"ALTER USER %1 COMMENT %2"_s.arg(self, quoteLiteral(Value::text(after.comment))));
    } else if (!clauses.isEmpty()) {
        const QString head = u"ALTER USER "_s + self;
        DdlStep alter = step(head + u' ' + clauses.join(u' '));
        if (!after.password.isEmpty())
            alter.display = head + u' ' + shown.join(u' ');
        plan.steps << alter;
    }
    // A new password ends an expiry, so it is asked for again after it.
    if (user && after.passwordExpired && (!before.passwordExpired || !after.password.isEmpty()))
        plan.steps << step(u"ALTER USER %1 PASSWORD EXPIRE"_s.arg(self));

    // Roles: what goes first, then what comes. Of `granted` (a role) to `member`. MySQL has no
    // REVOKE ADMIN OPTION FOR: the role is revoked and granted again without it.
    QList<DdlStep> revokes;
    QList<DdlStep> grants;
    bool regranted = false; // MySQL forgets a revoked role's default: set them again
    const auto membership
        = [&](const QString &granted, const QString &member, bool memberHosted,
              const std::optional<RoleMembership> &was, const std::optional<RoleMembership> &now) {
              const QString role = accountSql(*this, granted, f.roleHosts);
              const QString who = accountSql(*this, member, memberHosted);
              const QString grant = u"GRANT %1 TO %2"_s.arg(role, who);
              if (was && !now) {
                  revokes << step(u"REVOKE %1 FROM %2"_s.arg(role, who));
              } else if (was && now && was->admin && !now->admin) {
                  if (f.revokeAdmin) { // MariaDB
                      revokes << step(u"REVOKE ADMIN OPTION FOR %1 FROM %2"_s.arg(role, who));
                  } else {
                      revokes << step(u"REVOKE %1 FROM %2"_s.arg(role, who));
                      grants << step(grant);
                      regranted = true;
                  }
              } else if (now && (!was || (now->admin && !was->admin))) {
                  grants << step(grant + (now->admin ? u" WITH ADMIN OPTION"_s : QString()));
              }
          };
    const auto find = [](const QList<RoleMembership> &list,
                         const QString &role) -> std::optional<RoleMembership> {
        const auto it = std::ranges::find(list, role, &RoleMembership::role);
        return it == list.end() ? std::nullopt : std::optional<RoleMembership>(*it);
    };
    const auto names = [](const QList<RoleMembership> &was, const QList<RoleMembership> &now) {
        QStringList roles;
        for (const QList<RoleMembership> *list : {&was, &now}) {
            for (const RoleMembership &m : *list) {
                if (!roles.contains(m.role))
                    roles << m.role;
            }
        }
        return roles;
    };
    const QString me = accountName(after);
    for (const QString &role : names(before.memberOf, after.memberOf))
        membership(role, me, hosted, find(before.memberOf, role), find(after.memberOf, role));
    // A role's members: users (name@host) or, on MariaDB, roles (a name).
    for (const QString &member : names(before.members, after.members))
        membership(me, member, f.hosts && member.contains(u'@'), find(before.members, member),
                   find(after.members, member));
    plan.steps << revokes << grants;

    if (user && f.defaultRoles
        && (sorted(after.defaultRoles) != sorted(before.defaultRoles)
            || (regranted && !after.defaultRoles.isEmpty()))) {
        QStringList roles;
        for (const QString &role : after.defaultRoles)
            roles << accountSql(*this, role, f.roleHosts);
        plan.steps << step(
            u"SET DEFAULT ROLE %1 %2 %3"_s.arg(roles.isEmpty() ? u"NONE"_s : roles.join(u", "_s),
                                               f.singleDefaultRole ? u"FOR"_s : u"TO"_s, self));
    }
    privilegeChanges(*this, before.privileges, after.privileges, self, plan.steps);
    return plan;
}

Result<DdlPlan> MySqlDialect::dropRole(const RoleDef &role, bool user,
                                       const AccountFeatures &features, const QString &reassignTo,
                                       bool dropOwned) const
{
    if (role.name.isEmpty())
        return fail(DbError::Category::Other, u"Nothing to drop."_s);
    if (!reassignTo.isEmpty() || dropOwned)
        return fail(DbError::Category::Unsupported,
                    u"MySQL accounts own nothing to give away or drop."_s);
    const QString name = accountName(role);
    const QString what = user ? u"USER"_s : u"ROLE"_s;
    DdlPlan plan;
    plan.transactional = false;
    plan.steps << DdlStep{
        .sql = u"DROP %1 %2"_s.arg(
            what, accountSql(*this, name, user ? features.hosts : features.roleHosts)),
        .destructive = true,
        .note = u"Drops %1 %2"_s.arg(user ? u"user"_s : u"role"_s, name),
        .failIfRows = false,
        .display = {}};
    return plan;
}

QStringList MySqlDialect::completionKeywords(QStringView where) const
{
    namespace c = completion;
    if (where == c::Start)
        return {u"SHOW TABLES"_s,  u"SHOW DATABASES"_s,    u"DESCRIBE"_s,      u"USE"_s,
                u"REPLACE INTO"_s, u"START TRANSACTION"_s, u"TRUNCATE TABLE"_s};
    if (where == c::Condition)
        return {u"REGEXP"_s};
    if (where == c::Values)
        return {u"ON DUPLICATE KEY UPDATE"_s};
    return {};
}

QList<CompletionFunction> MySqlDialect::completionFunctions() const
{
    static const QList<CompletionFunction> functions
        = loadCompletionFunctions(u":/owlsql/drivers/mysql/functions.json"_s);
    return functions;
}

QString MySqlDialect::findTextCondition(QStringView column, ValueKind kind, const QString &text,
                                        TextMatch match, bool matchCase) const
{
    (void)kind;
    const QString c = u"CONVERT(%1 USING utf8mb4) COLLATE %2"_s.arg(
        quoteIdentifier(column), matchCase ? u"utf8mb4_bin"_s : u"utf8mb4_general_ci"_s);
    if (match == TextMatch::Exact)
        return u"%1 = %2"_s.arg(c, quoteLiteral(Value::text(text)));
    const QString pattern
        = (match == TextMatch::Contains ? u"%"_s : QString()) + escapeLike(text) + u"%"_s;
    return u"%1 LIKE %2 ESCAPE '!'"_s.arg(c, quoteLiteral(Value::text(pattern)));
}

} // namespace owl::mysql
