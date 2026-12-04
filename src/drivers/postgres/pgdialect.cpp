// SPDX-License-Identifier: GPL-3.0-or-later
#include "pgdialect.h"

#include <algorithm>
#include <cmath>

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

} // namespace owl::postgres
