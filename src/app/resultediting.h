// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "owl/core/catalog.h"
#include "owl/core/driver.h"
#include "resultmodel.h"

#include <QCoreApplication>

#include <optional>

namespace owl::app {

// What decides which rows and cells can be changed (specs/data-grid.md §5.1) and how staged
// changes run (§5.3), shared by table browsing (TableBrowser) and query results (QueryRunner).
class ResultEditing
{
    Q_DECLARE_TR_FUNCTIONS(ResultEditing)

public:
    // The row key (decision 101): the primary key, else a unique constraint or index (without a
    // predicate) whose columns are all NOT NULL; never ctid / rowid / all columns. Empty: none.
    static QStringList rowKeyOf(const TableDef &table);
    // What the definition says about editing a column (no lookup: TableBrowser adds it).
    static ResultModel::EditColumn editColumnOf(const ColumnDef &column);

    // A table a query result's columns come from: matched by ColumnInfo::schema / table.
    struct BaseTable
    {
        QString schema;
        QString name;
        ObjectPath path;
        std::optional<TableDef> def; // none: it could not be read
    };
    struct Plan
    {
        QList<ResultModel::EditTable> tables;
        QHash<int, ResultModel::EditColumn> columns; // by result column
        QHash<int, QString> lockReasons; // by result column: why it can't be edited
    };
    // Rule 2 of §5.1: a column can be edited when it is a column of a base table (not a view)
    // whose whole row key is in the result too. Each table column counts once (the first time it
    // appears); generated columns stay read-only.
    static Plan plan(const QList<ColumnInfo> &columns, const QList<BaseTable> &tables);

    // Runs the statements in one transaction on a worker thread (decision 102): its own BEGIN /
    // COMMIT with auto-commit on; with it off they open the user's transaction and stay
    // uncommitted; inside a transaction already open, a savepoint. An UPDATE / DELETE that
    // matches no row fails (`mustMatch`). The first error rolls back what they did. `failed`:
    // the failing statement, -1 for none.
    struct Outcome
    {
        int failed = -1;
        QString error;
    };
    static Outcome run(IConnection *connection, const QStringList &statements,
                       const QList<bool> &mustMatch, const QString &beginSql,
                       const ExecOptions &options);
};

} // namespace owl::app
