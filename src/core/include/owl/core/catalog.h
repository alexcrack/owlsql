// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "owl/core/dberror.h"
#include "owl/core/result.h"
#include "owl/core/resultset.h"
#include "owl/core/value.h"

#include <QAnyStringView>
#include <QHash>
#include <QList>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QVariantMap>

#include <utility>

// Catalog: what a database contains, for the object tree, object tabs and DDL
// (docs/specs/driver-api.md §4). Every driver implements ICatalog on its connection; the UI renders
// the nodes generically and never branches on the engine.

namespace owl {

// Node kinds. Paths are made of these; engines use the subset they have.
namespace kind {
inline constexpr QLatin1StringView Database("database");
inline constexpr QLatin1StringView Schema("schema");
inline constexpr QLatin1StringView Group("group"); // a folder: name is one of group::*
inline constexpr QLatin1StringView Table("table");
inline constexpr QLatin1StringView View("view");
inline constexpr QLatin1StringView MaterializedView("matview");
inline constexpr QLatin1StringView Sequence("sequence");
inline constexpr QLatin1StringView Function("function");
inline constexpr QLatin1StringView Procedure("procedure");
inline constexpr QLatin1StringView Type("type");
inline constexpr QLatin1StringView Extension("extension");
inline constexpr QLatin1StringView Event("event");
inline constexpr QLatin1StringView Role("role");
inline constexpr QLatin1StringView User("user"); // MySQL / MariaDB: an account, user@host
inline constexpr QLatin1StringView Column("column");
inline constexpr QLatin1StringView Index("index");
inline constexpr QLatin1StringView Constraint("constraint");
inline constexpr QLatin1StringView Trigger("trigger");
// Not in the tree: the whole server, as MySQL's privileges name it (*.*, decision 269).
inline constexpr QLatin1StringView Global("global");
} // namespace kind

// Group (folder) names: the ref.name of a kind::Group node.
namespace group {
inline constexpr QLatin1StringView Tables("tables");
inline constexpr QLatin1StringView Views("views");
inline constexpr QLatin1StringView MaterializedViews("matviews");
inline constexpr QLatin1StringView Sequences("sequences");
inline constexpr QLatin1StringView Functions("functions");
inline constexpr QLatin1StringView Procedures("procedures");
inline constexpr QLatin1StringView Types("types");
inline constexpr QLatin1StringView Extensions("extensions");
inline constexpr QLatin1StringView Events("events");
inline constexpr QLatin1StringView Roles("roles"); // the server's: at the root of the tree
inline constexpr QLatin1StringView Users("users"); // MySQL / MariaDB: at the root of the tree
inline constexpr QLatin1StringView Columns("columns");
inline constexpr QLatin1StringView Indexes("indexes");
inline constexpr QLatin1StringView Constraints("constraints");
inline constexpr QLatin1StringView Triggers("triggers");
} // namespace group

struct ObjectRef
{
    QString kind; // kind::*
    QString name; // the object's name (functions: without arguments)
    QString oid; // engine-specific identity when names are not unique (PostgreSQL overloads)

    bool operator==(const ObjectRef &) const = default;
};

// Location of an object, from the top: [database:app, schema:public, group:tables, table:users].
struct ObjectPath
{
    QList<ObjectRef> parts;

    bool isRoot() const { return parts.isEmpty(); }
    qsizetype depth() const { return parts.size(); }
    const ObjectRef &last() const { return parts.last(); }
    ObjectPath parent() const { return {parts.first(qMax<qsizetype>(0, parts.size() - 1))}; }
    ObjectPath child(ObjectRef ref) const;
    // `this` equals `other` or lies below it.
    bool startsWith(const ObjectPath &other) const;
    // The name of the first part of this kind ("" if none): find(kind::Schema) → "public".
    QString find(QLatin1StringView kind) const;
    // "database:app/schema:public/table:users" — for logs and test messages.
    QString toString() const;
    // [{kind, name, oid}, …] — for QML and stored tab state; fromVariant() is the inverse.
    QVariantList toVariant() const;
    static ObjectPath fromVariant(const QVariant &value);

