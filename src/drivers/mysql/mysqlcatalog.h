// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "owl/core/catalog.h"
#include "owl/core/driver.h"

namespace owl::mysql {

// The members of an ENUM / SET column type as information_schema.COLUMNS.COLUMN_TYPE shows it:
// enum('a','it''s') → a, it's. Empty when `columnType` is not one.
QStringList enumMembers(QStringView columnType);

// MySQL / MariaDB catalog over information_schema and SHOW CREATE (decision 163). Tree:
//   databases, then Users and Roles (MySQL 8, MariaDB; decision 266)
//   database → tables / views / sequences (MariaDB) / functions / procedures / triggers / events
//     table → columns / indexes / constraints / triggers;  view → columns
// All databases are browsable from one connection (no USE needed). Column defaults are reported
// as SQL expressions on both flavours (MySQL reports plain values; they are quoted here). CHECK
// constraints need MySQL 8.0.16+ or MariaDB.
class MySqlCatalog : public ICatalog
{
public:
    explicit MySqlCatalog(IConnection &connection)
        : m_conn(connection)
    { }

    Result<QList<ObjectNode>> children(const ObjectPath &path) override;
    Result<TableDef> table(const ObjectPath &path) override;
    Result<QList<TableDef>> tables(const ObjectPath &container) override;
    Result<QString> ddl(const ObjectPath &path) override;
    // information_schema.VIEWS, and the algorithm from SHOW CREATE VIEW.
    Result<ViewDef> view(const ObjectPath &path) override;
    Result<QList<DependencyDef>> dependencies(const ObjectPath &path) override;
    Result<RoutineDef> routine(const ObjectPath &path) override;
    // Triggers and events from information_schema (decision 259).
    Result<TriggerDef> trigger(const ObjectPath &path) override;
    Result<EventDef> event(const ObjectPath &path) override;
    // MariaDB's sequences (decision 261): the sequence's own row and its table comment.
    Result<SequenceDef> sequence(const ObjectPath &path) override;
    // A user or role (decision 266) from mysql.user (MariaDB: and mysql.global_priv), its roles
    // from mysql.role_edges and mysql.default_roles (MariaDB: mysql.roles_mapping).
    Result<RoleDef> role(const ObjectPath &path) override;
    Result<EditChoices> editChoices(const ObjectPath &path) override;
    Result<QList<FoundObject>> search(const QString &typed, int limit) override;
    // One information_schema query: a database's tables and views, or every non-system
    // database's for the root.
    Result<QList<SearchTable>> searchableColumns(const ObjectPath &container) override;

private:
    Result<QList<TableDef>> tablesIn(const QString &database, const QString &only);
    bool isMariaDb() const;
    // How this server's accounts work (decision 266).
    AccountFeatures accountFeatures() const;
    // The accounts of the Users or Roles group, as the tree names them, and their nodes.
    Result<QList<ObjectNode>> accounts(bool roles);
    // Privileges (decision 269): what each level takes (kind::Global, Database, Table, View,
    // Function, Procedure → privileges, as SHOW PRIVILEGES has them), and an account's.
    Result<QMap<QString, QStringList>> privilegeKinds();
    Result<void> readPrivileges(RoleDef &def, bool hosted);
    Result<QString> showCreate(const QString &what, const QString &name, int column);

    IConnection &m_conn;
};

} // namespace owl::mysql
