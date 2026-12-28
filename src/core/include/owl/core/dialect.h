// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "owl/core/catalog.h"
#include "owl/core/completion.h"
#include "owl/core/sqltokenizer.h"
#include "owl/core/value.h"

#include <QList>
#include <QString>
#include <QStringView>

namespace owl {

// What a statement does — drives the production safety guards (specs/driver-api.md §9).
enum class StatementClass : quint8 {
    Read, // SELECT, VALUES, SHOW, EXPLAIN, read-only PRAGMA…
    Write, // INSERT, MERGE, bounded UPDATE/DELETE, CALL, data-modifying CTEs…
    WriteUnbounded, // UPDATE/DELETE without a top-level WHERE, TRUNCATE
    Ddl, // CREATE, ALTER, DROP, GRANT…
    Tx, // BEGIN, COMMIT, ROLLBACK, SAVEPOINT…
    Other, // SET, ATTACH, ANALYZE, unknown…
};

// How Find in database matches a column's text (specs/find-in-database.md §5).
enum class TextMatch : quint8 {
    Contains,
    Exact,
    StartsWith,
};

// `text` for a LIKE pattern: `escape`, '%' and '_' each preceded by `escape` (… ESCAPE '!').
QString escapeLike(QStringView text, QChar escape = u'!');

// A statement's range inside a script (UTF-16 offsets), without the terminating ';'.
struct StatementSpan
{
    qsizetype start = 0;
    qsizetype length = 0;

    QStringView in(QStringView script) const { return script.mid(start, length); }
    bool operator==(const StatementSpan &) const = default;
};

struct Placeholder
{
    qsizetype start = 0;
    qsizetype length = 0;
    QString name; // "1" for ?1/$1, "name" for :name/@name/$name, empty for a bare ?

    bool operator==(const Placeholder &) const = default;
};

// One page of a table or view for the grid (specs/data-grid.md §2).
struct SortKey
{
    QString column;
    bool descending = false;

    bool operator==(const SortKey &) const = default;
};

struct BrowseRequest
{
    ObjectPath object; // a table, view or materialized view, as the catalog gave it
    QString where; // raw SQL condition from the WHERE box; empty = none
    QList<SortKey> orderBy;
    qint64 limit = -1; // -1 = no limit
    qint64 offset = 0;

    bool operator==(const BrowseRequest &) const = default;
};

// One staged grid edit (specs/data-grid.md §5.3): rendered by IDialect::rowChangeSql().
struct RowChange
{
    enum class Kind : quint8 { Insert, Update, Delete };
    using Column = std::pair<QString, Value>;

    Kind kind = Kind::Update;
    ObjectPath table;
    QList<Column> key; // Update / Delete: the row key's original values
    QList<Column> values; // Insert / Update: new values; an Insert leaves out columns to default

    bool operator==(const RowChange &) const = default;
};

// A structure edit (decisions 212, 214): the table as loaded and as edited. `origins` names, for
// each column of `after` (same order), the column of `before` it was — empty for a new column; a
// column of `before` no origin names is dropped. The other origin lists do the same for
// `after.indexes`, `uniques`, `foreignKeys` and `checks` by name. The primary key has none: it
// is the same key when its columns are. A `before` without a name is a table to create
// (decision 216): every origin is empty and the plan is a CREATE TABLE.
struct TableChange
{
    TableDef before;
    TableDef after;
    QStringList origins;
    QStringList indexOrigins;
    QStringList uniqueOrigins;
    QStringList foreignKeyOrigins;
    QStringList checkOrigins;