    bool operator==(const ObjectPath &) const = default;
};

size_t qHash(const ObjectRef &ref, size_t seed = 0);
size_t qHash(const ObjectPath &path, size_t seed = 0);

// One node of the object tree.
struct ObjectNode
{
    ObjectRef ref;
    QString displayName; // shown in the tree; "f(integer, text)" for functions
    QString icon; // Tabler icon name (decision 109)
    bool hasChildren = false;
    bool isSystem = false; // pg_catalog, information_schema, mysql, sqlite_sequence…
    // Extra facts for tooltips / badges: "comment", "rows" (estimate), "type", "engine",
    // "current" (the connection's own database)…
    QVariantMap badges;

    bool operator==(const ObjectNode &) const = default;
};

struct ColumnDef
{
    QString name;
    QString type; // as the engine formats it: "character varying(255)", "int unsigned"
    ValueKind kind = ValueKind::Unknown;
    bool nullable = true;
    QString defaultExpr; // SQL expression as the server reports it; empty = none
    bool autoIncrement = false; // serial / identity / AUTO_INCREMENT / SQLite rowid alias
    QString generatedExpr; // generated (computed) columns
    bool generatedStored = false; // STORED, not VIRTUAL
    QString collation;
    QString comment;
    // The allowed values of an enum type (PostgreSQL enum, MySQL ENUM / SET), in their order;
    // `isSet`: a MySQL SET, any combination of them, comma-separated.
    QStringList enumValues;
    bool isSet = false;
    QString onUpdate; // MySQL: ON UPDATE expression (CURRENT_TIMESTAMP…); restated by CHANGE

    bool operator==(const ColumnDef &) const = default;
};

struct IndexDef
{
    QString name;
    QStringList columns; // column names or expressions, in index order
    bool unique = false;
    bool primary = false;
    QString method; // btree, hash, gin, BTREE, FULLTEXT…
    QString predicate; // partial index WHERE clause
    QString definition; // full CREATE INDEX text when the engine provides it

    bool operator==(const IndexDef &) const = default;
};

struct ForeignKeyDef
{
    QString name;
    QStringList columns;
    QString refSchema; // database for MySQL, schema for PostgreSQL, empty for SQLite
    QString refTable;
    QStringList refColumns;
    QString onUpdate; // "CASCADE", "SET NULL", "RESTRICT", "NO ACTION", "SET DEFAULT"
    QString onDelete;

    bool operator==(const ForeignKeyDef &) const = default;
};

struct ConstraintDef // unique and check constraints
{
    QString name;
    QStringList columns; // unique
    QString expression; // check

    bool operator==(const ConstraintDef &) const = default;
};

struct TriggerDef
{
    QString name;
    QString timing; // BEFORE, AFTER, INSTEAD OF
    QStringList events; // INSERT, UPDATE, DELETE, TRUNCATE (in that order)
    QString definition; // full CREATE TRIGGER text when the engine provides it
    // The rest is the trigger's editor's (ICatalog::trigger(), decision 259); a table's
    // definition (TableDef::triggers) fills the fields above only.
    QString schema; // PostgreSQL schema / MySQL database / SQLite database ("main")
    QString table; // the table (or view) it is on, in that schema
    QStringList updateColumns; // UPDATE OF … (PostgreSQL, SQLite)
    bool forEachRow = true; // FOR EACH ROW, else FOR EACH STATEMENT (PostgreSQL)
    QString when; // the WHEN condition as written, without WHEN (PostgreSQL, SQLite)
    // MySQL: the trigger's statement (BEGIN … END or one statement); SQLite: the statements
    // between BEGIN and END.
    QString body;
    // PostgreSQL: the function it executes, as regproc prints it (schema-qualified outside the
    // search path), and its arguments (string constants).
    QString function;
    QStringList functionArguments;
    // PostgreSQL: "ORIGIN" (enabled), "ALWAYS", "REPLICA" or "DISABLED"; transition tables
    // (REFERENCING OLD / NEW TABLE AS …); a constraint trigger (CREATE CONSTRAINT TRIGGER, only
    // renamed, enabled and commented here); COMMENT ON TRIGGER.
    QString enabled = QStringLiteral("ORIGIN");
    QString oldTable;
    QString newTable;
    bool constraint = false;
    QString comment;
    // MySQL: FOLLOWS / PRECEDES another trigger of the same table, timing and event (read as
    // FOLLOWS the one before it when it isn't the first), and DEFINER.
    QString order;
    QString orderTrigger;
    QString definer;
    // PostgreSQL: the pg_trigger OID it was read by; "" otherwise and for a new one.
    QString oid;

