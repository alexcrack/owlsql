// SPDX-License-Identifier: GPL-3.0-or-later
// Helpers for driver catalogs: run an internal query to the end and read its cells as text /
// numbers / booleans, whatever kind the engine reported.
#pragma once

#include "owl/core/catalog.h"
#include "owl/core/driver.h"

namespace owl::catalog {

using Row = QList<Value>;

// Runs `sql` (StatementOrigin::Internal) and returns all rows of its first result.
Result<QList<Row>> query(IConnection &connection, const QString &sql, QList<Value> params = {});

QString text(const Value &v); // NULL → ""
qint64 integer(const Value &v); // NULL / not a number → 0
bool boolean(const Value &v); // true, 1, "t", "YES", "true"
// `text` split on `separator`, empty parts dropped ("a,b" → {a, b}).
QStringList list(const Value &v, QChar separator = u',');

// LIKE patterns for ICatalog::search(), escaped for ESCAPE '!' (portable: no backslash), spaces
// dropped: `subsequence` the characters in order anywhere ("%o%r%d%"), `prefix` at the start
// ("ord%"), `contains` together anywhere ("%ord%"). Compare them with the name lowercased: the
// patterns are lowercase.
struct SearchPatterns
{
    QString subsequence;
    QString prefix;
    QString contains;
};
SearchPatterns searchPatterns(QStringView text);
// Orders `found` as search() answers (names starting with `text`, then containing it, then
// shorter, then by name; case ignored) and keeps the first `limit`: for engines that gather
// results from several queries (SQLite's attached databases).
void rankFound(QList<FoundObject> &found, QStringView text, int limit);
// The tree group a searchable kind is listed in: kind::Table → group::Tables…
QLatin1StringView groupOf(QLatin1StringView kind);
// Orders tables as ICatalog::searchableColumns() answers: by database, schema, then name, in
// code unit order (not the locale's).
void sortSearchTables(QList<SearchTable> &tables);

} // namespace owl::catalog