    // `table` as it is: every origin names itself.
    static TableChange unchanged(const TableDef &table);
    bool creates() const { return before.name.isEmpty(); }
};

// What changed in a table's keys, indexes, foreign keys and checks (decision 214), from
// TableChange's origins. An item whose definition changed is dropped and added again; one only
// renamed is listed as {old, new}. `before` items are compared with their columns renamed as
// the change renames them. Indexes that back the primary key or a UNIQUE constraint are left to
// those (`TableDef::isConstraintIndex`).
struct TableObjectChanges
{
    using Rename = std::pair<QString, QString>;
    QString dropPrimary; // the old key's name; empty: the key stays
    bool addPrimary = false; // after.primaryKey is created
    Rename renamePrimary;
    QList<IndexDef> dropIndexes, addIndexes;
    QList<Rename> renameIndexes;
    QList<ConstraintDef> dropUniques, addUniques;
    QList<Rename> renameUniques;
    QList<ForeignKeyDef> dropForeignKeys, addForeignKeys;
    QList<Rename> renameForeignKeys;
    QList<ConstraintDef> dropChecks, addChecks;
    QList<Rename> renameChecks;

    bool isEmpty() const;
};
TableObjectChanges tableObjectChanges(const TableChange &change);

// What a structure edit runs, in order. `destructive`: the step loses data (DROP COLUMN…),
// with `note` saying what. `transactional`: the steps run in one transaction (PostgreSQL);
// otherwise each commits on its own (MySQL runs one ALTER TABLE, atomic by itself).
// `failIfRows`: a check (SQLite's foreign_key_check) — rows back fail the plan with `note`.
// `display`: the statement as shown and logged (previews, the DDL tab, the Log, history) when
// it holds a secret: `sql` with the password masked (decision 265); "" when it is `sql`.
struct DdlStep
{
    QString sql;
    bool destructive = false;
    QString note;
    bool failIfRows = false;
    // Initialized so designated initializers may leave it out (GCC's
    // -Wmissing-field-initializers).
    QString display{}; // NOLINT(readability-redundant-member-init)

    // What to show of the step: `display`, or `sql` when it has nothing to hide.
    const QString &shown() const { return display.isEmpty() ? sql : display; }
};

// How a password shows in a step's `display` text (decision 265).
inline constexpr QStringView maskedPassword = u"•••";
// A connection setting a plan changes for its run (decision 215): `read` gives its value
// (first column of the first row), `set` runs before the transaction, `restore` (with %1 = the
// value read) after it, whatever happened.
struct DdlSetting
{
    QString read;
    QString set;
    QString restore;
};
struct DdlPlan
{
    QList<DdlStep> steps;
    bool transactional = false;
    QList<DdlSetting> settings;
};

// Checks what every engine needs of an edit: a table name, column names that are set and
// unique, a type for each column, and origins that name columns of `before` once each; keys,
// indexes, foreign keys and checks with names (unique per kind), columns of the table, a
// referenced table and as many referenced columns, an expression; their origins likewise.
// `typesRequired`: every column needs a type (SQLite columns may have none).
Result<void> checkTableChange(const TableChange &change, bool typesRequired = true);

// Which structure edits an engine's dialect can express.
struct TableEditFeatures
{
    bool columns = false; // add / drop / rename / type / null / default / comment, table name
    bool reorder = false; // existing columns can change position
    bool keys = false; // primary key, UNIQUE constraints, indexes (decision 214)
    bool foreignKeys = false;
    bool checks = false;
    bool comments = false; // table and column comments
};

// A view edit (decision 254): the view as loaded and as edited. A `before` without a name is a
// view to create. `recreate`: drop the view and create it again, for a query whose columns
// change in a way CREATE OR REPLACE refuses; destructive, as what was granted on it goes too.
struct ViewChange
{
    ViewDef before;
    ViewDef after;
    bool recreate = false;

    bool creates() const { return before.name.isEmpty(); }
};

// Checks what every engine needs of a view edit: a name and a query, a known check option, the
// same kind and schema as before (moving a view is not an edit), unique column names; for a
// materialized view, indexes with a name (once) and a column or expression each.
Result<void> checkViewChange(const ViewChange &change);

// A function or procedure edit (decision 257): as loaded and as edited; a `before` without a
// name is one to create.
struct RoutineChange
{
    RoutineDef before;
    RoutineDef after;