    bool operator==(const TriggerDef &) const = default;
};

// The shared model for the table editor, grid editing (primary-key detection) and DDL
// generation (driver-api.md §4). Views and materialized views fill columns only.
struct TableDef
{
    QString schema; // PostgreSQL schema / MySQL database / SQLite database ("main")
    QString name;
    QString kind; // kind::Table, kind::View, kind::MaterializedView
    QString comment;
    QList<ColumnDef> columns;
    QString primaryKeyName;
    QStringList primaryKey;
    QList<ConstraintDef> uniques;
    QList<ConstraintDef> checks;
    QList<ForeignKeyDef> foreignKeys;
    QList<IndexDef> indexes; // all indexes, including the ones behind PK / UNIQUE
    QList<TriggerDef> triggers;
    // Engine extras: "rows" (estimate), "engine", "collation", "autoIncrement", "partitioned",
    // "withoutRowid", "strict"…
    QVariantMap options;

    const ColumnDef *column(QStringView columnName) const;
    // The index behind the primary key or a UNIQUE constraint (edited as that, not as an index).
    bool isConstraintIndex(const IndexDef &index) const;
    bool operator==(const TableDef &) const = default;
};

// A view or materialized view as its object editor shows it (specs/database-objects.md §3.1).
// Fields an engine doesn't have stay empty.
struct ViewDef
{
    QString schema; // PostgreSQL schema / MySQL database / SQLite database ("main")
    QString name;
    QString kind = QString(kind::View); // kind::View, kind::MaterializedView
    QString query; // the SELECT as the server keeps it, without a trailing ';'
    // A column list written after the name (SQLite keeps it apart from the query; PostgreSQL and
    // MySQL fold it into the query's aliases).
    QStringList columnNames;
    QString comment; // PostgreSQL
    QString checkOption; // "" (none), "LOCAL", "CASCADED"
    bool securityBarrier = false; // PostgreSQL
    bool securityInvoker = false; // PostgreSQL 15+
    QString algorithm; // MySQL: "UNDEFINED", "MERGE", "TEMPTABLE"
    QString definer; // MySQL: "user@host" as the server reports it
    QString sqlSecurity; // MySQL: "DEFINER", "INVOKER"
    QList<ColumnDef> columns; // what the view returns, read-only
    // SQLite: the CREATE TRIGGER texts of the view's INSTEAD OF triggers, which go with it when it
    // is dropped and so are created again with it.
    QStringList triggers;
    // Materialized views (PostgreSQL, decision 256): whether it holds rows (WITH DATA, or
    // refreshed since WITH NO DATA), its tablespace ("" for the database's default), its table
    // access method ("heap"; "" for the default) and its indexes.
    bool withData = true;
    QString tablespace;
    QString accessMethod;
    QList<IndexDef> indexes;

    bool operator==(const ViewDef &) const = default;
};

// One argument of a function or procedure (decision 257). `mode`: "IN", "OUT", "INOUT",
// "VARIADIC" (PostgreSQL); MySQL functions take IN only, procedures IN / OUT / INOUT.
struct RoutineArgument
{
    QString mode = QStringLiteral("IN");
    QString name; // may be empty (PostgreSQL)
    QString type; // as the engine writes it: "integer", "varchar(20)"
    QString defaultValue; // an expression, PostgreSQL only; "" for none

