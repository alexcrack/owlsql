// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "owl/core/catalog.h"
#include "owl/core/driver.h"

#include <QSet>

namespace owl::postgres {

class TypeRegistry;

// PostgreSQL catalog over pg_catalog (decision 163), PostgreSQL 13+. Tree:
//   database
//     schema → tables / views / materialized views / sequences / functions / procedures / types
//     extensions
//       table → columns / indexes / constraints / triggers;  view → columns;
//       materialized view → columns / indexes
// Only the connection's own database can be browsed: other databases answer Unsupported and
// need a connection of their own (driver-api.md §6.1). Objects carry their OID in ObjectRef::oid
// (function overloads share a name). Table DDL is assembled from the catalog (PostgreSQL has no
// pg_get_tabledef); everything else comes from the pg_get_*def functions.
class PgCatalog : public ICatalog
{
public:
    PgCatalog(IConnection &connection, const TypeRegistry &types)
        : m_conn(connection)
        , m_types(types)
    { }

    Result<QList<ObjectNode>> children(const ObjectPath &path) override;
    Result<TableDef> table(const ObjectPath &path) override;
    Result<QList<TableDef>> tables(const ObjectPath &container) override;
    Result<QString> ddl(const ObjectPath &path) override;
    // pg_get_viewdef() and the view's options (security_barrier, security_invoker,
    // check_option in reloptions).
    Result<ViewDef> view(const ObjectPath &path) override;
    Result<QList<DependencyDef>> dependencies(const ObjectPath &path) override;
    Result<RoutineDef> routine(const ObjectPath &path) override;
    // A trigger by its OID, or by its name on the path's table (decision 259); internal ones
    // (foreign keys') are refused.
    Result<TriggerDef> trigger(const ObjectPath &path) override;
    // pg_sequence with its owner column (OWNED BY or identity) and last value (decision 261).
    Result<SequenceDef> sequence(const ObjectPath &path) override;
    // An enum, domain, composite or range type by its OID or its name in the schema (decision
    // 262); collations, operator classes and range functions only where they aren't the
    // defaults.
    Result<TypeDef> type(const ObjectPath &path) override;
    // pg_extension with the update targets (pg_extension_update_paths) and its member objects
    // (pg_depend, deptype 'e'), by its OID or its name (decision 263).
    Result<ExtensionDef> extension(const ObjectPath &path) override;
    // From pg_depend (deptype 'e') for tables, views, materialized views, sequences, functions,
    // procedures and types.
    Result<QString> extensionOf(const ObjectPath &path) override;
    Result<RoleDef> role(const ObjectPath &path) override;
    Result<void> resolveColumnOrigins(QList<ColumnInfo> &columns) override;
    Result<EditChoices> editChoices(const ObjectPath &path) override;
    Result<QList<FoundObject>> search(const QString &typed, int limit) override;
    // One query over pg_class / pg_attribute: a schema's relations, or every non-system
    // schema's for a database path. Partitions are left out (their parent covers them).
    Result<QList<SearchTable>> searchableColumns(const ObjectPath &container) override;
    // current_schemas(false): the search_path's schemas that exist.
    Result<QStringList> defaultSchemas(const ObjectPath &path) override;

    // Forgets per-connection facts (the current database); called when the connection reopens.
    void reset()
    {
        m_currentDatabase.clear();
        m_keywords.clear();
    }

private:
    Result<void> checkDatabase(const ObjectPath &path);
    Result<QString> relationOid(const ObjectPath &path); // the table / view the path is about
    Result<QList<ObjectNode>> schemaGroup(const QString &schema, const QString &group);
    Result<QList<ObjectNode>> relationGroup(const ObjectPath &path, const QString &oid,
                                            const QString &group);
    Result<QString> tableDdl(const QString &oid);
    Result<QList<TableDef>> tablesByOid(const QStringList &oids);
    Result<QString> typeDdl(const ObjectPath &path);
    Result<QList<DependencyDef>> typeDependencies(const ObjectPath &path);
    // The extensions an extension requires and those requiring it.
    Result<QList<DependencyDef>> extensionDependencies(const ObjectPath &path);
    // A role's privileges, default and column privileges (decision 268), and what the
    // Privileges tab offers.
    Result<void> readPrivileges(RoleDef &role);
    Result<void> privilegeChoices(EditChoices &out);
    // Identifiers quoted like quote_ident(): only when they need it (the server's keywords).
    QString ident(const QString &name);
    QString qualified(const QString &schema, const QString &name)
    {
        return ident(schema) + u'.' + ident(name);
    }

    IConnection &m_conn;
    const TypeRegistry &m_types;
    QString m_currentDatabase;
    QSet<QString> m_keywords; // reserved / column-name keywords: quoted
};

} // namespace owl::postgres