    bool creates() const { return before.name.isEmpty(); }
};

// Checks what every engine needs of a routine edit: a name, a body, a known kind (the same as
// before), the same schema as before, arguments with a type and a known mode (names unique),
// a return type for a function (a type or a table with named, typed columns), none for a
// procedure.
Result<void> checkRoutineChange(const RoutineChange &change);

// The argument list in parentheses as CREATE and DROP take it: "(IN a integer, OUT b text)".
// `defaults`: with DEFAULT expressions (CREATE only); `modes`: with IN / OUT… (MySQL functions
// take none).
QString routineArguments(const IDialect &dialect, const QList<RoutineArgument> &arguments,
                         bool defaults, bool modes = true);

// A trigger edit (decision 259): as loaded and as edited; a `before` without a name is one to
// create.
struct TriggerChange
{
    TriggerDef before;
    TriggerDef after;

    bool creates() const { return before.name.isEmpty(); }
};

// Checks what every engine needs of a trigger edit, by what it can express: a name, a table, a
// known timing (INSTEAD OF only for each row), one or more known events (one where the engine
// takes one), UPDATE OF columns only with UPDATE, a function (PostgreSQL) or a body, the same
// schema as before; transition tables only on AFTER row triggers.
struct ObjectEditFeatures;
Result<void> checkTriggerChange(const TriggerChange &change, const ObjectEditFeatures &features);

// An event edit (decision 259): as loaded and as edited; a `before` without a name is one to
// create.
struct EventChange
{
    EventDef before;
    EventDef after;

    bool creates() const { return before.name.isEmpty(); }
};

// Checks an event edit: a name, a body, a schedule (a time, or an interval with a known unit),
// a known status, the same database as before.
Result<void> checkEventChange(const EventChange &change);

// A sequence edit (decision 261): as loaded and as edited; a `before` without a name is one to
// create.
struct SequenceChange
{
    SequenceDef before;
    SequenceDef after;

    bool creates() const { return before.name.isEmpty(); }
};

// Checks what every engine needs of a sequence edit: a name, the same schema as before, whole
// numbers (start, minimum and maximum may be empty), an increment other than 0, a cache of 1 or
// more, a minimum below the maximum and a start between them, an owner's table and column
// together.
Result<void> checkSequenceChange(const SequenceChange &change);

// The options of CREATE / ALTER SEQUENCE that PostgreSQL and MariaDB write alike: INCREMENT BY,
// MINVALUE or NO MINVALUE, MAXVALUE or NO MAXVALUE, START WITH, CACHE, CYCLE or NO CYCLE — for a
// create the ones that aren't the default, for an alter the ones that changed.
// `noCycle`: the engine's word for NO CYCLE (MariaDB: NOCYCLE).
QStringList sequenceOptions(const SequenceChange &change,
                            const QString &noCycle = QStringLiteral("NO CYCLE"));

// A type edit (decision 262): as loaded and as edited; a `before` without a name is one to
// create.
struct TypeChange
{
    TypeDef before;
    TypeDef after;

    bool creates() const { return before.name.isEmpty(); }
};

// Checks what every engine needs of a type edit: a name, a known variety (the same as before),
// the same schema as before; an enum's values named, unique, none removed, the existing ones
// in their order; a domain's base type, unique check names and an expression each; a
// composite's attributes named (uniquely) and typed, new ones after the existing ones; a
// range's subtype.
Result<void> checkTypeChange(const TypeChange &change);

// An extension edit (decision 263): as loaded and as edited; a `before` without a name is one
// to create.
struct ExtensionChange
{
    ExtensionDef before;
    ExtensionDef after;