    bool operator==(const RoutineArgument &) const = default;
};

// A function or procedure for its object editor (decision 257).
struct RoutineDef
{
    QString schema; // PostgreSQL schema / MySQL database
    QString name;
    QString kind = QString(kind::Function); // kind::Function, kind::Procedure
    QList<RoutineArgument> arguments;
    // Functions: the return type as written ("integer", "SETOF text", "trigger"); empty with
    // `returnsTable` (RETURNS TABLE (…), PostgreSQL) and for procedures.
    QString returnType;
    QList<RoutineArgument> returnsTable; // names and types
    QString language; // "plpgsql", "sql", "c"…; MySQL: "SQL"
    // PostgreSQL: what goes between the dollar quotes (or the C object, as AS takes it), or a
    // SQL-standard body ("BEGIN ATOMIC … END" or "RETURN …") with `standardBody`. MySQL: the
    // routine's body statement as the server keeps it.
    QString body;
    bool standardBody = false;
    QString comment;
    // PostgreSQL: "VOLATILE" / "STABLE" / "IMMUTABLE", "UNSAFE" / "RESTRICTED" / "SAFE",
    // COST and ROWS (0: the default), SET lines as "name=value" (as pg_proc.proconfig has them).
    QString volatility = QStringLiteral("VOLATILE");
    bool strict = false;
    bool securityDefiner = false;
    bool leakproof = false;
    QString parallel = QStringLiteral("UNSAFE");
    double cost = 0;
    double rows = 0;
    QStringList config;
    // MySQL: DETERMINISTIC, "CONTAINS SQL" / "NO SQL" / "READS SQL DATA" / "MODIFIES SQL DATA",
    // DEFINER ("user@host" as the server reports it) and SQL SECURITY ("DEFINER" / "INVOKER").
    bool deterministic = false;
    QString dataAccess;
    QString definer;
    QString sqlSecurity;
    // PostgreSQL: the pg_proc OID it was read by (overloads share a name); "" otherwise and for
    // a new one. Not part of the definition: the dialects don't read it.
    QString oid;

    bool operator==(const RoutineDef &) const = default;
};

// A MySQL event (decision 259): a statement the event scheduler runs once (`at`) or every
// `interval` `unit` between `starts` and `ends`. Times are as the server shows them
// ("2027-01-01 00:00:00") or an expression (CURRENT_TIMESTAMP + INTERVAL 1 DAY).
struct EventDef
{
    QString schema; // the database
    QString name;
    QString at; // one time: when; empty for a recurring event
    QString interval; // recurring: every `interval` `unit` ("1", "'1:30'" for HOUR_MINUTE)
    QString unit; // YEAR, MONTH, DAY, HOUR, MINUTE, SECOND, … DAY_HOUR…
    QString starts;
    QString ends;
    bool preserve = false; // ON COMPLETION PRESERVE: kept once it has run for the last time
    // "ENABLED", "DISABLED" or "REPLICA" (disabled on a replica, as a source's events are there).
    QString status = QStringLiteral("ENABLED");
    QString comment;
    QString definer;
    QString body; // what DO runs

    bool operator==(const EventDef &) const = default;
};

// A sequence (decision 261): PostgreSQL's, or MariaDB's (10.3+). Numbers are kept as written
// (they may not fit an int64: MariaDB's unsigned ones); an empty minimum or maximum is the data
// type's own bound (NO MINVALUE / NO MAXVALUE), an empty start the bound it counts from.
struct SequenceDef
{
    QString schema; // PostgreSQL schema / MariaDB database
    QString name;
    QString dataType; // PostgreSQL: "smallint", "integer", "bigint"; "" on MariaDB
    QString start;
    QString increment = QStringLiteral("1");
    QString minimum;
    QString maximum;
    QString cache = QStringLiteral("1");
    bool cycle = false;
    // PostgreSQL: the column it belongs to (OWNED BY table.column; dropped with it), in the
    // sequence's schema; empty for none.
    QString ownedByTable;
    QString ownedByColumn;
    QString comment;
    // Read-only. PostgreSQL: the last value written (pg_sequences.last_value: with a cache, the
    // end of the values handed out to sessions so far; "" before the first nextval(), or without
    // the privilege to read it) and whether the sequence backs an identity column (OWNED BY
    // can't change then). MariaDB: the next value not cached yet.
    QString lastValue;
    bool identity = false;
    QString nextNotCached;

    bool operator==(const SequenceDef &) const = default;
};

// One entry of a type's list (decision 262): an enum's value (`name`), a domain's check
// (`name`, `expression` as CHECK takes it, without the parentheses; an empty name lets the server
// name it) or a composite type's attribute (`name`, `type`, `collation`). `origin`: its name as
// read, so a renamed one is told from a new one; empty for a new one.
struct TypeMember
{
    QString name;
    QString type;
    QString collation;
    QString expression;
    QString origin;

