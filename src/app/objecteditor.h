// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "owl/core/catalog.h"
#include "owl/core/dialect.h"

#include <QObject>
#include <QQmlEngine>
#include <QQmlParserStatus>
#include <QVariantList>
#include <QVariantMap>

#include <optional>

namespace owl::app {

class Session;
class SessionManager;

// Schemas (MySQL: databases) whose objects belong to the server: their objects open read-only.
bool isSystemSchema(const QString &driverId, const QString &schema);

// One object of a database in its object editor tab (specs/database-objects.md §2, decision
// 254): the object as read from the catalog and as edited, the statements the dialect makes of
// the difference, and the DDL tab's text — the CREATE text while nothing is staged, the
// statements once something is, or what was typed into it by hand (which then takes over until
// backToForm()). Views and materialized views, functions and procedures (decision 257),
// triggers and MySQL events (decision 259), sequences (decision 261), types (decision 262),
// extensions (decision 263), PostgreSQL roles (decision 265), MySQL / MariaDB users and roles
// (decision 266); the other kinds join with their slices. An object that belongs to an
// extension opens read-only.
//   ObjectEditor { sessionId: tab.sessionId; path: tab.path }
// A path whose last part has no name is an object to create in the schema / database before it
// (a role or user: in the Roles or Users group).
class ObjectEditor
    : public QObject
    , public QQmlParserStatus
{
    Q_OBJECT
    Q_INTERFACES(QQmlParserStatus)
    QML_ELEMENT
    Q_PROPERTY(QString sessionId READ sessionId WRITE setSessionId NOTIFY targetChanged FINAL)
    Q_PROPERTY(QVariantList path READ path WRITE setPath NOTIFY targetChanged FINAL)
    Q_PROPERTY(QString kind READ kind NOTIFY targetChanged FINAL) // "view", …
    Q_PROPERTY(bool creating READ isCreating NOTIFY targetChanged FINAL)
    Q_PROPERTY(QString driverId READ driverId NOTIFY targetChanged FINAL)
    Q_PROPERTY(bool loading READ isLoading NOTIFY stateChanged FINAL)
    Q_PROPERTY(QString error READ error NOTIFY stateChanged FINAL)
    Q_PROPERTY(bool connected READ isConnected NOTIFY stateChanged FINAL)
    Q_PROPERTY(bool loaded READ isLoaded NOTIFY definitionChanged FINAL)
    // What the engine edits (ObjectEditFeatures by field name: views, viewComments,
    // checkOption, securityBarrier, securityInvoker, algorithm, definer, replaceView,
    // dropCascade, materializedViews, routines, routineOptions, routineCharacteristics,
    // replaceRoutine, routineRename, routineOverloads, the trigger flags, events, sequences,
    // sequenceTypes, sequenceOwner, types, extensions, roles).
    Q_PROPERTY(QVariantMap features READ features NOTIFY targetChanged FINAL)
    // The object as read, and as edited. Views: { schema, name, kind, query, columnNames,
    // comment, checkOption, securityBarrier, securityInvoker, algorithm, definer, sqlSecurity,
    // withData, tablespace, accessMethod } (the last three for materialized views). Functions
    // and procedures: { schema, name, kind, arguments: [{ mode, name, type, defaultValue }],
    // returnType, returnsTable: [{ name, type }], language, body, standardBody, comment,
    // volatility, strict, securityDefiner, leakproof, parallel, cost, rows, config,
    // deterministic, dataAccess, definer, sqlSecurity }. Sequences: { schema, name, dataType,
    // start, increment, minimum, maximum, cache, cycle, ownedByTable, ownedByColumn, comment,
    // and read-only lastValue, identity, nextNotCached }. Types: { schema, name, variety
    // ("enum", "domain", "composite", "range"; set only while creating), comment, values,
    // checks, attributes (lists of { name, type, collation, expression, origin }: `origin` the
    // name as read, "" for a new one), baseType, defaultValue, notNull, collation, subtype,
    // subtypeOpClass, canonical, subtypeDiff }. Extensions: { name and cascade (set only while
    // creating), schema, version, comment, and read-only relocatable, updates (the versions an
    // update reaches), members: [{ kind, name, icon, path }] (`path` empty where the tree has no
    // node for it) }. Roles: { name, canLogin, password ("•••" once one is typed, "" else: the
    // text typed is never given back), validUntil, connectionLimit, superuser, createDb,
    // createRole, inherit, replication, bypassRls, comment, memberOf and members: [{ role,
    // admin }] }; MySQL / MariaDB users and roles add host, authPlugin ("" for the server's
    // default), locked, passwordLifetime (-1: the server's default, 0: never), passwordExpired,
    // maxQueries, maxUpdates, maxConnections, maxUserConnections (0: none) and defaultRoles.
    // PostgreSQL roles add (decision 268) privileges: [{ kind, schema, name, arguments, label,
    // privileges, grantable }] (one per object, its privileges in GRANT's order, those with the
    // grant option in `grantable`), defaultPrivileges: [{ owner, schema ("" for every schema),
    // objects, privileges, grantable }], and read-only columnPrivileges (one line each).
    Q_PROPERTY(QVariantMap original READ original NOTIFY definitionChanged FINAL)
    Q_PROPERTY(QVariantMap values READ values NOTIFY editsChanged FINAL)
    // Fields of `values` that differ from `original` ("recreate" too when it is asked for).
    Q_PROPERTY(QStringList changed READ changed NOTIFY editsChanged FINAL)
    // Drop the view and create it again rather than replace it (ViewChange::recreate).
    Q_PROPERTY(bool recreate READ recreate WRITE setRecreate NOTIFY editsChanged FINAL)
    // What the view returns, read-only: [{ name, type, nullable }].
    Q_PROPERTY(QVariantList columns READ columns NOTIFY definitionChanged FINAL)
    // A materialized view's indexes as edited: [{ name, columns, unique, method, predicate,
    // state }] with state "", "new", "edited" or "removed" (still listed until Apply).
    Q_PROPERTY(QVariantList indexes READ indexes NOTIFY editsChanged FINAL)
    // Index methods to pick from (btree, hash, gin…), from the catalog's edit choices.
    Q_PROPERTY(QStringList indexMethods READ indexMethods NOTIFY definitionChanged FINAL)
    // Functions and procedures: argument and return types, and languages, to pick from (types:
    // base types, attribute types and subtypes too).
    Q_PROPERTY(QStringList types READ types NOTIFY definitionChanged FINAL)
    Q_PROPERTY(QStringList languages READ languages NOTIFY definitionChanged FINAL)
    // Triggers: the tables of the schema / database to put one on, and (PostgreSQL) the
    // functions it can execute. Sequences (PostgreSQL): the tables an owner column is in.
    Q_PROPERTY(QStringList tables READ tables NOTIFY definitionChanged FINAL)
    Q_PROPERTY(QStringList triggerFunctions READ triggerFunctions NOTIFY definitionChanged FINAL)
    // Extensions: what the server can install, [{ name, defaultVersion, installedVersion,
    // comment, versions, schema }] (`schema`: the one its control file fixes, or ""), and the
    // schemas one can go in.
    Q_PROPERTY(QVariantList extensions READ extensions NOTIFY definitionChanged FINAL)
    Q_PROPERTY(QStringList schemas READ schemas NOTIFY definitionChanged FINAL)
    // Roles and users: every role of the server, to make memberships with; MySQL / MariaDB: its
    // users (a role's members) and authentication plugins, and how its accounts work: { hosts,
    // roles, roleHosts, defaultRoles, singleDefaultRole, comments, passwordLifetime,
    // grantOptionPrivilege } as
    // AccountFeatures has them, and `plainPassword`: a password goes as typed over a connection
    // that is neither encrypted, nor through an SSH tunnel, nor to this computer.
    Q_PROPERTY(QStringList roles READ roles NOTIFY definitionChanged FINAL)
    Q_PROPERTY(QStringList users READ users NOTIFY definitionChanged FINAL)
    Q_PROPERTY(QStringList authPlugins READ authPlugins NOTIFY definitionChanged FINAL)
    Q_PROPERTY(QVariantMap accounts READ accounts NOTIFY definitionChanged FINAL)
    // PostgreSQL roles (decision 268): the privileges each kind of object takes (kind →
    // [privilege]) and each kind of default privilege ("tables" → […]), and the objects a
    // privilege can be granted on: [{ kind, schema, name, arguments, label }]. Empty where the
    // engine's privileges aren't edited here.
    Q_PROPERTY(QVariantMap privilegeKinds READ privilegeKinds NOTIFY definitionChanged FINAL)
    Q_PROPERTY(
        QVariantMap defaultPrivilegeKinds READ defaultPrivilegeKinds NOTIFY definitionChanged FINAL)
    Q_PROPERTY(QVariantList privilegeObjects READ privilegeObjects NOTIFY definitionChanged FINAL)
    // The statements hold a password, masked in `statements` and `ddl`: only Apply sends it
    // (not Open in Query Tab).
    Q_PROPERTY(bool secret READ hasSecret NOTIFY editsChanged FINAL)
    // Run…: the call of the routine as it is on the server (SELECT f(:a) / CALL p(:a)); "" for
    // other kinds and a new one.
    Q_PROPERTY(QString callText READ callText NOTIFY definitionChanged FINAL)
    // What the object uses and what uses it: [{ usedBy, kind, schema, name, icon, path }]; or
    // why they can't be listed.
    Q_PROPERTY(QVariantList dependencies READ dependencies NOTIFY definitionChanged FINAL)
    Q_PROPERTY(QString dependenciesError READ dependenciesError NOTIFY definitionChanged FINAL)
    // Why the object can't be edited ("" when it can).
    Q_PROPERTY(QString lockReason READ lockReason NOTIFY editsChanged FINAL)
    Q_PROPERTY(int changeCount READ changeCount NOTIFY editsChanged FINAL)
    // The statements Apply runs, or why there are none (an invalid edit).
    Q_PROPERTY(QStringList statements READ statements NOTIFY editsChanged FINAL)
    Q_PROPERTY(QString previewError READ previewError NOTIFY editsChanged FINAL)
    // What the destructive steps lose; empty when none.
    Q_PROPERTY(QStringList destructive READ destructive NOTIFY editsChanged FINAL)
    Q_PROPERTY(bool transactional READ isTransactional NOTIFY editsChanged FINAL)
    // The DDL tab: the CREATE text, the staged statements, or the hand-typed script.
    Q_PROPERTY(QString ddl READ ddl NOTIFY editsChanged FINAL)
    Q_PROPERTY(QString ddlError READ ddlError NOTIFY definitionChanged FINAL)
    Q_PROPERTY(bool handEdited READ isHandEdited NOTIFY editsChanged FINAL)
    Q_PROPERTY(bool applying READ isApplying NOTIFY applyStateChanged FINAL)
    Q_PROPERTY(QString applyError READ applyError NOTIFY applyStateChanged FINAL)
    // The statement that failed, with applyError.
    Q_PROPERTY(QString failedStatement READ failedStatement NOTIFY applyStateChanged FINAL)

public:
    explicit ObjectEditor(QObject *parent = nullptr);
    // For tests: a manager other than the application's.
    ObjectEditor(SessionManager *sessions, QObject *parent = nullptr);
    ~ObjectEditor() override;

    QString sessionId() const { return m_sessionId; }
    void setSessionId(const QString &id);
    QVariantList path() const { return m_path.toVariant(); }
    void setPath(const QVariantList &path);
    QString kind() const;
    bool isCreating() const;
    QString driverId() const;
    bool isLoading() const { return m_loading; }
    QString error() const { return m_error; }
    bool isConnected() const;
    bool isLoaded() const
    {
        return m_before.has_value() || m_routineBefore.has_value() || m_triggerBefore.has_value()
            || m_eventBefore.has_value() || m_sequenceBefore.has_value() || m_typeBefore.has_value()
            || m_extensionBefore.has_value() || m_roleBefore.has_value();
    }
    QVariantMap features() const;
    QVariantMap original() const;
    QVariantMap values() const;
    QStringList changed() const;
    bool recreate() const { return m_recreate; }
    void setRecreate(bool recreate);
    QVariantList columns() const;
    QVariantList indexes() const;
    QStringList indexMethods() const { return m_indexMethods; }
    QStringList types() const { return m_types; }
    QStringList languages() const { return m_languages; }
    QStringList tables() const { return m_tables; }
    QStringList triggerFunctions() const { return m_triggerFunctions; }
    QVariantList extensions() const;
    QStringList schemas() const { return m_schemas; }
    QStringList roles() const { return m_roles; }
    QStringList users() const { return m_users; }
    QStringList authPlugins() const { return m_authPlugins; }
    QVariantMap accounts() const;
    QVariantMap privilegeKinds() const;
    QVariantMap defaultPrivilegeKinds() const;
    QVariantList privilegeObjects() const;
    bool hasSecret() const;
    QString callText() const;
    QVariantList dependencies() const;
    QString dependenciesError() const { return m_dependenciesError; }
    QString lockReason() const;
    int changeCount() const;
    QStringList statements() const;
    QString previewError() const;
    QStringList destructive() const;
    bool isTransactional() const;
    QString ddl() const;
    QString ddlError() const { return m_ddlError; }
    bool isHandEdited() const { return m_handEdited; }
    bool isApplying() const { return m_applying; }
    QString applyError() const { return m_applyError; }
    QString failedStatement() const { return m_failedStatement; }
    // The staged view edit as the dialect takes it.
    ViewChange viewChange() const;
    // The staged function or procedure edit as the dialect takes it.
    RoutineChange routineChange() const;
    // The staged trigger or event edit as the dialect takes it.
    TriggerChange triggerChange() const;
    EventChange eventChange() const;
    // The staged sequence edit as the dialect takes it.
    SequenceChange sequenceChange() const;
    // The staged type edit as the dialect takes it.
    TypeChange typeChange() const;
    // The staged extension edit as the dialect takes it.
    ExtensionChange extensionChange() const;
    // The staged role edit as the dialect takes it.
    RoleChange roleChange() const;

    // Reads the object again; staged edits and hand edits are dropped.
    Q_INVOKABLE void reload();
    // Sets a field of `values` (see `original`); false when it isn't one this engine edits, the
    // object is locked, or the DDL is edited by hand. Lists (arguments, returnsTable, config,
    // events, updateColumns, functionArguments, a type's values, checks and attributes, a
    // role's memberOf and members) are set whole.
    Q_INVOKABLE bool set(const QString &field, const QVariant &value);
    // A materialized view's indexes (decision 256): a new one (its row), a field of one (name,
    // columns, unique, method, predicate), removing (a new one goes, an existing one is marked
    // and restored by a second call) and reverting one to how it was read.
    Q_INVOKABLE int addIndex();
    Q_INVOKABLE bool setIndexValue(int row, const QString &field, const QVariant &value);
    Q_INVOKABLE void removeIndex(int row);
    Q_INVOKABLE void revertIndex(int row);
    // The DDL tab's text as typed: different from what it shows, it takes over (handEdited).
    Q_INVOKABLE void setDdl(const QString &text);
    // Drops the hand edits: the DDL tab follows the form again.
    Q_INVOKABLE void backToForm();
    Q_INVOKABLE void discard();
    // Runs the statements (or the hand-typed script) on the database's connection; applied()
    // or applyError after.
    Q_INVOKABLE void apply();

    void classBegin() override { }
    void componentComplete() override;

signals:
    void targetChanged();
    void stateChanged();
    void definitionChanged();
    void editsChanged();
    void applyStateChanged();
    // Apply succeeded; `path` is the object's path now (it changes with a rename or a create).
    void applied(const QVariantList &path);

private:
    Session *session() const;
    const IDialect *dialect() const;
    void start();
    void watch();
    void sessionStateChanged(const QString &sessionId);
    void setLoading(bool loading);
    void setError(const QString &message);
    struct Loaded
    {
        Result<ViewDef> view;
        Result<RoutineDef> routine;
        Result<TriggerDef> trigger;
        Result<EventDef> event;
        Result<SequenceDef> sequence;
        Result<TypeDef> type;
        Result<ExtensionDef> extension;
        QString extensionOf; // the extension the object belongs to
        Result<QString> ddl;
        Result<QList<DependencyDef>> dependencies;
        QStringList indexMethods;
        QStringList types;
        QStringList languages;
        QStringList tables;
        QStringList triggerFunctions;
        QList<AvailableExtension> extensions;
        QStringList schemas;
        Result<RoleDef> role;
        QStringList roles;
        QStringList users;
        QStringList authPlugins;
        AccountFeatures accounts;
        QMap<QString, QStringList> privileges;
        QList<PrivilegeObject> privilegeObjects;
        QMap<QString, QStringList> defaultPrivileges;
    };
    // A role (PostgreSQL, MySQL, MariaDB) or a user (MySQL, MariaDB).
    bool isAccount() const;
    // The edit choices for accounts.
    void setAccountChoices(const EditChoices &choices);
    bool isRoutine() const;
    // What a new object starts as (nothing is read for it but the edit choices).
    void startCreating();
    // One of a materialized view's indexes as edited: `origin` as read (none: new).
    struct IndexRow
    {
        IndexDef index;
        std::optional<IndexDef> origin;
        bool removed = false;
    };
    void loaded(quint64 token, const Loaded &result);
    // A new routine's or trigger's choices (nothing else is read for it).
    void loadChoices();
    void resetIndexes();
    bool indexesEditable() const;
    void indexesUpdated();
    int indexChangeCount() const;
    void editsUpdated();
    void applyFinished(const QString &error, const QString &failedSql, const ObjectPath &newPath);

    SessionManager *m_sessions = nullptr;
    QString m_sessionId;
    ObjectPath m_path;
    bool m_complete = false;
    bool m_loading = false;
    quint64 m_token = 0; // the load whose answer counts
    QString m_error;
    std::optional<ViewDef> m_before;
    ViewDef m_after;
    std::optional<RoutineDef> m_routineBefore;
    RoutineDef m_routineAfter;
    std::optional<TriggerDef> m_triggerBefore;
    TriggerDef m_triggerAfter;
    std::optional<EventDef> m_eventBefore;
    EventDef m_eventAfter;
    std::optional<SequenceDef> m_sequenceBefore;
    SequenceDef m_sequenceAfter;
    std::optional<TypeDef> m_typeBefore;
    TypeDef m_typeAfter;
    std::optional<ExtensionDef> m_extensionBefore;
    ExtensionDef m_extensionAfter;
    QString m_extensionOf; // the extension the object belongs to: read-only
    QList<AvailableExtension> m_extensions;
    QStringList m_schemas;
    std::optional<RoleDef> m_roleBefore;
    RoleDef m_roleAfter;
    QStringList m_roles;
    QStringList m_users;
    QStringList m_authPlugins;
    AccountFeatures m_accounts;
    QMap<QString, QStringList> m_privileges;
    QList<PrivilegeObject> m_privilegeObjects;
    QMap<QString, QStringList> m_defaultPrivileges;
    QStringList m_types;
    QStringList m_languages;
    QStringList m_tables;
    QStringList m_triggerFunctions;
    bool m_recreate = false;
    QString m_createText; // ICatalog::ddl()
    QString m_ddlError;
    QList<IndexRow> m_indexRows;
    QStringList m_indexMethods;
    QList<DependencyDef> m_dependencies;
    QString m_dependenciesError;
    bool m_handEdited = false;
    QString m_handText;
    std::optional<Result<DdlPlan>> m_plan; // rebuilt with every edit
    bool m_applying = false;
    QString m_applyError;
    QString m_failedStatement;
    QMetaObject::Connection m_invalidated;
};

} // namespace owl::app