    bool creates() const { return before.name.isEmpty(); }
};

// Checks an extension edit: a name, the same name as before (extensions aren't renamed), a
// schema once it exists, which only changes when the extension is relocatable, and a new
// version it has an update path to.
Result<void> checkExtensionChange(const ExtensionChange &change);

// A role edit (decision 265): as loaded and as edited; a `before` without a name is one to
// create. `after.password` is set to give it a new password.
struct RoleChange
{
    RoleDef before;
    RoleDef after;
    // MySQL, MariaDB (decision 266): a user (CREATE / ALTER / DROP USER) rather than a role,
    // and how the server's accounts work (from its edit choices).
    bool user = false;
    AccountFeatures features{};

    bool creates() const { return before.name.isEmpty(); }
};

// Checks a role edit: a name, a connection limit of -1 or more, and memberships naming other
// roles, each once; MySQL and MariaDB's accounts (decision 266): a host for a user (and a
// MySQL 8 role), limits of 0 or more, a lifetime of -1 or more, default roles among the roles
// granted (one on MariaDB), a password to end an expiry or to change the plugin with (but to a
// socket plugin), no comment where the server keeps none.
Result<void> checkRoleChange(const RoleChange &change);

// Which object edits an engine's dialect can express (specs/database-objects.md §4); grows
// with each kind's slice.
struct ObjectEditFeatures
{
    bool dropCascade = false; // DROP … CASCADE takes the dependents along
    bool views = false; // views are created, changed, renamed and dropped
    bool viewComments = false;
    bool checkOption = false; // WITH LOCAL / CASCADED CHECK OPTION
    bool securityBarrier = false; // PostgreSQL
    bool securityInvoker = false; // PostgreSQL 15+
    bool algorithm = false; // MySQL
    bool definer = false; // MySQL: DEFINER and SQL SECURITY
    // CREATE OR REPLACE changes a view in place, keeping what was granted on it and what
    // depends on it; otherwise every change drops and creates it.
    bool replaceView = false;
    // Materialized views (PostgreSQL) are created, changed, renamed, refreshed and dropped, with
    // their tablespace, access method and indexes (decision 256).
    bool materializedViews = false;
    // Functions and procedures are created, changed, renamed and dropped (decision 257).
    bool routines = false;
    bool routineOptions = false; // PostgreSQL: volatility, strict, security, parallel, cost…
    bool routineCharacteristics = false; // MySQL: deterministic, data access, definer, security
    // CREATE OR REPLACE changes a routine in place while its signature stays; otherwise every
    // change drops and creates it.
    bool replaceRoutine = false;
    bool routineRename = false; // ALTER … RENAME TO
    bool routineOverloads = false; // several of one name, told apart by their argument types
    // Triggers are created, changed, renamed and dropped (decision 259), with what the engine
    // has of: a function to execute (PostgreSQL) rather than a body, several events, TRUNCATE,
    // FOR EACH STATEMENT, WHEN, UPDATE OF columns, enabling (ALTER TABLE … ENABLE / DISABLE
    // TRIGGER), transition tables, comments, FOLLOWS / PRECEDES and DEFINER (MySQL), ALTER
    // TRIGGER … RENAME TO.
    bool triggers = false;
    bool triggerFunction = false;
    bool triggerEvents = false; // several events in one trigger
    bool triggerTruncate = false;
    bool triggerStatements = false;
    bool triggerWhen = false;
    bool triggerColumns = false;
    bool triggerEnable = false;
    bool triggerTransitionTables = false;
    bool triggerComments = false;
    bool triggerOrder = false;
    bool triggerDefiner = false;
    bool triggerRename = false;
    // MySQL events are created, changed (ALTER EVENT, the name too) and dropped.
    bool events = false;
    // INSTEAD OF triggers (on views): not on MySQL.
    bool triggerInsteadOf = false;
    // Sequences are created, changed (ALTER SEQUENCE), renamed, restarted and dropped (decision
    // 261); PostgreSQL also changes their data type (AS) and owner column (OWNED BY).
    bool sequences = false;
    bool sequenceTypes = false;
    bool sequenceOwner = false;
    // Types (PostgreSQL: enums, domains, composite and range types) are created, changed,
    // renamed and dropped (decision 262).
    bool types = false;
    // Extensions (PostgreSQL) are created, updated, moved to another schema, commented and
    // dropped (decision 263).
    bool extensions = false;
    // Roles (PostgreSQL; MySQL 8, MariaDB) are created, changed, renamed, given members and
    // dropped (decisions 265, 266).
    bool roles = false;
    // Users (MySQL, MariaDB: accounts, name@host) are created, changed, renamed, granted roles
    // and dropped (decision 266).
    bool users = false;
};

// SQL knowledge of one engine. Pure and thread-safe: no I/O, callable from any thread
// (the editor uses it for splitting and completion). docs/specs/driver-api.md §5.
class IDialect
{
public:
    virtual ~IDialect() = default;
    virtual QString quoteIdentifier(QStringView name) const = 0;
    // The quoted name of a catalog object as the path's connection reaches it:
    // "public"."users" (PostgreSQL), `shop`.`users` (MySQL), "main"."users" (SQLite).
    virtual QString qualifiedName(const ObjectPath &path) const = 0;
    // SELECT * FROM … [WHERE …] [ORDER BY …] [LIMIT … OFFSET …]
    virtual QString browseQuery(const BrowseRequest &request) const = 0;
    // SELECT count(*) FROM … [WHERE …] (order and paging ignored)
    virtual QString countQuery(const BrowseRequest &request) const = 0;
    virtual QString quoteLiteral(const Value &value) const = 0;
    // INSERT INTO … (…) VALUES (…) / UPDATE … SET … WHERE <key> / DELETE FROM … WHERE <key>,
    // values as literals (the preview shows exactly what runs).
    virtual QString rowChangeSql(const RowChange &change) const = 0;
    // Starts a transaction: BEGIN, or START TRANSACTION (MySQL).
    virtual QString beginTransactionSql() const = 0;
    virtual QList<StatementSpan> split(QStringView script) const = 0;
    virtual StatementClass classify(QStringView statement) const = 0;
    // With auto-commit off, whether a statement run outside a transaction first opens one
    // (an implicit BEGIN, as psql does): not transaction control itself, nor what the engine
    // refuses inside a transaction (VACUUM, CREATE DATABASE…), nor an empty statement.
    virtual bool runsInTransaction(QStringView statement) const = 0;
    virtual QList<Placeholder> placeholders(QStringView statement) const = 0;
    virtual QList<SqlToken> tokenize(QStringView sql) const = 0;
    // Structure editing (decision 212): what can be edited, and the statements for an edit.
    // Fails with a message when the edit is invalid or can't be expressed (an empty name, a
    // reorder the engine can't do…).
    virtual TableEditFeatures tableEditFeatures() const = 0;
    virtual Result<DdlPlan> tableChanges(const TableChange &change) const = 0;
    // Object editing (decision 254): what can be edited, the statements for a view edit (a
    // rename is an edit of the name), and for dropping the object at `path` — one destructive
    // step; `cascade` only where objectEditFeatures().dropCascade.
    virtual ObjectEditFeatures objectEditFeatures() const = 0;
    virtual Result<DdlPlan> viewChanges(const ViewChange &change) const = 0;
    virtual Result<DdlPlan> dropObject(const ObjectPath &path, bool cascade) const = 0;
    // REFRESH MATERIALIZED VIEW for the one at `path` (CONCURRENTLY: readers aren't blocked;
    // needs a unique index), as one step; only where objectEditFeatures().materializedViews.
    virtual Result<DdlPlan> refreshMaterializedView(const ObjectPath &path, bool concurrently) const
        = 0;
    // Functions and procedures (decision 257); only where objectEditFeatures().routines.
    virtual Result<DdlPlan> routineChanges(const RoutineChange &change) const = 0;
    // DROP FUNCTION / PROCEDURE with the argument list that tells overloads apart.
    virtual Result<DdlPlan> dropRoutine(const RoutineDef &routine, bool cascade) const = 0;
    // What Run… opens in a query tab: SELECT f(:a, …) / CALL p(:a, …), one named parameter per
    // argument the call passes.
    virtual QString routineCall(const RoutineDef &routine) const = 0;
    // Triggers and events (decision 259); only where objectEditFeatures().triggers / .events.
    // Dropped through dropObject().
    virtual Result<DdlPlan> triggerChanges(const TriggerChange &change) const = 0;
    virtual Result<DdlPlan> eventChanges(const EventChange &change) const = 0;
    // Sequences (decision 261); only where objectEditFeatures().sequences. Dropped through
    // dropObject(). restartSequence(): ALTER SEQUENCE … RESTART [WITH value] (an empty value:
    // its start), one destructive step, as values already given out may come again.
    virtual Result<DdlPlan> sequenceChanges(const SequenceChange &change) const = 0;
    virtual Result<DdlPlan> restartSequence(const ObjectPath &path, const QString &value) const = 0;
    // Types (decision 262); only where objectEditFeatures().types. Dropped through
    // dropObject().
    virtual Result<DdlPlan> typeChanges(const TypeChange &change) const = 0;
    // Extensions (decision 263); only where objectEditFeatures().extensions. Dropped through
    // dropObject().
    virtual Result<DdlPlan> extensionChanges(const ExtensionChange &change) const = 0;
    // Roles (decision 265) and users (decision 266); only where objectEditFeatures().roles /
    // .users. A new password is shown masked (the step's `display`); PostgreSQL sends it
    // hashed. dropRole(): DROP ROLE (or USER), after REASSIGN OWNED BY … TO `reassignTo`
    // (unless "") and DROP OWNED BY (when `dropOwned`), which act on the connection's database
    // (and the server's shared objects; PostgreSQL only). PostgreSQL (decision 268): the
    // privileges and default privileges that differ follow, revoked, then granted.
    virtual Result<DdlPlan> roleChanges(const RoleChange &change) const = 0;
    virtual Result<DdlPlan> dropRole(const RoleDef &role, bool user,
                                     const AccountFeatures &features, const QString &reassignTo,
                                     bool dropOwned) const
        = 0;
    // Completion (sql-editor.md §4): whether a name must be quoted to be read as written — not a
    // plain identifier, a reserved word (PostgreSQL: upper case letters too).
    virtual bool needsQuoting(QStringView name) const = 0;
    // The keywords this engine adds where completion offers keywords (RETURNING, ILIKE, ON
    // DUPLICATE KEY UPDATE…): `where` is one of completion.h's keyword places ("start", "from",
    // "condition", …).
    virtual QStringList completionKeywords(QStringView where) const = 0;
    // The built-in functions completion offers (a curated set, from the driver's functions.json).
    virtual QList<CompletionFunction> completionFunctions() const = 0;
    // Find in database (decision 239): the condition that column `column` (a name; quoted here)
    // of `kind` holds `text` — anywhere, exactly, or at its start; case ignored unless
    // `matchCase`. Values are literals, so the condition can be shown and edited as a filter.
    virtual QString findTextCondition(QStringView column, ValueKind kind, const QString &text,
                                      TextMatch match, bool matchCase) const
        = 0;
};

// Shared implementation driven by lexer options; engines subclass it and override what differs.
class SqlDialect : public IDialect
{
public:
    explicit SqlDialect(SqlLexerOptions options)
        : m_options(options)
    { }