    bool operator==(const TypeMember &) const = default;
};

// A PostgreSQL type of the Types group for its object editor (decision 262): an enum, a domain,
// a composite or a range type. Fields another variety doesn't have stay empty.
struct TypeDef
{
    QString schema;
    QString name;
    QString variety = QStringLiteral("enum"); // "enum", "domain", "composite", "range"
    QString comment;
    QList<TypeMember> values; // enum: in their sort order
    // Domain: the base type as written ("integer", "varchar(20)"), DEFAULT and NOT NULL, its
    // checks. Domain and range: the collation, when not the base type's own ("" for that).
    QString baseType;
    QString defaultValue;
    bool notNull = false;
    QString collation;
    QList<TypeMember> checks;
    QList<TypeMember> attributes; // composite: in order
    // Range: the subtype, and what isn't its default: the operator class, the canonical and the
    // difference functions (as regproc writes them).
    QString subtype;
    QString subtypeOpClass;
    QString canonical;
    QString subtypeDiff;
    // The pg_type OID it was read by; "" for a new one. Not part of the definition.
    QString oid;

    bool operator==(const TypeDef &) const = default;
};

// An extension the server can install (pg_available_extensions, decision 263): the versions
// it has (the default first), the one installed ("" when not), and the schema its control file
// puts it in ("" when it can go in any).
struct AvailableExtension
{
    QString name;
    QString defaultVersion;
    QString installedVersion;
    QString comment;
    QStringList versions;
    QString schema;

    bool operator==(const AvailableExtension &) const = default;
};

// An object a role holds privileges on (decision 268): a database, a schema, or a table, view,
// materialized view, sequence, function or procedure in a schema of the session's database.
// `kind` is a kind::* name; a function or procedure also has its identity arguments, as
// pg_get_function_identity_arguments() prints them. `schema` is "" for a database or schema.
// MySQL and MariaDB (decision 269): the server as a whole (kind::Global, no names: *.*), a
// database (`name`), or a table, view, function or procedure with its database as `schema`.
struct PrivilegeObject
{
    QString kind;
    QString schema;
    QString name;
    QString arguments;

    bool operator==(const PrivilegeObject &) const = default;
};

// A privilege (SELECT, USAGE, EXECUTE…) a role holds on an object, and whether it can grant it
// to others (WITH GRANT OPTION). Granted by any role: a role granted the same privilege twice
// has it once.
struct PrivilegeGrant
{
    PrivilegeObject object;
    QString privilege;
    bool grantOption = false;

    bool operator==(const PrivilegeGrant &) const = default;
};

// PostgreSQL's default privileges (ALTER DEFAULT PRIVILEGES, decision 268): a privilege a role
// gets on the objects `owner` creates later, in `schema` ("" for every schema). `objects` is
// what they apply to: "tables", "sequences", "functions", "types" or "schemas".
struct DefaultPrivilege
{
    QString owner;
    QString schema;
    QString objects;
    QString privilege;
    bool grantOption = false;

    bool operator==(const DefaultPrivilege &) const = default;
};

// How the server's accounts work (decision 266), for the dialect's plans and the role form: from
// ICatalog::editChoices() for a path in the Users or Roles group. All false: PostgreSQL's roles.
struct AccountFeatures
{
    bool hosts = false; // users are 'name'@'host' (MySQL, MariaDB)
    bool roles = false; // the server has roles (MySQL 8, MariaDB)
    bool roleHosts = false; // MySQL 8: roles are accounts too, 'name'@'host'
    bool defaultRoles = false; // roles a user's sessions start with (MySQL 8, MariaDB)
    bool singleDefaultRole = false; // MariaDB: one, SET DEFAULT ROLE … FOR
    bool comments = false; // MySQL 8.0.21+: COMMENT, kept in the account's attributes
    bool pluginVia = false; // MariaDB: IDENTIFIED VIA plugin USING PASSWORD('…')
    bool revokeAdmin = false; // MariaDB: REVOKE ADMIN OPTION FOR (MySQL: revoke, grant again)
    bool passwordLifetime = false; // PASSWORD EXPIRE INTERVAL / NEVER / DEFAULT
    // MySQL, MariaDB (decision 269): the grant option is a privilege of its own, GRANT OPTION,
    // per object rather than per privilege (PrivilegeGrant::grantOption stays false).
    bool grantOptionPrivilege = false;

