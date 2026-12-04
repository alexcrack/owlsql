// SPDX-License-Identifier: GPL-3.0-or-later
#include "sqlitedialect.h"

#include <algorithm>
#include <array>

namespace owl::sqlite {

namespace {
SqlLexerOptions sqliteOptions()
{
    SqlLexerOptions o;
    o.backtickIdentifiers = true;
    o.bracketIdentifiers = true;
    o.questionPlaceholders = true;
    o.namedPlaceholders = true;
    return o;
}
} // namespace

SqliteDialect::SqliteDialect()
    : SqlDialect(sqliteOptions())
{ }

bool SqliteDialect::allowedInTransaction(const QList<QStringView> &leadingWords) const
{
    if (leadingWords.isEmpty())
        return true;
    const QStringView first = leadingWords.first();
    return std::ranges::none_of(
        std::array{QLatin1StringView("VACUUM"), QLatin1StringView("ATTACH"),
                   QLatin1StringView("DETACH")},
        [first](QLatin1StringView w) { return first.compare(w, Qt::CaseInsensitive) == 0; });
}

} // namespace owl::sqlite
