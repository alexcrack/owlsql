// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "owl/core/dialect.h"

namespace owl::mysql {

// MySQL / MariaDB SQL: `x` identifiers, "x" strings, backslash escapes, # and "-- " comments,
// ? placeholders. Scripts may change the statement delimiter with the client command
// "DELIMITER //" (as in the mysql CLI and HeidiSQL); without it, stored-program bodies
// (CREATE PROCEDURE / FUNCTION / TRIGGER / EVENT … BEGIN … END, BEGIN NOT ATOMIC) keep their
// semicolons. SELECT … INTO OUTFILE / DUMPFILE writes a file.
class MySqlDialect : public SqlDialect
{
public:
    MySqlDialect();

    QString quoteIdentifier(QStringView name) const override;
    QString quoteLiteral(const Value &value) const override;
    QList<StatementSpan> split(QStringView script) const override;
    StatementClass classify(QStringView statement) const override;
    QString beginTransactionSql() const override;
    TableEditFeatures tableEditFeatures() const override;
    // One ALTER TABLE (atomic): DROP / CHANGE / ADD COLUMN clauses in the new column order, with
    // FIRST / AFTER where a column moves, the table's COMMENT and RENAME TO. CHANGE restates the
    // whole definition (collation, AUTO_INCREMENT, ON UPDATE and comment included).
    Result<DdlPlan> tableChanges(const TableChange &change) const override;
    // Views (decision 254): RENAME TABLE for the name, CREATE OR REPLACE VIEW (with the
    // algorithm, definer and SQL security read, so they stay) for the rest; each statement
    // commits on its own. No comments, no CASCADE.
    ObjectEditFeatures objectEditFeatures() const override;
    Result<DdlPlan> viewChanges(const ViewChange &change) const override;
    // Functions and procedures (decision 257): ALTER … for the comment, data access and SQL
    // security; anything else drops and creates the routine (MySQL has no CREATE OR REPLACE
    // for routines, nor a rename): destructive, and not one transaction.
    Result<DdlPlan> routineChanges(const RoutineChange &change) const override;
    // Triggers (decision 259): no ALTER TRIGGER and no rename, so every change drops the
    // trigger and creates it again (with FOLLOWS / PRECEDES and DEFINER); destructive, as the
    // old one is gone if the new one fails. Events: CREATE EVENT, and one ALTER EVENT with the
    // clauses that changed (the name, RENAME TO, too).
    Result<DdlPlan> triggerChanges(const TriggerChange &change) const override;
    Result<DdlPlan> eventChanges(const EventChange &change) const override;
    // MariaDB's sequences (decision 261): ALTER SEQUENCE with what changed, RENAME TABLE, ALTER
    // TABLE … COMMENT, each committing; CREATE SEQUENCE with what isn't the default. No data
    // type or owner column.
    Result<DdlPlan> sequenceChanges(const SequenceChange &change) const override;
    // Users and roles (decision 266): RENAME USER, then CREATE USER / ROLE or one ALTER USER
    // with what changed (IDENTIFIED [WITH | VIA plugin] BY the password as typed, shown as
    // '•••'; the limits; ACCOUNT LOCK / UNLOCK; PASSWORD EXPIRE …; COMMENT), PASSWORD EXPIRE,
    // the roles revoked and granted, then SET DEFAULT ROLE; each statement commits on its own.
    // MariaDB names roles without a host and has one default role (… FOR the user). Neither
    // renames roles. Then the privileges that differ (decision 269): REVOKE, then GRANT, per
    // object (*.*, `db`.*, `db`.`t`, FUNCTION / PROCEDURE `db`.`r`), GRANT OPTION among them.
    Result<DdlPlan> roleChanges(const RoleChange &change) const override;
    // DROP USER / DROP ROLE; MySQL has nothing like REASSIGN OWNED.
    Result<DdlPlan> dropRole(const RoleDef &role, bool user, const AccountFeatures &features,
                             const QString &reassignTo, bool dropOwned) const override;
    QStringList completionKeywords(QStringView where) const override;
    QList<CompletionFunction> completionFunctions() const override;
    // The column converted to utf8mb4 with a collation that ignores case (utf8mb4_general_ci)
    // or not (utf8mb4_bin), so any column type and character set compares the same way.
    QString findTextCondition(QStringView column, ValueKind kind, const QString &text,
                              TextMatch match, bool matchCase) const override;

protected:
    QString insertDefaultsSql(const QString &qualifiedTable) const override;
};

} // namespace owl::mysql
