// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "owl/core/dialect.h"

namespace owl::postgres {

// PostgreSQL SQL: $tag$ dollar quotes, nested /* */ comments, E'…' escapes, $1 placeholders
// (`?` and `:name` are operators / casts / slices here), BEGIN ATOMIC function bodies,
// SELECT … INTO creates a table, bytea literals as '\x…'::bytea.
class PgDialect : public SqlDialect
{
public:
    PgDialect();

    QString quoteLiteral(const Value &value) const override;
    StatementClass classify(QStringView statement) const override;
    TableEditFeatures tableEditFeatures() const override;
    // Drops, renames, column changes, adds, comments and the table's rename, in one
    // transaction (DDL is transactional). New columns go last: existing ones can't move.
    Result<DdlPlan> tableChanges(const TableChange &change) const override;
    // Views (decision 254): a rename, CREATE OR REPLACE VIEW for the query and options, COMMENT
    // ON VIEW, in one transaction; `recreate` drops and creates the view instead (a query whose
    // columns change). Materialized views: drop only, for now.
    ObjectEditFeatures objectEditFeatures() const override;
    Result<DdlPlan> viewChanges(const ViewChange &change) const override;
    // Functions and procedures (decision 257): ALTER … RENAME TO, CREATE OR REPLACE for the
    // body, language and options, COMMENT ON, in one transaction. A changed argument list or
    // return type drops and creates the routine (destructive: grants and dependents go).
    Result<DdlPlan> routineChanges(const RoutineChange &change) const override;
    // Triggers (decision 259): ALTER TRIGGER … RENAME TO, ALTER TABLE … ENABLE / DISABLE
    // TRIGGER and COMMENT ON TRIGGER in place; any other change drops the trigger and creates it
    // again, in one transaction (nothing is lost: triggers have no grants or dependents).
    // Constraint triggers are only renamed, enabled and commented.
    Result<DdlPlan> triggerChanges(const TriggerChange &change) const override;
    // Sequences (decision 261): one ALTER SEQUENCE with what changed (AS first, OWNED BY), then
    // RENAME TO and COMMENT ON SEQUENCE, in one transaction; CREATE SEQUENCE with what isn't
    // the default. An identity column's sequence keeps its owner.
    Result<DdlPlan> sequenceChanges(const SequenceChange &change) const override;
    // Types (decision 262), in one transaction: an enum's values renamed (RENAME VALUE) and
    // added in place (ADD VALUE … BEFORE / AFTER); a domain's default, NOT NULL and checks
    // (ALTER DOMAIN; a check with another expression is dropped and added again); a composite
    // type's attributes dropped, renamed, retyped and added (ALTER TYPE … ATTRIBUTE); a range
    // dropped and created again. Then RENAME TO and COMMENT ON TYPE / DOMAIN.
    Result<DdlPlan> typeChanges(const TypeChange &change) const override;
    // Extensions (decision 263): CREATE EXTENSION [SCHEMA] [VERSION] [CASCADE]; ALTER EXTENSION
    // … UPDATE TO, then SET SCHEMA; COMMENT ON EXTENSION; in one transaction.
    Result<DdlPlan> extensionChanges(const ExtensionChange &change) const override;
    // Roles (decision 265): ALTER ROLE … RENAME TO, one ALTER ROLE with the attributes that
    // changed (CREATE ROLE with those that aren't the default), COMMENT ON ROLE, then the
    // memberships revoked and granted, in one transaction. A new password goes as its
    // SCRAM-SHA-256 verifier (the server stores it as is), shown as PASSWORD '•••'. Then the
    // privileges and default privileges that differ (decision 268): REVOKE [GRANT OPTION FOR]
    // and GRANT [… WITH GRANT OPTION] per object, ALTER DEFAULT PRIVILEGES FOR ROLE … [IN
    // SCHEMA …] per owner, schema and kind of object.
    Result<DdlPlan> roleChanges(const RoleChange &change) const override;
    // REASSIGN OWNED BY … TO …, DROP OWNED BY …, DROP ROLE, in one transaction; each step
    // destructive.
    Result<DdlPlan> dropRole(const RoleDef &role, bool user, const AccountFeatures &features,
                             const QString &reassignTo, bool dropOwned) const override;
    // DROP TRIGGER name ON table for triggers; the others as SqlDialect drops them.
    Result<DdlPlan> dropObject(const ObjectPath &path, bool cascade) const override;
    Result<DdlPlan> refreshMaterializedView(const ObjectPath &path,
                                            bool concurrently) const override;
    // Unquoted names fold to lower case: upper case letters need quotes too.
    bool needsQuoting(QStringView name) const override;
    QStringList completionKeywords(QStringView where) const override;
    QList<CompletionFunction> completionFunctions() const override;
    // ILIKE / LIKE, lower() = lower() for Exact; other kinds than text cast with ::text.
    QString findTextCondition(QStringView column, ValueKind kind, const QString &text,
                              TextMatch match, bool matchCase) const override;

protected:
    bool
    qualifiesWith(QStringView kind) const override; // schemas only: a connection is one database
    bool opensCompoundBody(const QList<QStringView> &leadingWords) const override;
    // Not VACUUM, CREATE / DROP DATABASE or TABLESPACE, ALTER SYSTEM, … CONCURRENTLY, REINDEX
    // DATABASE / SYSTEM, DISCARD ALL (the server refuses them inside a transaction).
    bool allowedInTransaction(const QList<QStringView> &leadingWords) const override;
    QString quoteBytes(const QByteArray &bytes) const override;

private:
    QString privilegeTarget(const PrivilegeObject &object) const;
    Result<void> checkPrivileges(const RoleDef &role) const;
    void privilegeChanges(const RoleChange &change, QList<DdlStep> &steps) const;
};

// The SCRAM-SHA-256 verifier PostgreSQL stores for `password` (decision 265), as psql's
// \password and libpq's PQencryptPasswordConn() compute it:
// SCRAM-SHA-256$<iterations>:<salt>$<StoredKey>:<ServerKey> (base64). The password is prepared
// the way the server prepares what a client sends (SASLprep: ASCII as is; otherwise non-ASCII
// spaces mapped to spaces, ignorable characters dropped, NFKC, and the text as typed when that
// leaves a prohibited character). A random 16-byte salt when `salt` is empty.
QString scramSha256Verifier(const QString &password, QByteArray salt = {}, int iterations = 4096);

} // namespace owl::postgres
