// SPDX-License-Identifier: GPL-3.0-or-later
#include "resultediting.h"

#include <algorithm>

using namespace Qt::StringLiterals;

namespace owl::app {

QStringList ResultEditing::rowKeyOf(const TableDef &table)
{
    if (!table.primaryKey.isEmpty())
        return table.primaryKey;
    const auto usable = [&table](const QStringList &columns) {
        return !columns.isEmpty() && std::ranges::all_of(columns, [&](const QString &c) {
            const ColumnDef *col = table.column(c);
            return col && !col->nullable;
        });
    };
    for (const ConstraintDef &u : table.uniques) {
        if (usable(u.columns))
            return u.columns;
    }
    for (const IndexDef &i : table.indexes) {
        if (i.unique && i.predicate.isEmpty() && usable(i.columns))
            return i.columns;
    }
    return {};
}

ResultModel::EditColumn ResultEditing::editColumnOf(const ColumnDef &column)
{
    return {.readOnly = !column.generatedExpr.isEmpty(),
            .noCopy = column.autoIncrement,
            .notNull = !column.nullable,
            .choices = column.enumValues,
            .multiple = column.isSet,
            .lookup = false};
}

ResultEditing::Plan ResultEditing::plan(const QList<ColumnInfo> &columns,
                                        const QList<BaseTable> &tables)
{
    Plan out;
    struct Found
    {
        QHash<QString, int> first; // table column → its first result column
        QList<int> sources; // result columns of the table, first occurrences only
    };
    QList<Found> found(tables.size());
    const auto label = [](const BaseTable &t) {
        return t.schema.isEmpty() ? t.name : t.schema + u'.' + t.name;
    };
    for (int src = 0; src < columns.size(); ++src) {
        const ColumnInfo &c = columns.at(src);
        const auto t = std::ranges::find_if(tables, [&c](const BaseTable &b) {
            return !c.table.isEmpty() && b.name == c.table && b.schema == c.schema;
        });
        if (t == tables.cend()) {
            out.lockReasons.insert(
                src, tr("Not a column of a table: an expression, an aggregate or a constant."));
            continue;
        }
        const qsizetype ti = std::distance(tables.cbegin(), t);
        const std::optional<TableDef> &def = t->def;
        if (!def) {
            out.lockReasons.insert(src,
                                   tr("The definition of %1 could not be read.").arg(label(*t)));
            continue;
        }
        if (def->kind != kind::Table) {
            out.lockReasons.insert(src, tr("%1 is a view.").arg(label(*t)));
            continue;
        }
        const QString name = c.tableColumn.isEmpty() ? c.name : c.tableColumn;
        Found &f = found[ti];
        if (f.first.contains(name)) {
            out.lockReasons.insert(src,
                                   tr("%1.%2 is shown in an earlier column.").arg(label(*t), name));
            continue;
        }
        f.first.insert(name, src);
        f.sources << src;
    }
    for (qsizetype ti = 0; ti < tables.size(); ++ti) {
        const BaseTable &t = tables.at(ti);
        const Found &f = found.at(ti);
        const std::optional<TableDef> &tableDef = t.def;
        if (f.sources.isEmpty() || !tableDef)
            continue;
        const QStringList key = rowKeyOf(*tableDef);
        QList<int> keySources;
        for (const QString &k : key) {
            if (const auto it = f.first.constFind(k); it != f.first.cend())
                keySources << it.value();
        }
        QString reason;
        if (key.isEmpty())
            reason = tr("%1 has no primary or unique key: its rows can't be identified safely.")
                         .arg(label(t));
        else if (keySources.size() != key.size())
            reason = tr("The result lacks the key of %1 (%2).").arg(label(t), key.join(u", "_s));
        if (!reason.isEmpty()) {
            for (const int src : f.sources)
                out.lockReasons.insert(src, reason);
            continue;
        }
        ResultModel::EditTable table{.path = t.path, .key = keySources, .columns = {}};
        for (const int src : f.sources) {
            const ColumnInfo &c = columns.at(src);
            const QString name = c.tableColumn.isEmpty() ? c.name : c.tableColumn;
            const ColumnDef *def = tableDef->column(name);
            if (!def) {
                out.lockReasons.insert(src, tr("%1 has no column %2.").arg(label(t), name));
                continue;
            }
            ResultModel::EditColumn edit = editColumnOf(*def);
            if (edit.readOnly)
                out.lockReasons.insert(src, tr("A generated column."));
            if (keySources.contains(src))
                edit.noCopy = true;
            out.columns.insert(src, edit);
            table.columns.insert(src, name);
        }
        out.tables << table;
    }
    return out;
}

ResultEditing::Outcome ResultEditing::run(IConnection *connection, const QStringList &statements,
                                          const QList<bool> &mustMatch, const QString &beginSql,
                                          const ExecOptions &options)
{
    Outcome out;
    const auto exec = [&](const QString &sql, StatementOrigin origin,
                          qint64 *affected) -> std::optional<DbError> {
        Result<std::unique_ptr<IResultCursor>> r
            = connection->execute({.sql = sql, .params = {}, .origin = origin}, options);
        if (!r)
            return r.error();
        if (affected)
            *affected = (*r)->affectedRows();
        (*r)->close();
        return std::nullopt;
    };
    if (!connection) {
        out.error = tr("Not connected");
        return out;
    }
    // Auto-commit: our own transaction. Manual mode: the changes open the user's transaction
    // and stay in it, uncommitted (rolled back whole when they fail). Inside a transaction the
    // user already has: a savepoint, so a failure undoes only these statements.
    const bool idle = connection->txState() == TxState::Idle;
    const bool own = idle && connection->isAutocommit();
    const bool savepoint = !idle;
    const QString savepointName = u"owl_apply"_s;
    const auto begin = [&]() -> std::optional<DbError> {
        if (idle)
            return exec(beginSql, StatementOrigin::Internal, nullptr);
        return exec(u"SAVEPOINT "_s + savepointName, StatementOrigin::Internal, nullptr);
    };
    if (const auto e = begin()) {
        out.error = e->message;
        return out;
    }
    for (int i = 0; out.error.isEmpty() && i < statements.size(); ++i) {
        qint64 affected = -1;
        if (const auto e = exec(statements.at(i), StatementOrigin::User, &affected)) {
            out.failed = i;
            out.error = e->message;
        } else if (mustMatch.value(i) && affected == 0) {
            out.failed = i;
            out.error = tr("No row matched: it was changed or deleted since it was loaded.");
        }
    }
    if (!out.error.isEmpty()) {
        if (savepoint) {
            exec(u"ROLLBACK TO SAVEPOINT "_s + savepointName, StatementOrigin::Internal, nullptr);
            exec(u"RELEASE SAVEPOINT "_s + savepointName, StatementOrigin::Internal, nullptr);
        } else {
            exec(u"ROLLBACK"_s, StatementOrigin::Internal, nullptr);
        }
    } else if (savepoint) {
        if (const auto e
            = exec(u"RELEASE SAVEPOINT "_s + savepointName, StatementOrigin::Internal, nullptr))
            out.error = e->message;
    } else if (own) {
        if (const auto e = exec(u"COMMIT"_s, StatementOrigin::Internal, nullptr))
            out.error = e->message;
    }
    return out;
}

} // namespace owl::app