    bool operator==(const AccountFeatures &) const = default;
};

// What a table's structure editor offers to pick from (decision 217), for the database (or
// schema) a table is in: column types and index methods. The editor still takes what is typed.
struct EditChoices
{
    // Built-in types first, then the database's own (PostgreSQL: domains, enums, composite and
    // range types; qualified when outside the search path), as a column definition takes them.
    QStringList types;
    // Index access methods (btree, gin…; BTREE, FULLTEXT…); empty: the engine has one kind.
    QStringList indexMethods;
    // Languages a function can be written in (PostgreSQL: pg_language; MySQL: "SQL").
    QStringList languages;
    // A trigger's table to pick: the tables (and views) of the schema or database.
    QStringList tables;
    // PostgreSQL: the functions a trigger can execute (returning trigger), as regproc prints
    // them.
    QStringList triggerFunctions;
    // PostgreSQL, for a path in the Extensions group: the extensions the server has, by name,
    // and the schemas one can be created in (not the system ones).
    QList<AvailableExtension> extensions;
    QStringList schemas;
    // For a path in the Roles group (PostgreSQL: every role, the predefined ones (pg_*) too, for
    // memberships and REASSIGN OWNED, decision 265) or the Users group (MySQL, MariaDB: the
    // roles, as accounts are named, decision 266).
    QStringList roles;
    // MySQL, MariaDB, for a path in the Users or Roles group (decision 266): the users (as
    // accounts are named: name@host), for a role's members; the authentication plugins the
    // server has; and how its accounts work.
    QStringList users;
    QStringList authPlugins;
    AccountFeatures accounts;
    // PostgreSQL, for a path in the Roles group (decision 268): the privileges each object kind
    // takes (kind::* → SELECT, INSERT…, in GRANT's order), the objects a role can be granted
    // privileges on (databases, then the schemas and objects of the session's database, not the
    // system ones), and the privileges each kind of default privilege takes ("tables" → …).
    QMap<QString, QStringList> privileges;
    QList<PrivilegeObject> privilegeObjects;
    QMap<QString, QStringList> defaultPrivileges;

    bool operator==(const EditChoices &) const = default;
};

// An object found by name (ICatalog::search(), decision 221).
struct FoundObject
{
    ObjectPath path; // as children() hands it out: the object opens like its tree node
    QString icon; // Tabler icon name, as its tree node has

    bool operator==(const FoundObject &) const = default;
};

// An object another one uses or is used by (ICatalog::dependencies(), the object editor's
// Dependencies tab): tables, views and materialized views for now.
struct DependencyDef
{
    bool usedBy = false; // `object` uses the one asked about (false: that one uses `object`)
    FoundObject object; // its path, as the tree has it, and icon

    bool operator==(const DependencyDef &) const = default;
};

// One object of an extension (decision 263): what kind of object pg_identify_object() says
// it is ("function", "type", "operator", "cast"…) and its identity ("public.hstore(text[])");
// `object` has the tree's path where the tree lists such objects (tables, views, sequences,
// functions, procedures, the Types group's types), an empty one elsewhere.
struct ExtensionMember
{
    QString kind;
    QString name;
    FoundObject object;

    bool operator==(const ExtensionMember &) const = default;
};

// A PostgreSQL extension for its object editor (decision 263).
struct ExtensionDef
{
    QString name;
    // Where its objects are; creating, "" for the first schema of the search path.
    QString schema;
    // Creating, "" for the default version.
    QString version;
    QString comment;
    // Creating: CASCADE, so the extensions it requires are created too. Not read.
    bool cascade = false;
    // Read-only: whether ALTER EXTENSION … SET SCHEMA can move it, the versions ALTER EXTENSION
    // … UPDATE TO reaches from `version`, its objects (ordered by kind and identity), and the
    // pg_extension OID it was read by ("" for a new one).
    bool relocatable = false;
    QStringList updates;
    QList<ExtensionMember> members;
    QString oid;

    bool operator==(const ExtensionDef &) const = default;
};

// A role a role is a member of, or a member of it (decision 265), and whether the member can
// grant the membership to others (WITH ADMIN OPTION).
struct RoleMembership
{
    QString role;
    bool admin = false;

