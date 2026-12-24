// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "owl/core/dialect.h"

namespace owl::sqlite {

// SQLite SQL: "x", `x` and [x] identifiers; ?, ?NNN, :name, @name, $name placeholders;
// CREATE TRIGGER bodies (BEGIN … END) contain semicolons.
class SqliteDialect : public SqlDialect
{
public:
    SqliteDialect();

    // Structure editing (decision 215): native ADD / RENAME / DROP COLUMN, CREATE / DROP INDEX and
    // RENAME TO where they are enough; anything else rebuilds the table (create, copy, drop,
    // rename, recreate indexes and triggers, foreign_key_check) in one transaction with foreign
    // keys off. No comments: SQLite has none.
    TableEditFeatures tableEditFeatures() const override;
    Result<DdlPlan> tableChanges(const TableChange &change) const override;
    // Views (decision 254): no OR REPLACE and no ALTER VIEW, so every change drops the view and
    // creates it again in one transaction, then its INSTEAD OF triggers (dropped with it) — when
    // the view is renamed they name the old one, so they are lost, a destructive step.
    ObjectEditFeatures objectEditFeatures() const override;
    Result<DdlPlan> viewChanges(const ViewChange &change) const override;
    // Triggers (decision 259): no ALTER TRIGGER, so every change drops the trigger and creates
    // it again, in one transaction.
    Result<DdlPlan> triggerChanges(const TriggerChange &change) const override;
    QStringList completionKeywords(QStringView where) const override;
    QList<CompletionFunction> completionFunctions() const override;
    // LIKE ignores case (ASCII letters only); matching case uses instr() / substr() instead,
    // and an exact match of other kinds than text compares CAST(… AS TEXT).
    QString findTextCondition(QStringView column, ValueKind kind, const QString &text,
                              TextMatch match, bool matchCase) const override;

protected:
    // Not VACUUM, ATTACH or DETACH (SQLite refuses them inside a transaction).
    bool allowedInTransaction(const QList<QStringView> &leadingWords) const override;
};

} // namespace owl::sqlite
