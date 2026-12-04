// SPDX-License-Identifier: GPL-3.0-or-later
#include "pgdialect.h"

#include <algorithm>
#include <cmath>

using namespace Qt::StringLiterals;

namespace owl::postgres {

namespace {

SqlLexerOptions pgOptions()
{
    SqlLexerOptions o;
    o.dollarQuotes = true;
    o.nestedBlockComments = true;
    o.questionPlaceholders = false; // jsonb ?, ?| and ?& operators
    o.dollarNumberPlaceholders = true;
    o.namedPlaceholders = false; // ::casts and arr[1:2] slices
    return o;
}

bool isWord(QStringView sql, const SqlToken &t, QLatin1StringView word)
{
    return t.type == SqlToken::Type::Word && t.text(sql).compare(word, Qt::CaseInsensitive) == 0;
}

} // namespace

PgDialect::PgDialect()
    : SqlDialect(pgOptions())
{ }

QString PgDialect::quoteLiteral(const Value &value) const
{
    if (value.kind() == ValueKind::Double) {
        const double d = value.toDouble();
        if (std::isnan(d))
            return QStringLiteral("'NaN'::float8");
        if (std::isinf(d))
            return d > 0 ? QStringLiteral("'Infinity'::float8")
                         : QStringLiteral("'-Infinity'::float8");
    }
    return SqlDialect::quoteLiteral(value);
}

StatementClass PgDialect::classify(QStringView statement) const
{
    const StatementClass base = SqlDialect::classify(statement);
    if (base != StatementClass::Read)
        return base;
    // SELECT … INTO new_table (also inside WITH … SELECT) creates a table.
    const QList<SqlToken> tokens = tokenize(statement);
    int depth = 0;
    bool selectSeen = false;
    for (const SqlToken &t : tokens) {
        if (t.type == SqlToken::Type::OpenParen)
            ++depth;
        else if (t.type == SqlToken::Type::CloseParen)
            depth = qMax(0, depth - 1);
        else if (depth == 0 && isWord(statement, t, QLatin1StringView("SELECT")))
            selectSeen = true;
        else if (depth == 0 && selectSeen && isWord(statement, t, QLatin1StringView("INTO")))
            return StatementClass::Ddl;
    }
    return base;
}

bool PgDialect::allowedInTransaction(const QList<QStringView> &leadingWords) const
{
    const auto word = [&leadingWords](qsizetype i, QLatin1StringView w) {
        return i < leadingWords.size() && leadingWords.at(i).compare(w, Qt::CaseInsensitive) == 0;
    };
    const bool concurrently = std::ranges::any_of(leadingWords, [](QStringView w) {
        return w.compare(QLatin1StringView("CONCURRENTLY"), Qt::CaseInsensitive) == 0;
    });
    if (word(0, QLatin1StringView("VACUUM")) || concurrently)
        return false;
    if ((word(0, QLatin1StringView("CREATE")) || word(0, QLatin1StringView("DROP")))
        && (word(1, QLatin1StringView("DATABASE")) || word(1, QLatin1StringView("TABLESPACE"))))
        return false;
    if (word(0, QLatin1StringView("ALTER")) && word(1, QLatin1StringView("SYSTEM")))
        return false;
    if (word(0, QLatin1StringView("REINDEX"))
        && (word(1, QLatin1StringView("DATABASE")) || word(1, QLatin1StringView("SYSTEM"))))
        return false;
    return !(word(0, QLatin1StringView("DISCARD")) && word(1, QLatin1StringView("ALL")));
}

bool PgDialect::opensCompoundBody(const QList<QStringView> &leadingWords) const
{
    Q_UNUSED(leadingWords)
    return false; // PostgreSQL triggers call functions; BEGIN ATOMIC is handled by SqlDialect
}

QString PgDialect::quoteBytes(const QByteArray &bytes) const
{
    return QStringLiteral("'\\x") + QString::fromLatin1(bytes.toHex()) + QStringLiteral("'::bytea");
}

bool PgDialect::qualifiesWith(QStringView kind) const
{
    return kind == kind::Schema;
}

TableEditFeatures PgDialect::tableEditFeatures() const
{
    return {.columns = true, .reorder = false};
}

Result<DdlPlan> PgDialect::tableChanges(const TableChange &change) const
{
    if (Result<void> ok = checkTableChange(change); !ok)
        return fail(ok.error());
    const TableDef &before = change.before;
    const TableDef &after = change.after;
    const auto unsupported = [](const QString &message) {
        return fail(DbError::Category::Unsupported, message);
    };
    if (after.schema != before.schema)
        return unsupported(QStringLiteral("Moving a table to another schema is not supported."));
    const QString table = quoteIdentifier(before.schema) + u'.' + quoteIdentifier(before.name);
    const auto alter = [&table](const QString &clause) {
        return QStringLiteral("ALTER TABLE %1 %2").arg(table, clause);
    };
    const auto text = [this](const QString &value) {
        return value.isEmpty() ? QStringLiteral("NULL") : quoteLiteral(Value::text(value));
    };

    // Order: existing columns keep theirs, new ones come after all of them.
    QStringList kept;
    bool seenNew = false;
    for (qsizetype i = 0; i < after.columns.size(); ++i) {
        const QString &origin = change.origins.at(i);
        if (origin.isEmpty()) {
            seenNew = true;
        } else {
            if (seenNew)
                return unsupported(QStringLiteral(
                    "PostgreSQL adds new columns at the end: existing columns can't follow them."));
            kept << origin;
        }
    }
    QStringList keptBefore;
    for (const ColumnDef &c : before.columns) {
        if (change.origins.contains(c.name))
            keptBefore << c.name;
    }
    if (kept != keptBefore)
        return unsupported(QStringLiteral("PostgreSQL can't change the order of columns."));

    DdlPlan plan;
    plan.transactional = true;
    const auto add = [&plan](const QString &sql) {
        plan.steps.append(DdlStep{.sql = sql, .destructive = false, .note = {}});
    };
    for (const ColumnDef &c : before.columns) {
        if (!change.origins.contains(c.name))
            plan.steps.append(
                DdlStep{.sql = alter(QStringLiteral("DROP COLUMN %1").arg(quoteIdentifier(c.name))),
                        .destructive = true,
                        .note = QStringLiteral("Deletes column “%1” and its values.").arg(c.name)});
    }
    for (qsizetype i = 0; i < after.columns.size(); ++i) {
        const QString &origin = change.origins.at(i);
        const QString &name = after.columns.at(i).name;
        if (!origin.isEmpty() && origin != name)
            add(alter(QStringLiteral("RENAME COLUMN %1 TO %2")
                          .arg(quoteIdentifier(origin), quoteIdentifier(name))));
    }
    for (qsizetype i = 0; i < after.columns.size(); ++i) {
        const QString &origin = change.origins.at(i);
        const ColumnDef &now = after.columns.at(i);
        const ColumnDef *was = origin.isEmpty() ? nullptr : before.column(origin);
        if (!was)
            continue;
        const QString column = quoteIdentifier(now.name);
        if (now.autoIncrement != was->autoIncrement || now.generatedExpr != was->generatedExpr)
            return unsupported(
                QStringLiteral("Changing whether “%1” is an identity or generated column is not "
                               "supported yet.")
                    .arg(now.name));
        if (now.collation != was->collation)
            return unsupported(
                QStringLiteral("Changing a column's collation is not supported yet."));
        if (now.type.trimmed().compare(was->type.trimmed(), Qt::CaseInsensitive) != 0)
            add(alter(QStringLiteral("ALTER COLUMN %1 TYPE %2").arg(column, now.type.trimmed())));
        if (now.defaultExpr.trimmed() != was->defaultExpr.trimmed())
            add(alter(now.defaultExpr.trimmed().isEmpty()
                          ? QStringLiteral("ALTER COLUMN %1 DROP DEFAULT").arg(column)
                          : QStringLiteral("ALTER COLUMN %1 SET DEFAULT %2")
                                .arg(column, now.defaultExpr.trimmed())));
        if (now.nullable != was->nullable)
            add(alter(QStringLiteral("ALTER COLUMN %1 %2 NOT NULL")
                          .arg(column, now.nullable ? u"DROP"_s : u"SET"_s)));
    }
    for (qsizetype i = 0; i < after.columns.size(); ++i) {
        if (!change.origins.at(i).isEmpty())
            continue;
        const ColumnDef &c = after.columns.at(i);
        QString definition = quoteIdentifier(c.name) + u' ' + c.type.trimmed();
        if (!c.collation.isEmpty())
            definition += QStringLiteral(" COLLATE %1").arg(quoteIdentifier(c.collation));
        if (!c.generatedExpr.isEmpty())
            definition += QStringLiteral(" GENERATED ALWAYS AS (%1) STORED").arg(c.generatedExpr);
        else if (c.autoIncrement)
            definition += QStringLiteral(" GENERATED BY DEFAULT AS IDENTITY");
        else if (!c.defaultExpr.trimmed().isEmpty())
            definition += QStringLiteral(" DEFAULT ") + c.defaultExpr.trimmed();
        if (!c.nullable)
            definition += QStringLiteral(" NOT NULL");
        add(alter(QStringLiteral("ADD COLUMN ") + definition));
    }
    for (qsizetype i = 0; i < after.columns.size(); ++i) {
        const ColumnDef &c = after.columns.at(i);
        const ColumnDef *was = before.column(change.origins.at(i));
        if (c.comment != (was ? was->comment : QString()))
            add(QStringLiteral("COMMENT ON COLUMN %1.%2 IS %3")
                    .arg(table, quoteIdentifier(c.name), text(c.comment)));
    }
    if (after.comment != before.comment)
        add(QStringLiteral("COMMENT ON TABLE %1 IS %2").arg(table, text(after.comment)));
    if (after.name != before.name)
        add(alter(QStringLiteral("RENAME TO %1").arg(quoteIdentifier(after.name))));
    return plan;
}

} // namespace owl::postgres