    bool operator==(const RoleMembership &) const = default;
};

// A PostgreSQL role (decision 265), or a MySQL / MariaDB user or role (decision 266), for its
// object editor: what CREATE / ALTER ROLE or USER set. Fields an engine lacks stay at their
// defaults.
struct RoleDef
{
    QString name;
    // MySQL, MariaDB: the host part of the account ('%': any); "" for PostgreSQL and MariaDB's
    // roles. The tree names the account name@host (accountName()).
    QString host;
    bool canLogin = false;
    // Write-only: a new password, "" to leave it as it is. Never read from the server, never
    // stored; the dialect sends it hashed (SCRAM-SHA-256) and shows it masked.
    QString password;
    // When the password stops being valid, as the server prints it; "" for never.
    QString validUntil;
    int connectionLimit = -1; // -1: no limit
    bool superuser = false;
    bool createDb = false;
    bool createRole = false;
    bool inherit = true;
    bool replication = false;
    bool bypassRls = false;
    QString comment;
    // The roles it is a member of, and its members, by name.
    QList<RoleMembership> memberOf;
    QList<RoleMembership> members;
    // Read-only: the pg_authid OID it was read by ("" for a new one).
    QString oid;
    // MySQL, MariaDB (decision 266): the authentication plugin ("" for the server's default),
    // whether the account is locked, the password's lifetime in days (-1: the server's
    // default, 0: never expires), whether it has expired (to be changed at the next login),
    // the hourly limits and simultaneous connections (0: none), and the roles its sessions
    // start with, as `memberOf` names them.
    QString authPlugin;
    bool locked = false;
    int passwordLifetime = -1;
    bool passwordExpired = false;
    int maxQueries = 0;
    int maxUpdates = 0;
    int maxConnections = 0;
    int maxUserConnections = 0;
    QStringList defaultRoles;
    // PostgreSQL (decision 268): the privileges it holds on databases and on the objects of the
    // session's database (not as their owner), ordered by object; the default privileges it
    // gets (not as their owner either); and, read-only, its column privileges, one line each
    // ("public.t (c): SELECT, UPDATE").
    QList<PrivilegeGrant> privileges;
    QList<DefaultPrivilege> defaultPrivileges;
    QStringList columnPrivileges;

    bool operator==(const RoleDef &) const = default;
};

// How the tree and memberships name an account: name@host, or the name when it has no host.
QString accountName(const RoleDef &role);
// The inverse: "app@%" → {app, %} (at the last @), "app" → {app, ""}.
std::pair<QString, QString> splitAccountName(const QString &account);

// A column Find in database can search (decision 239). Binary columns are never listed.
struct SearchColumn
{
    QString name;
    QString type; // as the engine formats it
    ValueKind kind = ValueKind::Unknown;
    // Searched by default: text, enum, JSON, UUID (and SQLite columns without a type); others
    // (numbers, dates…) only when asked, compared as text.
    bool textLike = false;

    bool operator==(const SearchColumn &) const = default;
};

// A table, view or materialized view with its searchable columns, in their table order (none:
// nothing to search, e.g. only binary columns).
struct SearchTable
{
    ObjectPath path; // as children() hands it out: the object opens like its tree node
    QString kind; // kind::Table, kind::View, kind::MaterializedView
    QList<SearchColumn> columns;