    QString quoteIdentifier(QStringView name) const override;
    QString qualifiedName(const ObjectPath &path) const override;
    QString browseQuery(const BrowseRequest &request) const override;
    QString countQuery(const BrowseRequest &request) const override;
    QString quoteLiteral(const Value &value) const override;
    QString rowChangeSql(const RowChange &change) const override;
    QString beginTransactionSql() const override;
    QList<StatementSpan> split(QStringView script) const override;
    StatementClass classify(QStringView statement) const override;
    bool runsInTransaction(QStringView statement) const override;
    QList<Placeholder> placeholders(QStringView statement) const override;
    QList<SqlToken> tokenize(QStringView sql) const override;
    TableEditFeatures tableEditFeatures() const override { return {}; }
    Result<DdlPlan> tableChanges(const TableChange &change) const override;
    ObjectEditFeatures objectEditFeatures() const override { return {}; }
    Result<DdlPlan> viewChanges(const ViewChange &change) const override; // unsupported
    // DROP VIEW / MATERIALIZED VIEW / TABLE / SEQUENCE / TYPE / EXTENSION with the qualified
    // name (and CASCADE); DROP TRIGGER / EVENT with the name in its schema or database.
    Result<DdlPlan> dropObject(const ObjectPath &path, bool cascade) const override;
    Result<DdlPlan> refreshMaterializedView(const ObjectPath &path,
                                            bool concurrently) const override; // unsupported
    Result<DdlPlan> routineChanges(const RoutineChange &change) const override; // unsupported
    // DROP FUNCTION / PROCEDURE schema.name(arguments) [CASCADE].
    Result<DdlPlan> dropRoutine(const RoutineDef &routine, bool cascade) const override;
    // SELECT schema.f(:a, :b) for a function (SELECT * FROM … when it returns a set or a
    // table), CALL schema.p(:a, …) for a procedure; OUT arguments are left out of a function's
    // call and passed as NULL to a procedure.
    QString routineCall(const RoutineDef &routine) const override;
    Result<DdlPlan> triggerChanges(const TriggerChange &change) const override; // unsupported
    Result<DdlPlan> eventChanges(const EventChange &change) const override; // unsupported
    Result<DdlPlan> sequenceChanges(const SequenceChange &change) const override; // unsupported
    Result<DdlPlan> restartSequence(const ObjectPath &path, const QString &value) const override;
    Result<DdlPlan> typeChanges(const TypeChange &change) const override; // unsupported
    Result<DdlPlan> extensionChanges(const ExtensionChange &change) const override; // unsupported
    Result<DdlPlan> roleChanges(const RoleChange &change) const override; // unsupported
    Result<DdlPlan> dropRole(const RoleDef &role, bool user, const AccountFeatures &features,
                             const QString &reassignTo,
                             bool dropOwned) const override; // unsupported
    // Not a letter or '_' followed by letters, digits, '_' and '$', or a reserved word.
    bool needsQuoting(QStringView name) const override;
    QStringList completionKeywords(QStringView where) const override;
    QList<CompletionFunction> completionFunctions() const override;
    // Standard SQL: LIKE with ESCAPE '!', LOWER() on both sides when case is ignored.
    QString findTextCondition(QStringView column, ValueKind kind, const QString &text,
                              TextMatch match, bool matchCase) const override;

protected:
    // Whether qualifiedName() includes a path part of this kind (database, schema).
    virtual bool qualifiesWith(QStringView kind) const;
    // Whether a statement starting with these words (upper or lower case) may run inside a
    // transaction; true by default.
    virtual bool allowedInTransaction(const QList<QStringView> &leadingWords) const;
    // Statements whose body contains ';' inside BEGIN…END (triggers, BEGIN ATOMIC functions).
    virtual bool opensCompoundBody(const QList<QStringView> &leadingWords) const;
    virtual QString quoteBytes(const QByteArray &bytes) const; // X'hex' by default
    // An INSERT that sets no column: DEFAULT VALUES by default.
    virtual QString insertDefaultsSql(const QString &qualifiedTable) const;

    const SqlLexerOptions &options() const { return m_options; }

private:
    SqlLexerOptions m_options;
};

QString statementClassName(StatementClass c);
// Words SQL reserves in all three engines (SELECT, FROM, ORDER, USER…): never an alias, and
// quoted when used as a name.
bool isReservedWord(QStringView word);

} // namespace owl