    bool operator==(const SearchTable &) const = default;
};

// Introspection of one connection. Blocking, used on that connection's worker thread only,
// like IConnection (CatalogCache runs it there). Paths come from children() — callers do not
// build them by hand, except the root.
class ICatalog
{
public:
    virtual ~ICatalog() = default;
    // The nodes below `path` (root: the databases). Unsupported for a PostgreSQL database other
    // than the connection's own: browsing it needs a connection to it (driver-api.md §6.1).
    virtual Result<QList<ObjectNode>> children(const ObjectPath &path) = 0;
    // A table, view or materialized view.
    virtual Result<TableDef> table(const ObjectPath &path) = 0;
    // Every table, view and materialized view in `container` (a PostgreSQL schema, a MySQL or
    // SQLite database), each as table() gives it, in children()'s order: tables, views, then
    // materialized views, each by name; system ones left out. For whole-schema readers (feature
    // plugins: the ERD, decision 279). Engines read them together where they can; by default
    // children() and table() for each.
    virtual Result<QList<TableDef>> tables(const ObjectPath &container);
    // CREATE … text for the DDL tab: tables include their indexes, triggers and comments.
    virtual Result<QString> ddl(const ObjectPath &path) = 0;
    // Fills schema / table / tableColumn of result columns that carry only the engine's ids
    // (ColumnInfo::tableId / tableColumnId: PostgreSQL); others are left alone. Nothing to do by
    // default: engines that report the names already have them.
    virtual Result<void> resolveColumnOrigins(QList<ColumnInfo> &columns)
    {
        (void)columns;
        return {};
    }
    // The choices for editing a table at `path` (a table, or the schema / database it is in).
    // None by default.
    virtual Result<EditChoices> editChoices(const ObjectPath &path)
    {
        (void)path;
        return EditChoices{};
    }
    // Tables, views and materialized views whose name has `text`'s characters in order, case
    // ignored (spaces in `text` don't count), outside system schemas / databases: at most
    // `limit`, names starting with `text` first, then names containing it, then shorter ones
    // (decision 221; catalog::searchPatterns() and rankFound() help). For the command palette;
    // PostgreSQL searches the connection's own database. None by default.
    virtual Result<QList<FoundObject>> search(const QString &text, int limit)
    {
        (void)text;
        (void)limit;
        return QList<FoundObject>{};
    }
    // Where unqualified names are looked up in the database at `path` (a database node), in
    // order — PostgreSQL's search_path — for completion (decision 235). None by default: the
    // database itself.
    virtual Result<QStringList> defaultSchemas(const ObjectPath &path)
    {
        (void)path;
        return QStringList{};
    }
    // The tables, views and materialized views below `container` with their searchable
    // columns, ordered by name, outside system schemas / databases (Find in database, decision
    // 239): a schema or database path — PostgreSQL a schema, or the connection's database for
    // all its schemas; MySQL a database, or the root for all; SQLite a database, or the root for
    // all attached. Engines answer in one catalog query where they can; by default children()
    // and table() for each object.
    virtual Result<QList<SearchTable>> searchableColumns(const ObjectPath &container);
    // A view or materialized view for its object editor (decision 254). Unsupported by default.
    virtual Result<ViewDef> view(const ObjectPath &path);
    // What the object at `path` uses and what uses it (decision 256), ordered: what it uses
    // first, then by schema and name. Unsupported by default.
    virtual Result<QList<DependencyDef>> dependencies(const ObjectPath &path);
    // A function or procedure for its object editor (decision 257). Unsupported by default.
    virtual Result<RoutineDef> routine(const ObjectPath &path);
    // A trigger, below its table's Triggers group or the database's (decision 259). Unsupported
    // by default.
    virtual Result<TriggerDef> trigger(const ObjectPath &path);
    // A MySQL event (decision 259). Unsupported by default.
    virtual Result<EventDef> event(const ObjectPath &path);
    // A sequence (decision 261). Unsupported by default.
    virtual Result<SequenceDef> sequence(const ObjectPath &path);
    // A type of the Types group (decision 262). Unsupported by default.
    virtual Result<TypeDef> type(const ObjectPath &path);
    // An extension of the database's Extensions group (decision 263). Unsupported by default.
    virtual Result<ExtensionDef> extension(const ObjectPath &path);
    // The extension the object at `path` belongs to ("" for none), so its editor opens
    // read-only (decision 263). None by default.
    virtual Result<QString> extensionOf(const ObjectPath &path)
    {
        (void)path;
        return QString();
    }
    // A role of the server's Roles group (decision 265), by the path's OID or else its name;
    // MySQL, MariaDB: a user of the Users group or a role, by its account name (decision 266).
    // Unsupported by default.
    virtual Result<RoleDef> role(const ObjectPath &path);
};

// Standard icon of a node kind (and group / constraint flavour), shared by the drivers.
QString iconFor(QAnyStringView kind, QAnyStringView detail = {});
// A group node ("Tables") below a parent.
ObjectNode groupNode(QLatin1StringView group, bool hasChildren = true);

} // namespace owl
