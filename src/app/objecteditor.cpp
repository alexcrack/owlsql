// SPDX-License-Identifier: GPL-3.0-or-later
#include "objecteditor.h"

#include "appcontext.h"
#include "ddlrun.h"
#include "owl/core/catalogcache.h"
#include "owl/core/connectionworker.h"
#include "owl/core/driver.h"
#include "session.h"
#include "sessionmanager.h"

#include <QJSValue>
#include <QPointer>

#include <algorithm>
#include <tuple>

using namespace Qt::StringLiterals;

namespace owl::app {

namespace {

QVariantMap viewMap(const ViewDef &v)
{
    return {{u"schema"_s, v.schema},
            {u"name"_s, v.name},
            {u"kind"_s, v.kind},
            {u"query"_s, v.query},
            {u"columnNames"_s, v.columnNames},
            {u"comment"_s, v.comment},
            {u"checkOption"_s, v.checkOption},
            {u"securityBarrier"_s, v.securityBarrier},
            {u"securityInvoker"_s, v.securityInvoker},
            {u"algorithm"_s, v.algorithm},
            {u"definer"_s, v.definer},
            {u"sqlSecurity"_s, v.sqlSecurity},
            {u"withData"_s, v.withData},
            {u"tablespace"_s, v.tablespace},
            {u"accessMethod"_s, v.accessMethod}};
}

QVariantList argumentList(const QList<RoutineArgument> &arguments, bool modes)
{
    QVariantList out;
    for (const RoutineArgument &a : arguments) {
        QVariantMap m{{u"name"_s, a.name}, {u"type"_s, a.type}};
        if (modes) {
            m.insert(u"mode"_s, a.mode);
            m.insert(u"defaultValue"_s, a.defaultValue);
        }
        out << m;
    }
    return out;
}

QVariantMap routineMap(const RoutineDef &r)
{
    return {{u"schema"_s, r.schema},
            {u"name"_s, r.name},
            {u"kind"_s, r.kind},
            {u"arguments"_s, argumentList(r.arguments, true)},
            {u"returnType"_s, r.returnType},
            {u"returnsTable"_s, argumentList(r.returnsTable, false)},
            {u"language"_s, r.language},
            {u"body"_s, r.body},
            {u"standardBody"_s, r.standardBody},
            {u"comment"_s, r.comment},
            {u"volatility"_s, r.volatility},
            {u"strict"_s, r.strict},
            {u"securityDefiner"_s, r.securityDefiner},
            {u"leakproof"_s, r.leakproof},
            {u"parallel"_s, r.parallel},
            {u"cost"_s, r.cost},
            {u"rows"_s, r.rows},
            {u"config"_s, r.config},
            {u"deterministic"_s, r.deterministic},
            {u"dataAccess"_s, r.dataAccess},
            {u"definer"_s, r.definer},
            {u"sqlSecurity"_s, r.sqlSecurity}};
}

QVariantMap triggerMap(const TriggerDef &t)
{
    return {{u"schema"_s, t.schema},
            {u"name"_s, t.name},
            {u"table"_s, t.table},
            {u"timing"_s, t.timing},
            {u"events"_s, t.events},
            {u"updateColumns"_s, t.updateColumns},
            {u"forEachRow"_s, t.forEachRow},
            {u"when"_s, t.when},
            {u"body"_s, t.body},
            {u"function"_s, t.function},
            {u"functionArguments"_s, t.functionArguments},
            {u"enabled"_s, t.enabled},
            {u"oldTable"_s, t.oldTable},
            {u"newTable"_s, t.newTable},
            {u"constraint"_s, t.constraint},
            {u"comment"_s, t.comment},
            {u"order"_s, t.order},
            {u"orderTrigger"_s, t.orderTrigger},
            {u"definer"_s, t.definer}};
}

QVariantMap eventMap(const EventDef &e)
{
    return {{u"schema"_s, e.schema},     {u"name"_s, e.name},         {u"at"_s, e.at},
            {u"interval"_s, e.interval}, {u"unit"_s, e.unit},         {u"starts"_s, e.starts},
            {u"ends"_s, e.ends},         {u"preserve"_s, e.preserve}, {u"status"_s, e.status},
            {u"comment"_s, e.comment},   {u"definer"_s, e.definer},   {u"body"_s, e.body}};
}

QVariantMap sequenceMap(const SequenceDef &q)
{
    return {{u"schema"_s, q.schema},
            {u"name"_s, q.name},
            {u"dataType"_s, q.dataType},
            {u"start"_s, q.start},
            {u"increment"_s, q.increment},
            {u"minimum"_s, q.minimum},
            {u"maximum"_s, q.maximum},
            {u"cache"_s, q.cache},
            {u"cycle"_s, q.cycle},
            {u"ownedByTable"_s, q.ownedByTable},
            {u"ownedByColumn"_s, q.ownedByColumn},
            {u"comment"_s, q.comment},
            {u"lastValue"_s, q.lastValue},
            {u"identity"_s, q.identity},
            {u"nextNotCached"_s, q.nextNotCached}};
}

QVariantList memberList(const QList<TypeMember> &members)
{
    QVariantList out;
    for (const TypeMember &m : members)
        out << QVariantMap{{u"name"_s, m.name},
                           {u"type"_s, m.type},
                           {u"collation"_s, m.collation},
                           {u"expression"_s, m.expression},
                           {u"origin"_s, m.origin}};
    return out;
}

QVariantMap typeMap(const TypeDef &t)
{
    return {{u"schema"_s, t.schema},
            {u"name"_s, t.name},
            {u"variety"_s, t.variety},
            {u"comment"_s, t.comment},
            {u"values"_s, memberList(t.values)},
            {u"baseType"_s, t.baseType},
            {u"defaultValue"_s, t.defaultValue},
            {u"notNull"_s, t.notNull},
            {u"collation"_s, t.collation},
            {u"checks"_s, memberList(t.checks)},
            {u"attributes"_s, memberList(t.attributes)},
            {u"subtype"_s, t.subtype},
            {u"subtypeOpClass"_s, t.subtypeOpClass},
            {u"canonical"_s, t.canonical},
            {u"subtypeDiff"_s, t.subtypeDiff}};
}

QVariantMap extensionMap(const ExtensionDef &e)
{
    QVariantList members;
    for (const ExtensionMember &m : e.members)
        members << QVariantMap{{u"kind"_s, m.kind},
                               {u"name"_s, m.name},
                               {u"icon"_s, m.object.icon},
                               {u"path"_s, m.object.path.toVariant()}};
    return {{u"name"_s, e.name},       {u"schema"_s, e.schema},   {u"version"_s, e.version},
            {u"comment"_s, e.comment}, {u"cascade"_s, e.cascade}, {u"relocatable"_s, e.relocatable},
            {u"updates"_s, e.updates}, {u"members"_s, members}};
}

// A list from QML (a JS array arrives as a QJSValue or a QVariantList).
QVariantList listOf(const QVariant &value)
{
    if (value.canConvert<QJSValue>() && value.typeId() == qMetaTypeId<QJSValue>())
        return value.value<QJSValue>().toVariant().toList();
    return value.toList();
}

QVariantList membershipList(const QList<RoleMembership> &list)
{
    QVariantList out;
    for (const RoleMembership &m : list)
        out << QVariantMap{{u"role"_s, m.role}, {u"admin"_s, m.admin}};
    return out;
}

// How the Privileges tab names an object: a database or schema by its name, the others
// qualified, routines with their arguments (decision 268).
QString privilegeLabel(const PrivilegeObject &o)
{
    if (o.kind == kind::Global)
        return u"*.*"_s; // MySQL's server as a whole (decision 269)
    if (o.schema.isEmpty())
        return o.name;
    QString out = o.schema + u'.' + o.name;
    if (o.kind == kind::Function || o.kind == kind::Procedure)
        out += u'(' + o.arguments + u')';
    return out;
}

QVariantMap privilegeObjectMap(const PrivilegeObject &o)
{
    return {{u"kind"_s, o.kind},
            {u"schema"_s, o.schema},
            {u"name"_s, o.name},
            {u"arguments"_s, o.arguments},
            {u"label"_s, privilegeLabel(o)}};
}

// One row per object (or per default privilege's owner, schema and objects), as read: its
// privileges, and those with the grant option.
template<typename Item>
QVariantList privilegeRows(const QList<Item> &items, auto keyOf, auto rowOf)
{
    QVariantList out;
    QList<decltype(keyOf(items.first()))> keys;
    for (const Item &i : items) {
        const auto key = keyOf(i);
        qsizetype at = keys.indexOf(key);
        if (at < 0) {
            keys << key;
            QVariantMap row = rowOf(i);
            row.insert(u"privileges"_s, QStringList());
            row.insert(u"grantable"_s, QStringList());
            out << row;
            at = keys.size() - 1;
        }
        QVariantMap row = out.at(at).toMap();
        row.insert(u"privileges"_s, row.value(u"privileges"_s).toStringList() << i.privilege);
        if (i.grantOption)
            row.insert(u"grantable"_s, row.value(u"grantable"_s).toStringList() << i.privilege);
        out[at] = row;
    }
    return out;
}

QVariantList grantRows(const QList<PrivilegeGrant> &grants)
{
    return privilegeRows(
        grants, [](const PrivilegeGrant &g) { return g.object; },
        [](const PrivilegeGrant &g) { return privilegeObjectMap(g.object); });
}

QVariantList defaultRows(const QList<DefaultPrivilege> &defaults)
{
    return privilegeRows(
        defaults,
        [](const DefaultPrivilege &d) { return std::tuple(d.owner, d.schema, d.objects); },
        [](const DefaultPrivilege &d) {
            return QVariantMap{
                {u"owner"_s, d.owner}, {u"schema"_s, d.schema}, {u"objects"_s, d.objects}};
        });
}

// A row's privileges from QML, in the order `order` gives (unknown ones after, as given), each
// with its grant option; a privilege only in `grantable` isn't granted.
template<typename Item>
QList<Item> rowPrivileges(const QVariantMap &row, const QStringList &order, auto make)
{
    QStringList privileges = row.value(u"privileges"_s).toStringList();
    const QStringList grantable = row.value(u"grantable"_s).toStringList();
    privileges.removeDuplicates();
    std::ranges::stable_sort(privileges, {}, [&order](const QString &p) {
        const qsizetype at = order.indexOf(p);
        return at < 0 ? order.size() : at;
    });
    QList<Item> out;
    for (const QString &p : std::as_const(privileges))
        out << make(p, grantable.contains(p));
    return out;
}

// QML's rows, back to grants: an object (or default) once, at its first row.
QList<PrivilegeGrant> grantsOf(const QVariant &value, const QMap<QString, QStringList> &order)
{
    QList<PrivilegeGrant> out;
    QList<PrivilegeObject> seen;
    for (const QVariant &item : listOf(value)) {
        const QVariantMap row = item.toMap();
        const PrivilegeObject object{.kind = row.value(u"kind"_s).toString(),
                                     .schema = row.value(u"schema"_s).toString(),
                                     .name = row.value(u"name"_s).toString(),
                                     .arguments = row.value(u"arguments"_s).toString()};
        if (seen.contains(object))
            continue;
        seen << object;
        out << rowPrivileges<PrivilegeGrant>(
            row, order.value(object.kind), [&object](const QString &p, bool option) {
                return PrivilegeGrant{.object = object, .privilege = p, .grantOption = option};
            });
    }
    return out;
}

QList<DefaultPrivilege> defaultsOf(const QVariant &value, const QMap<QString, QStringList> &order)
{
    QList<DefaultPrivilege> out;
    QList<std::tuple<QString, QString, QString>> seen;
    for (const QVariant &item : listOf(value)) {
        const QVariantMap row = item.toMap();
        const QString owner = row.value(u"owner"_s).toString().trimmed();
        const QString schema = row.value(u"schema"_s).toString().trimmed();
        const QString objects = row.value(u"objects"_s).toString();
        if (seen.contains(std::tuple(owner, schema, objects)))
            continue;
        seen << std::tuple(owner, schema, objects);
        out << rowPrivileges<DefaultPrivilege>(row, order.value(objects),
                                               [&](const QString &p, bool option) {
                                                   return DefaultPrivilege{.owner = owner,
                                                                           .schema = schema,
                                                                           .objects = objects,
                                                                           .privilege = p,
                                                                           .grantOption = option};
                                               });
    }
    return out;
}

// A role's fields; the password only says whether one is typed.
QVariantMap roleMap(const RoleDef &r)
{
    return {{u"name"_s, r.name},
            {u"host"_s, r.host},
            {u"authPlugin"_s, r.authPlugin},
            {u"locked"_s, r.locked},
            {u"passwordLifetime"_s, r.passwordLifetime},
            {u"passwordExpired"_s, r.passwordExpired},
            {u"maxQueries"_s, r.maxQueries},
            {u"maxUpdates"_s, r.maxUpdates},
            {u"maxConnections"_s, r.maxConnections},
            {u"maxUserConnections"_s, r.maxUserConnections},
            {u"defaultRoles"_s, r.defaultRoles},
            {u"canLogin"_s, r.canLogin},
            {u"password"_s, r.password.isEmpty() ? QString() : maskedPassword.toString()},
            {u"validUntil"_s, r.validUntil},
            {u"connectionLimit"_s, r.connectionLimit},
            {u"superuser"_s, r.superuser},
            {u"createDb"_s, r.createDb},
            {u"createRole"_s, r.createRole},
            {u"inherit"_s, r.inherit},
            {u"replication"_s, r.replication},
            {u"bypassRls"_s, r.bypassRls},
            {u"comment"_s, r.comment},
            {u"memberOf"_s, membershipList(r.memberOf)},
            {u"members"_s, membershipList(r.members)},
            {u"privileges"_s, grantRows(r.privileges)},
            {u"defaultPrivileges"_s, defaultRows(r.defaultPrivileges)},
            {u"columnPrivileges"_s, r.columnPrivileges}};
}

// Memberships from QML: [{ role, admin }], the role trimmed (an empty one kept, for the check).
QList<RoleMembership> membershipsOf(const QVariant &value)
{
    QList<RoleMembership> out;
    for (const QVariant &item : listOf(value)) {
        const QVariantMap m = item.toMap();
        out << RoleMembership{.role = m.value(u"role"_s).toString().trimmed(),
                              .admin = m.value(u"admin"_s).toBool()};
    }
    return out;
}

// Strings from QML, trimmed, empty ones left out; `upper`: in upper case.
QStringList stringsOf(const QVariant &value, bool upper = false)
{
    QStringList out;
    for (const QVariant &item : listOf(value)) {
        const QString text = item.toString().trimmed();
        if (!text.isEmpty())
            out << (upper ? text.toUpper() : text);
    }
    return out;
}

// INSERT, UPDATE, DELETE, TRUNCATE: the order the dialects write them in.
QStringList orderedEvents(const QStringList &events)
{
    QStringList out;
    for (const QString &event : {u"INSERT"_s, u"UPDATE"_s, u"DELETE"_s, u"TRUNCATE"_s}) {
        if (events.contains(event))
            out << event;
    }
    for (const QString &event : events) {
        if (!out.contains(event))
            out << event;
    }
    return out;
}

QList<RoutineArgument> argumentsOf(const QVariant &value, bool modes)
{
    QList<RoutineArgument> out;
    for (const QVariant &item : listOf(value)) {
        const QVariantMap m = item.toMap();
        RoutineArgument a;
        a.name = m.value(u"name"_s).toString().trimmed();
        a.type = m.value(u"type"_s).toString().trimmed();
        if (modes) {
            a.mode = m.value(u"mode"_s, u"IN"_s).toString().trimmed().toUpper();
            a.defaultValue = m.value(u"defaultValue"_s).toString().trimmed();
        } else {
            a.mode.clear();
        }
        out << a;
    }
    return out;
}

// A type's values, checks or attributes from QML; names and types trimmed, expressions kept
// as typed.
QList<TypeMember> membersOf(const QVariant &value)
{
    QList<TypeMember> out;
    for (const QVariant &item : listOf(value)) {
        const QVariantMap m = item.toMap();
        out << TypeMember{.name = m.value(u"name"_s).toString().trimmed(),
                          .type = m.value(u"type"_s).toString().trimmed(),
                          .collation = m.value(u"collation"_s).toString().trimmed(),
                          .expression = m.value(u"expression"_s).toString().trimmed(),
                          .origin = m.value(u"origin"_s).toString()};
    }
    return out;
}

// "(integer, text)": the input argument types, how the PostgreSQL catalog finds a routine it
// has no OID for yet.
QString inputSignature(const RoutineDef &r)
{
    QStringList types;
    for (const RoutineArgument &a : r.arguments) {
        if (a.mode != u"OUT")
            types << a.type;
    }
    return u'(' + types.join(u", "_s) + u')';
}

QString statementText(const QStringList &statements)
{
    QString out;
    for (const QString &sql : statements)
        out += sql + u";\n\n"_s;
    return out.chopped(qMin<qsizetype>(out.size(), 1));
}

} // namespace

bool isSystemSchema(const QString &driverId, const QString &schema)
{
    if (driverId == u"postgres")
        return schema == u"pg_catalog" || schema == u"information_schema";
    if (driverId == u"mysql")
        return QStringList{u"mysql"_s, u"sys"_s, u"performance_schema"_s, u"information_schema"_s}
            .contains(schema.toLower());
    return false;
}

ObjectEditor::ObjectEditor(QObject *parent)
    : ObjectEditor(AppContext::current()->sessionManager(), parent)
{ }

ObjectEditor::ObjectEditor(SessionManager *sessions, QObject *parent)
    : QObject(parent)
    , m_sessions(sessions)
{
    if (m_sessions)
        connect(m_sessions, &SessionManager::sessionStateChanged, this,
                &ObjectEditor::sessionStateChanged);
}

ObjectEditor::~ObjectEditor()
{
    QObject::disconnect(m_invalidated);
}

void ObjectEditor::setSessionId(const QString &id)
{
    if (id == m_sessionId)
        return;
    m_sessionId = id;
    emit targetChanged();
    emit stateChanged(); // connected
    if (m_complete)
        start();
}

void ObjectEditor::setPath(const QVariantList &path)
{
    const ObjectPath p = ObjectPath::fromVariant(path);
    if (p == m_path)
        return;
    m_path = p;
    m_before.reset();
    m_routineBefore.reset();
    m_triggerBefore.reset();
    m_eventBefore.reset();
    m_sequenceBefore.reset();
    m_typeBefore.reset();
    m_extensionBefore.reset();
    m_extensionOf.clear();
    m_roleBefore.reset();
    emit targetChanged();
    if (m_complete)
        start();
}

void ObjectEditor::componentComplete()
{
    m_complete = true;
    start();
}

Session *ObjectEditor::session() const
{
    return m_sessions && !m_sessionId.isEmpty() ? m_sessions->session(m_sessionId) : nullptr;
}

const IDialect *ObjectEditor::dialect() const
{
    const Session *s = session();
    return s && s->driver() ? &s->driver()->dialect() : nullptr;
}

QString ObjectEditor::kind() const
{
    return m_path.isRoot() ? QString() : m_path.last().kind;
}

bool ObjectEditor::isCreating() const
{
    return !m_path.isRoot() && m_path.last().name.isEmpty();
}

bool ObjectEditor::isRoutine() const
{
    return kind() == kind::Function || kind() == kind::Procedure;
}

QString ObjectEditor::callText() const
{
    const IDialect *dia = dialect();
    if (!dia || !m_routineBefore || isCreating())
        return {};
    return dia->routineCall(*m_routineBefore);
}

QString ObjectEditor::driverId() const
{
    const Session *s = session();
    return s ? s->info().driverId : QString();
}

bool ObjectEditor::isConnected() const
{
    const Session *s = session();
    return s && s->state() == Session::State::Connected;
}

void ObjectEditor::setLoading(bool loading)
{
    if (loading == m_loading)
        return;
    m_loading = loading;
    emit stateChanged();
}

void ObjectEditor::setError(const QString &message)
{
    if (message == m_error)
        return;
    m_error = message;
    emit stateChanged();
}

void ObjectEditor::sessionStateChanged(const QString &sessionId)
{
    if (sessionId != m_sessionId)
        return;
    emit stateChanged(); // connected
    emit editsChanged(); // lockReason
    const Session *s = session();
    if (s && s->state() == Session::State::Connected) {
        if (!isLoaded() || !m_error.isEmpty())
            start(); // (re)connected
    } else {
        // What is shown stays, marked disconnected; an answer still on its way doesn't count.
        QObject::disconnect(m_invalidated);
        ++m_token;
        setLoading(false);
    }
}

// The catalog dropping this object (F5 in the tree, DDL run anywhere on the session) reloads it,
// unless edits are staged: they stay until applied or discarded.
void ObjectEditor::watch()
{
    QObject::disconnect(m_invalidated);
    Session *s = session();
    CatalogCache *cache = s ? s->catalogFor(m_path.find(kind::Database)) : nullptr;
    if (!cache)
        return;
    m_invalidated
        = connect(cache, &CatalogCache::invalidated, this, [this](const ObjectPath &path) {
              if (m_path.startsWith(path) && changeCount() == 0 && !m_applying)
                  start();
          });
}

void ObjectEditor::start()
{
    Session *s = session();
    if (m_path.isRoot() || !s || s->state() != Session::State::Connected) {
        setLoading(false);
        return;
    }
    if (kind() != kind::View && kind() != kind::MaterializedView && !isRoutine()
        && kind() != kind::Trigger && kind() != kind::Event && kind() != kind::Sequence
        && kind() != kind::Type && kind() != kind::Extension && !isAccount()) {
        setError(tr("Objects of this kind can't be opened here yet."));
        return;
    }
    watch();
    if (isCreating()
        && (kind() == kind::Trigger || kind() == kind::Event || kind() == kind::Sequence
            || kind() == kind::Type || kind() == kind::Extension || isAccount())) {
        setLoading(false);
        setError({});
        if (!m_triggerBefore && !m_eventBefore && !m_sequenceBefore && !m_typeBefore
            && !m_extensionBefore && !m_roleBefore)
            startCreating();
        return;
    }
    if (isCreating() && isRoutine()) {
        // A new function or procedure with a body to start from; the types and languages
        // still come from the catalog.
        setLoading(false);
        setError({});
        if (!m_routineBefore) {
            const IDialect *dia = dialect();
            const bool pg = dia && dia->objectEditFeatures().routineOptions;
            const bool function = kind() == kind::Function;
            RoutineDef def;
            def.kind = kind();
            def.schema = m_path.find(kind::Schema);
            if (def.schema.isEmpty())
                def.schema = m_path.find(kind::Database);
            if (pg) {
                def.language = u"plpgsql"_s;
                def.returnType = function ? u"void"_s : QString();
                def.body = u"BEGIN\n\nEND;"_s;
            } else {
                def.language = u"SQL"_s;
                def.returnType = function ? u"INT"_s : QString();
                def.body = function ? u"BEGIN\n  RETURN 0;\nEND"_s : u"BEGIN\n\nEND"_s;
            }
            m_routineBefore = def;
            m_routineAfter = def;
            m_createText.clear();
            m_ddlError.clear();
            m_dependencies.clear();
            m_dependenciesError.clear();
            emit definitionChanged();
            editsUpdated();
            loadChoices();
        }
        return;
    }
    if (isCreating()) {
        // Nothing to read: an empty view in the schema (or database) the path names. Staged
        // edits survive a reconnect.
        setLoading(false);
        setError({});
        if (!m_before) {
            ViewDef def;
            def.kind = kind();
            def.schema = m_path.find(kind::Schema);
            if (def.schema.isEmpty())
                def.schema = m_path.find(kind::Database);
            m_before = def;
            m_after = def;
            m_createText.clear();
            m_ddlError.clear();
            m_dependencies.clear();
            m_dependenciesError.clear();
            resetIndexes();
            emit definitionChanged();
            editsUpdated();
        }
        return;
    }
    ConnectionWorker *worker = s->workerFor(m_path.find(kind::Database));
    if (!worker) {
        setError(tr("The database's connection is not available."));
        return;
    }
    setError({});
    setLoading(true);
    const quint64 token = ++m_token;
    const ObjectPath path = m_path;
    QPointer<ObjectEditor> self(this);
    worker->runTask([self, worker, token, path](IConnection *c) {
        DbError offline;
        offline.message = u"Not connected"_s;
        Loaded result{.view = fail(offline),
                      .routine = fail(offline),
                      .trigger = fail(offline),
                      .event = fail(offline),
                      .sequence = fail(offline),
                      .type = fail(offline),
                      .extension = fail(offline),
                      .extensionOf = QString(),
                      .ddl = fail(offline),
                      .dependencies = fail(offline),
                      .indexMethods = {},
                      .types = {},
                      .languages = {},
                      .tables = {},
                      .triggerFunctions = {},
                      .extensions = {},
                      .schemas = {},
                      .role = fail(offline),
                      .roles = {},
                      .users = {},
                      .authPlugins = {},
                      .accounts = {},
                      .privileges = {},
                      .privilegeObjects = {},
                      .defaultPrivileges = {}};
        if (c) {
            const QString k = path.last().kind;
            const bool routine = k == kind::Function || k == kind::Procedure;
            // By its OID from now on where reading finds one (PostgreSQL): what the catalog's
            // DDL and dependencies take.
            ObjectPath read = path;
            if (k == kind::Trigger) {
                result.trigger = c->catalog().trigger(path);
                if (result.trigger && !result.trigger->oid.isEmpty())
                    read.parts.last().oid = result.trigger->oid;
                result.ddl = c->catalog().ddl(read);
                result.dependencies = c->catalog().dependencies(read);
            } else if (k == kind::Event) {
                result.event = c->catalog().event(path);
                result.ddl = c->catalog().ddl(read);
                result.dependencies = c->catalog().dependencies(read);
            } else if (k == kind::Sequence) {
                result.sequence = c->catalog().sequence(path);
                result.ddl = c->catalog().ddl(read);
                result.dependencies = c->catalog().dependencies(read);
            } else if (k == kind::Type) {
                result.type = c->catalog().type(path);
                // By its OID from now on: a renamed type keeps it.
                if (result.type && !result.type->oid.isEmpty())
                    read.parts.last().oid = result.type->oid;
                result.ddl = c->catalog().ddl(read);
                result.dependencies = c->catalog().dependencies(read);
            } else if (k == kind::Extension) {
                result.extension = c->catalog().extension(path);
                if (result.extension && !result.extension->oid.isEmpty())
                    read.parts.last().oid = result.extension->oid;
                result.ddl = c->catalog().ddl(read);
                result.dependencies = c->catalog().dependencies(read);
            } else if (k == kind::Role || k == kind::User) {
                // The server's: on PostgreSQL nothing depends on it in the editor's sense
                // (privileges come with the Privileges tab); on MySQL, what runs as it.
                result.role = c->catalog().role(path);
                if (result.role && !result.role->oid.isEmpty())
                    read.parts.last().oid = result.role->oid;
                result.ddl = c->catalog().ddl(read);
                result.dependencies = c->catalog().dependencies(read);
                if (!result.dependencies
                    && result.dependencies.error().category == DbError::Category::Unsupported)
                    result.dependencies = QList<DependencyDef>();
            } else if (routine) {
                result.routine = c->catalog().routine(path);
                if (result.routine && !result.routine->oid.isEmpty())
                    read.parts.last().oid = result.routine->oid;
                result.ddl = c->catalog().ddl(read);
                result.dependencies = c->catalog().dependencies(read);
            } else {
                result.view = c->catalog().view(path);
                result.ddl = c->catalog().ddl(read);
                result.dependencies = c->catalog().dependencies(read);
            }
            // An extension's own objects open read-only.
            if (k != kind::Extension && k != kind::Role && k != kind::User) {
                if (Result<QString> owner = c->catalog().extensionOf(read); owner)
                    result.extensionOf = *owner;
            }
            if (routine || k == kind::MaterializedView || k == kind::Trigger || k == kind::Sequence
                || k == kind::Type || k == kind::Extension || k == kind::Role || k == kind::User) {
                if (Result<EditChoices> choices = c->catalog().editChoices(path); choices) {
                    result.indexMethods = choices->indexMethods;
                    result.types = choices->types;
                    result.languages = choices->languages;
                    result.tables = choices->tables;
                    result.triggerFunctions = choices->triggerFunctions;
                    result.extensions = choices->extensions;
                    result.schemas = choices->schemas;
                    result.roles = choices->roles;
                    result.users = choices->users;
                    result.authPlugins = choices->authPlugins;
                    result.accounts = choices->accounts;
                    result.privileges = choices->privileges;
                    result.privilegeObjects = choices->privilegeObjects;
                    result.defaultPrivileges = choices->defaultPrivileges;
                }
            }
        }
        QMetaObject::invokeMethod(
            worker,
            [self, token, result = std::move(result)] {
                if (self)
                    self->loaded(token, result);
            },
            Qt::QueuedConnection);
    });
}

void ObjectEditor::loaded(quint64 token, const Loaded &result)
{
    if (token != m_token)
        return;
    setLoading(false);
    if (kind() == kind::Trigger) {
        if (!result.trigger) {
            setError(result.trigger.error().toString());
            return;
        }
        m_triggerBefore = *result.trigger;
        m_triggerAfter = *result.trigger;
        m_tables = result.tables;
        m_triggerFunctions = result.triggerFunctions;
    } else if (kind() == kind::Event) {
        if (!result.event) {
            setError(result.event.error().toString());
            return;
        }
        m_eventBefore = *result.event;
        m_eventAfter = *result.event;
    } else if (kind() == kind::Sequence) {
        if (!result.sequence) {
            setError(result.sequence.error().toString());
            return;
        }
        m_sequenceBefore = *result.sequence;
        m_sequenceAfter = *result.sequence;
        m_tables = result.tables;
    } else if (kind() == kind::Type) {
        if (!result.type) {
            setError(result.type.error().toString());
            return;
        }
        m_typeBefore = *result.type;
        m_typeAfter = *result.type;
        m_types = result.types;
    } else if (kind() == kind::Extension) {
        if (!result.extension) {
            setError(result.extension.error().toString());
            return;
        }
        m_extensionBefore = *result.extension;
        m_extensionAfter = *result.extension;
        m_extensions = result.extensions;
        m_schemas = result.schemas;
    } else if (isAccount()) {
        if (!result.role) {
            setError(result.role.error().toString());
            return;
        }
        m_roleBefore = *result.role;
        m_roleAfter = *result.role;
        m_roles = result.roles;
        m_users = result.users;
        m_authPlugins = result.authPlugins;
        m_accounts = result.accounts;
        m_privileges = result.privileges;
        m_privilegeObjects = result.privilegeObjects;
        m_defaultPrivileges = result.defaultPrivileges;
    } else if (isRoutine()) {
        if (!result.routine) {
            setError(result.routine.error().toString());
            return;
        }
        m_routineBefore = *result.routine;
        m_routineAfter = *result.routine;
        m_types = result.types;
        m_languages = result.languages;
    } else {
        if (!result.view) {
            setError(result.view.error().toString());
            return;
        }
        m_before = *result.view;
        m_after = *result.view;
    }
    m_extensionOf = result.extensionOf;
    m_recreate = false;
    m_handEdited = false;
    m_handText.clear();
    m_createText = result.ddl ? *result.ddl : QString();
    m_ddlError = result.ddl ? QString() : result.ddl.error().toString();
    m_dependencies = result.dependencies ? *result.dependencies : QList<DependencyDef>();
    m_dependenciesError = result.dependencies ? QString() : result.dependencies.error().message;
    m_indexMethods = result.indexMethods;
    resetIndexes();
    emit definitionChanged();
    editsUpdated();
}

void ObjectEditor::loadChoices()
{
    Session *s = session();
    ConnectionWorker *worker = s ? s->workerFor(m_path.find(kind::Database)) : nullptr;
    if (!worker)
        return;
    const ObjectPath path = m_path;
    QPointer<ObjectEditor> self(this);
    worker->runTask([self, worker, path](IConnection *c) {
        Result<EditChoices> choices = c ? c->catalog().editChoices(path)
                                        : fail(DbError::Category::Other, u"Not connected"_s);
        if (!choices)
            return;
        QMetaObject::invokeMethod(
            worker,
            [self, path, choices = *choices] {
                if (!self || self->m_path != path)
                    return;
                self->m_types = choices.types;
                self->m_languages = choices.languages;
                self->m_tables = choices.tables;
                self->m_triggerFunctions = choices.triggerFunctions;
                self->m_extensions = choices.extensions;
                self->m_schemas = choices.schemas;
                self->m_roles = choices.roles;
                if (self->isAccount())
                    self->setAccountChoices(choices);
                emit self->definitionChanged();
            },
            Qt::QueuedConnection);
    });
}

void ObjectEditor::startCreating()
{
    const IDialect *dia = dialect();
    const ObjectEditFeatures f = dia ? dia->objectEditFeatures() : ObjectEditFeatures{};
    const QString schema = m_path.find(kind::Schema).isEmpty() ? m_path.find(kind::Database)
                                                               : m_path.find(kind::Schema);
    if (kind() == kind::Trigger) {
        // On the table it was opened from (or one picked in the form), before insert; PostgreSQL
        // picks a function, the others start with an empty body.
        TriggerDef def;
        def.schema = schema;
        def.table = m_path.find(kind::Table);
        def.timing = u"BEFORE"_s;
        def.events = {u"INSERT"_s};
        if (!f.triggerFunction)
            def.body = f.triggerOrder ? u"BEGIN\n\nEND"_s : QString();
        m_triggerBefore = def;
        m_triggerAfter = def;
    } else if (kind() == kind::Sequence) {
        // Counting up by one from 1, as CREATE SEQUENCE does; bigint where there is a type.
        SequenceDef def;
        def.schema = schema;
        if (f.sequenceTypes)
            def.dataType = u"bigint"_s;
        m_sequenceBefore = def;
        m_sequenceAfter = def;
    } else if (kind() == kind::Type) {
        // An enum without values until the form picks another kind or adds some.
        TypeDef def;
        def.schema = schema;
        m_typeBefore = def;
        m_typeAfter = def;
    } else if (kind() == kind::Extension) {
        // Picked in the form from what the server has; the default version and schema.
        m_extensionBefore = ExtensionDef{};
        m_extensionAfter = ExtensionDef{};
    } else if (isAccount()) {
        // A role that logs in, as most new ones are; the rest as CREATE ROLE has it. A MySQL
        // user from any host ('%'; a MySQL 8 role too, once the choices say roles have one).
        m_roleBefore = RoleDef{};
        m_roleAfter = RoleDef{};
        m_roleAfter.canLogin = true;
        if (kind() == kind::User)
            m_roleAfter.host = u"%"_s;
    } else {
        // Every day from now, kept enabled.
        EventDef def;
        def.schema = schema;
        def.interval = u"1"_s;
        def.unit = u"DAY"_s;
        def.body = u"BEGIN\n\nEND"_s;
        m_eventBefore = def;
        m_eventAfter = def;
    }
    m_createText.clear();
    m_ddlError.clear();
    m_dependencies.clear();
    m_dependenciesError.clear();
    emit definitionChanged();
    editsUpdated();
    if (kind() == kind::Trigger || kind() == kind::Type || kind() == kind::Extension || isAccount()
        || (kind() == kind::Sequence && f.sequenceOwner))
        loadChoices();
}

void ObjectEditor::resetIndexes()
{
    m_indexRows.clear();
    if (!m_before)
        return;
    for (const IndexDef &index : m_before->indexes)
        m_indexRows << IndexRow{.index = index, .origin = index, .removed = false};
    m_after.indexes = m_before->indexes;
}

bool ObjectEditor::indexesEditable() const
{
    return m_before && m_before->kind == kind::MaterializedView && !m_applying && !m_handEdited
        && lockReason().isEmpty();
}

void ObjectEditor::indexesUpdated()
{
    m_after.indexes.clear();
    for (const IndexRow &row : std::as_const(m_indexRows)) {
        if (!row.removed)
            m_after.indexes << row.index;
    }
    editsUpdated();
}

int ObjectEditor::indexChangeCount() const
{
    return static_cast<int>(std::ranges::count_if(m_indexRows, [](const IndexRow &row) {
        return row.removed || !row.origin || row.index != *row.origin;
    }));
}

QVariantList ObjectEditor::indexes() const
{
    QVariantList out;
    for (const IndexRow &row : m_indexRows) {
        const QString state = row.removed ? u"removed"_s
            : !row.origin                 ? u"new"_s
            : row.index != *row.origin    ? u"edited"_s
                                          : QString();
        out << QVariantMap{{u"name"_s, row.index.name},           {u"columns"_s, row.index.columns},
                           {u"unique"_s, row.index.unique},       {u"method"_s, row.index.method},
                           {u"predicate"_s, row.index.predicate}, {u"state"_s, state}};
    }
    return out;
}

int ObjectEditor::addIndex()
{
    if (!indexesEditable())
        return -1;
    // A free name: <view>_idx, <view>_idx1…
    const QString base = (m_after.name.isEmpty() ? u"matview"_s : m_after.name) + u"_idx"_s;
    QString name = base;
    for (int n = 1;
         std::ranges::any_of(m_indexRows,
                             [&](const IndexRow &row) {
                                 return row.index.name.compare(name, Qt::CaseInsensitive) == 0;
                             });
         ++n)
        name = base + QString::number(n);
    IndexDef index;
    index.name = name;
    m_indexRows << IndexRow{.index = index, .origin = std::nullopt, .removed = false};
    indexesUpdated();
    return static_cast<int>(m_indexRows.size() - 1);
}

bool ObjectEditor::setIndexValue(int row, const QString &field, const QVariant &value)
{
    if (!indexesEditable() || row < 0 || row >= m_indexRows.size() || m_indexRows.at(row).removed)
        return false;
    IndexDef &index = m_indexRows[row].index;
    if (field == u"name") {
        index.name = value.toString().trimmed();
    } else if (field == u"columns") {
        QStringList columns;
        const QStringList given = value.typeId() == QMetaType::QString
            ? value.toString().split(u',', Qt::SkipEmptyParts)
            : value.toStringList();
        for (const QString &c : given) {
            if (!c.trimmed().isEmpty())
                columns << c.trimmed();
        }
        index.columns = columns;
    } else if (field == u"unique") {
        index.unique = value.toBool();
    } else if (field == u"method") {
        index.method = value.toString().trimmed();
    } else if (field == u"predicate") {
        index.predicate = value.toString().trimmed();
    } else {
        return false;
    }
    indexesUpdated();
    return true;
}

void ObjectEditor::removeIndex(int row)
{
    if (!indexesEditable() || row < 0 || row >= m_indexRows.size())
        return;
    if (!m_indexRows.at(row).origin)
        m_indexRows.removeAt(row);
    else
        m_indexRows[row].removed = !m_indexRows.at(row).removed;
    indexesUpdated();
}

void ObjectEditor::revertIndex(int row)
{
    if (!indexesEditable() || row < 0 || row >= m_indexRows.size())
        return;
    IndexRow &target = m_indexRows[row];
    if (const std::optional<IndexDef> origin = target.origin; origin) {
        target.index = *origin;
        target.removed = false;
    } else {
        m_indexRows.removeAt(row);
    }
    indexesUpdated();
}

QVariantList ObjectEditor::extensions() const
{
    QVariantList out;
    for (const AvailableExtension &e : m_extensions)
        out << QVariantMap{{u"name"_s, e.name},
                           {u"defaultVersion"_s, e.defaultVersion},
                           {u"installedVersion"_s, e.installedVersion},
                           {u"comment"_s, e.comment},
                           {u"versions"_s, e.versions},
                           {u"schema"_s, e.schema}};
    return out;
}

QVariantList ObjectEditor::dependencies() const
{
    QVariantList out;
    for (const DependencyDef &dependency : m_dependencies) {
        const ObjectPath &p = dependency.object.path;
        // An extension is the database's: no schema to show.
        const QString schema = !p.isRoot() && p.last().kind == kind::Extension ? QString()
            : p.find(kind::Schema).isEmpty() ? p.find(kind::Database)
                                             : p.find(kind::Schema);
        out << QVariantMap{{u"usedBy"_s, dependency.usedBy},
                           {u"kind"_s, p.isRoot() ? QString() : p.last().kind},
                           {u"schema"_s, schema},
                           {u"name"_s, p.isRoot() ? QString() : p.last().name},
                           {u"icon"_s, dependency.object.icon},
                           {u"path"_s, p.toVariant()}};
    }
    return out;
}

void ObjectEditor::reload()
{
    if (m_applying)
        return;
    m_recreate = false;
    m_handEdited = false;
    m_handText.clear();
    if (isCreating()) {
        m_before.reset();
        m_routineBefore.reset();
        m_triggerBefore.reset();
        m_eventBefore.reset();
        m_sequenceBefore.reset();
        m_typeBefore.reset();
        m_extensionBefore.reset();
        m_roleBefore.reset();
        start();
        return;
    }
    if (m_before)
        m_after = *m_before;
    if (m_routineBefore)
        m_routineAfter = *m_routineBefore;
    if (m_triggerBefore)
        m_triggerAfter = *m_triggerBefore;
    if (m_eventBefore)
        m_eventAfter = *m_eventBefore;
    if (m_sequenceBefore)
        m_sequenceAfter = *m_sequenceBefore;
    if (m_typeBefore)
        m_typeAfter = *m_typeBefore;
    if (m_extensionBefore)
        m_extensionAfter = *m_extensionBefore;
    if (m_roleBefore)
        m_roleAfter = *m_roleBefore;
    resetIndexes();
    editsUpdated();
    start();
}

QVariantMap ObjectEditor::features() const
{
    const IDialect *dia = dialect();
    const ObjectEditFeatures f = dia ? dia->objectEditFeatures() : ObjectEditFeatures{};
    return {{u"dropCascade"_s, f.dropCascade},
            {u"views"_s, f.views},
            {u"viewComments"_s, f.viewComments},
            {u"checkOption"_s, f.checkOption},
            {u"securityBarrier"_s, f.securityBarrier},
            {u"securityInvoker"_s, f.securityInvoker},
            {u"algorithm"_s, f.algorithm},
            {u"definer"_s, f.definer},
            {u"replaceView"_s, f.replaceView},
            {u"materializedViews"_s, f.materializedViews},
            {u"routines"_s, f.routines},
            {u"routineOptions"_s, f.routineOptions},
            {u"routineCharacteristics"_s, f.routineCharacteristics},
            {u"replaceRoutine"_s, f.replaceRoutine},
            {u"routineRename"_s, f.routineRename},
            {u"routineOverloads"_s, f.routineOverloads},
            {u"triggers"_s, f.triggers},
            {u"triggerFunction"_s, f.triggerFunction},
            {u"triggerEvents"_s, f.triggerEvents},
            {u"triggerTruncate"_s, f.triggerTruncate},
            {u"triggerStatements"_s, f.triggerStatements},
            {u"triggerWhen"_s, f.triggerWhen},
            {u"triggerColumns"_s, f.triggerColumns},
            {u"triggerEnable"_s, f.triggerEnable},
            {u"triggerTransitionTables"_s, f.triggerTransitionTables},
            {u"triggerComments"_s, f.triggerComments},
            {u"triggerOrder"_s, f.triggerOrder},
            {u"triggerDefiner"_s, f.triggerDefiner},
            {u"triggerRename"_s, f.triggerRename},
            {u"events"_s, f.events},
            {u"triggerInsteadOf"_s, f.triggerInsteadOf},
            {u"sequences"_s, f.sequences},
            {u"sequenceTypes"_s, f.sequenceTypes},
            {u"sequenceOwner"_s, f.sequenceOwner},
            {u"types"_s, f.types},
            {u"extensions"_s, f.extensions},
            {u"roles"_s, f.roles},
            {u"users"_s, f.users}};
}

QVariantMap ObjectEditor::original() const
{
    if (m_triggerBefore)
        return triggerMap(*m_triggerBefore);
    if (m_eventBefore)
        return eventMap(*m_eventBefore);
    if (m_sequenceBefore)
        return sequenceMap(*m_sequenceBefore);
    if (m_typeBefore)
        return typeMap(*m_typeBefore);
    if (m_extensionBefore)
        return extensionMap(*m_extensionBefore);
    if (m_roleBefore)
        return roleMap(*m_roleBefore);
    if (m_routineBefore)
        return routineMap(*m_routineBefore);
    return m_before ? viewMap(*m_before) : QVariantMap();
}

QVariantMap ObjectEditor::values() const
{
    if (m_triggerBefore)
        return triggerMap(m_triggerAfter);
    if (m_eventBefore)
        return eventMap(m_eventAfter);
    if (m_sequenceBefore)
        return sequenceMap(m_sequenceAfter);
    if (m_typeBefore)
        return typeMap(m_typeAfter);
    if (m_extensionBefore)
        return extensionMap(m_extensionAfter);
    if (m_roleBefore)
        return roleMap(m_roleAfter);
    if (m_routineBefore)
        return routineMap(m_routineAfter);
    return m_before ? viewMap(m_after) : QVariantMap();
}

QStringList ObjectEditor::changed() const
{
    QStringList out;
    if (m_routineBefore || m_triggerBefore || m_eventBefore || m_sequenceBefore || m_typeBefore
        || m_extensionBefore || m_roleBefore) {
        const QVariantMap was = original();
        const QVariantMap now = values();
        for (auto it = now.cbegin(); it != now.cend(); ++it) {
            if (it.value() != was.value(it.key()))
                out << it.key();
        }
        return out;
    }
    if (!m_before)
        return out;
    const QVariantMap was = viewMap(*m_before);
    const QVariantMap now = viewMap(m_after);
    for (auto it = now.cbegin(); it != now.cend(); ++it) {
        if (it.value() != was.value(it.key()))
            out << it.key();
    }
    if (m_after.indexes != m_before->indexes)
        out << u"indexes"_s;
    if (m_recreate)
        out << u"recreate"_s;
    return out;
}

void ObjectEditor::setRecreate(bool recreate)
{
    if (recreate == m_recreate || isCreating() || !m_before || m_handEdited
        || !lockReason().isEmpty())
        return;
    m_recreate = recreate;
    editsUpdated();
}

QVariantList ObjectEditor::columns() const
{
    QVariantList out;
    if (!m_before)
        return out;
    for (const ColumnDef &c : m_before->columns)
        out << QVariantMap{{u"name"_s, c.name}, {u"type"_s, c.type}, {u"nullable"_s, c.nullable}};
    return out;
}

QString ObjectEditor::lockReason() const
{
    if (!isLoaded())
        return tr("The definition is not loaded.");
    const Session *s = session();
    if (!s || s->state() != Session::State::Connected)
        return tr("Not connected.");
    if (s->info().options.readOnly)
        return tr("The session is read-only.");
    if (!m_extensionOf.isEmpty())
        return tr("It belongs to extension %1, whose updates replace it.").arg(m_extensionOf);
    const IDialect *dia = dialect();
    if (const std::optional<ExtensionDef> &extension = m_extensionBefore; extension) {
        if (!dia || !dia->objectEditFeatures().extensions)
            return tr("Editing extensions is not available for this engine.");
        return {};
    }
    if (m_roleBefore) {
        const ObjectEditFeatures f = dia ? dia->objectEditFeatures() : ObjectEditFeatures{};
        if (kind() == kind::User ? !f.users : !f.roles)
            return kind() == kind::User ? tr("Editing users is not available for this engine.")
                                        : tr("Editing roles is not available for this engine.");
        return {};
    }
    if (const std::optional<TriggerDef> &trigger = m_triggerBefore; trigger) {
        if (!dia || !dia->objectEditFeatures().triggers)
            return tr("Editing triggers is not available for this engine.");
        if (isSystemSchema(driverId(), trigger->schema))
            return tr("System triggers can't be changed.");
        return {};
    }
    if (const std::optional<EventDef> &event = m_eventBefore; event) {
        if (!dia || !dia->objectEditFeatures().events)
            return tr("Editing events is not available for this engine.");
        if (isSystemSchema(driverId(), event->schema))
            return tr("System events can't be changed.");
        return {};
    }
    if (const std::optional<SequenceDef> &sequence = m_sequenceBefore; sequence) {
        if (!dia || !dia->objectEditFeatures().sequences)
            return tr("Editing sequences is not available for this engine.");
        if (isSystemSchema(driverId(), sequence->schema))
            return tr("System sequences can't be changed.");
        return {};
    }
    if (const std::optional<TypeDef> &type = m_typeBefore; type) {
        if (!dia || !dia->objectEditFeatures().types)
            return tr("Editing types is not available for this engine.");
        if (isSystemSchema(driverId(), type->schema))
            return tr("System types can't be changed.");
        return {};
    }
    if (m_routineBefore) {
        if (!dia || !dia->objectEditFeatures().routines)
            return tr("Editing functions and procedures is not available for this engine.");
        if (isSystemSchema(driverId(), m_routineBefore->schema))
            return tr("System functions and procedures can't be changed.");
        return {};
    }
    if (!dia || !dia->objectEditFeatures().views)
        return tr("Editing views is not available for this engine.");
    const std::optional<ViewDef> &view = m_before;
    if (!view)
        return tr("The definition is not loaded.");
    if (view->kind == kind::MaterializedView && !dia->objectEditFeatures().materializedViews)
        return tr("Editing materialized views is not available for this engine.");
    if (isSystemSchema(driverId(), view->schema))
        return tr("System views can't be changed.");
    return {};
}

bool ObjectEditor::set(const QString &field, const QVariant &value)
{
    if (!isLoaded() || m_applying || m_handEdited || !lockReason().isEmpty())
        return false;
    const IDialect *dia = dialect();
    const ObjectEditFeatures f = dia ? dia->objectEditFeatures() : ObjectEditFeatures{};
    if (m_roleBefore) {
        RoleDef &r = m_roleAfter;
        if (field == u"name")
            r.name = value.toString().trimmed();
        else if (field == u"canLogin")
            r.canLogin = value.toBool();
        else if (field == u"password")
            r.password = value.toString(); // as typed: spaces count
        else if (field == u"validUntil")
            r.validUntil = value.toString().trimmed();
        else if (field == u"connectionLimit")
            r.connectionLimit = value.toString().trimmed().isEmpty() ? -1 : value.toInt();
        else if (field == u"superuser")
            r.superuser = value.toBool();
        else if (field == u"createDb")
            r.createDb = value.toBool();
        else if (field == u"createRole")
            r.createRole = value.toBool();
        else if (field == u"inherit")
            r.inherit = value.toBool();
        else if (field == u"replication")
            r.replication = value.toBool();
        else if (field == u"bypassRls")
            r.bypassRls = value.toBool();
        else if (field == u"comment")
            r.comment = value.toString();
        else if (field == u"memberOf") {
            r.memberOf = membershipsOf(value);
            // A role no longer granted can't be a default one.
            r.defaultRoles.removeIf([&r](const QString &role) {
                return std::ranges::none_of(
                    r.memberOf, [&role](const RoleMembership &m) { return m.role == role; });
            });
        } else if (field == u"members")
            r.members = membershipsOf(value);
        else if (field == u"host")
            r.host = value.toString().trimmed();
        else if (field == u"authPlugin")
            r.authPlugin = value.toString().trimmed();
        else if (field == u"locked")
            r.locked = value.toBool();
        else if (field == u"passwordLifetime")
            r.passwordLifetime = value.toString().trimmed().isEmpty() ? -1 : value.toInt();
        else if (field == u"passwordExpired")
            r.passwordExpired = value.toBool();
        else if (field == u"maxQueries")
            r.maxQueries = value.toInt();
        else if (field == u"maxUpdates")
            r.maxUpdates = value.toInt();
        else if (field == u"maxConnections")
            r.maxConnections = value.toInt();
        else if (field == u"maxUserConnections")
            r.maxUserConnections = value.toInt();
        else if (field == u"defaultRoles")
            r.defaultRoles = stringsOf(value);
        else if (field == u"privileges")
            r.privileges = grantsOf(value, m_privileges);
        else if (field == u"defaultPrivileges")
            r.defaultPrivileges = defaultsOf(value, m_defaultPrivileges);
        else
            return false;
        editsUpdated();
        return true;
    }
    if (m_triggerBefore) {
        TriggerDef &t = m_triggerAfter;
        if (field == u"name")
            t.name = value.toString().trimmed();
        else if (field == u"table")
            t.table = value.toString().trimmed();
        else if (field == u"timing")
            t.timing = value.toString().trimmed().toUpper();
        else if (field == u"events")
            t.events = orderedEvents(stringsOf(value, true));
        else if (field == u"updateColumns" && f.triggerColumns)
            t.updateColumns = stringsOf(value);
        else if (field == u"forEachRow" && f.triggerStatements)
            t.forEachRow = value.toBool();
        else if (field == u"when" && f.triggerWhen)
            t.when = value.toString();
        else if (field == u"body" && !f.triggerFunction)
            t.body = value.toString();
        else if (field == u"function" && f.triggerFunction)
            t.function = value.toString().trimmed();
        else if (field == u"functionArguments" && f.triggerFunction) {
            QStringList arguments;
            for (const QVariant &argument : listOf(value))
                arguments << argument.toString();
            t.functionArguments = arguments;
        } else if (field == u"enabled" && f.triggerEnable)
            t.enabled = value.toString().trimmed().toUpper();
        else if (field == u"oldTable" && f.triggerTransitionTables)
            t.oldTable = value.toString().trimmed();
        else if (field == u"newTable" && f.triggerTransitionTables)
            t.newTable = value.toString().trimmed();
        else if (field == u"comment" && f.triggerComments)
            t.comment = value.toString();
        else if (field == u"order" && f.triggerOrder)
            t.order = value.toString().trimmed().toUpper();
        else if (field == u"orderTrigger" && f.triggerOrder)
            t.orderTrigger = value.toString().trimmed();
        else if (field == u"definer" && f.triggerDefiner)
            t.definer = value.toString().trimmed();
        else
            return false;
        editsUpdated();
        return true;
    }
    if (m_eventBefore) {
        EventDef &e = m_eventAfter;
        if (field == u"name")
            e.name = value.toString().trimmed();
        else if (field == u"at")
            e.at = value.toString().trimmed();
        else if (field == u"interval")
            e.interval = value.toString().trimmed();
        else if (field == u"unit")
            e.unit = value.toString().trimmed().toUpper();
        else if (field == u"starts")
            e.starts = value.toString().trimmed();
        else if (field == u"ends")
            e.ends = value.toString().trimmed();
        else if (field == u"preserve")
            e.preserve = value.toBool();
        else if (field == u"status")
            e.status = value.toString().trimmed().toUpper();
        else if (field == u"comment")
            e.comment = value.toString();
        else if (field == u"definer")
            e.definer = value.toString().trimmed();
        else if (field == u"body")
            e.body = value.toString();
        else
            return false;
        editsUpdated();
        return true;
    }
    if (m_sequenceBefore) {
        SequenceDef &q = m_sequenceAfter;
        if (field == u"name")
            q.name = value.toString().trimmed();
        else if (field == u"dataType" && f.sequenceTypes)
            q.dataType = value.toString().trimmed().toLower();
        else if (field == u"start")
            q.start = value.toString().trimmed();
        else if (field == u"increment")
            q.increment = value.toString().trimmed();
        else if (field == u"minimum")
            q.minimum = value.toString().trimmed();
        else if (field == u"maximum")
            q.maximum = value.toString().trimmed();
        else if (field == u"cache")
            q.cache = value.toString().trimmed();
        else if (field == u"cycle")
            q.cycle = value.toBool();
        else if (field == u"ownedByTable" && f.sequenceOwner && !q.identity)
            q.ownedByTable = value.toString().trimmed();
        else if (field == u"ownedByColumn" && f.sequenceOwner && !q.identity)
            q.ownedByColumn = value.toString().trimmed();
        else if (field == u"comment")
            q.comment = value.toString();
        else
            return false;
        editsUpdated();
        return true;
    }
    if (m_extensionBefore) {
        ExtensionDef &e = m_extensionAfter;
        const QString text = value.toString().trimmed();
        if (field == u"name" && isCreating())
            e.name = text;
        else if (field == u"schema")
            e.schema = text;
        else if (field == u"version")
            e.version = text;
        else if (field == u"comment")
            e.comment = value.toString();
        else if (field == u"cascade" && isCreating())
            e.cascade = value.toBool();
        else
            return false;
        editsUpdated();
        return true;
    }
    if (m_typeBefore) {
        static const QStringList varieties{u"enum"_s, u"domain"_s, u"composite"_s, u"range"_s};
        TypeDef &t = m_typeAfter;
        const QString text = value.toString().trimmed();
        if (field == u"name")
            t.name = text;
        else if (field == u"variety" && isCreating() && varieties.contains(text))
            t.variety = text;
        else if (field == u"comment")
            t.comment = value.toString();
        else if (field == u"values")
            t.values = membersOf(value);
        else if (field == u"checks")
            t.checks = membersOf(value);
        else if (field == u"attributes")
            t.attributes = membersOf(value);
        else if (field == u"baseType")
            t.baseType = text;
        else if (field == u"defaultValue")
            t.defaultValue = text;
        else if (field == u"notNull")
            t.notNull = value.toBool();
        else if (field == u"collation")
            t.collation = text;
        else if (field == u"subtype")
            t.subtype = text;
        else if (field == u"subtypeOpClass")
            t.subtypeOpClass = text;
        else if (field == u"canonical")
            t.canonical = text;
        else if (field == u"subtypeDiff")
            t.subtypeDiff = text;
        else
            return false;
        editsUpdated();
        return true;
    }
    if (m_routineBefore) {
        RoutineDef &r = m_routineAfter;
        const bool function = r.kind == kind::Function;
        const bool options = f.routineOptions;
        const bool characteristics = f.routineCharacteristics;
        if (field == u"name")
            r.name = value.toString().trimmed();
        else if (field == u"arguments")
            r.arguments = argumentsOf(value, true);
        else if (field == u"returnType" && function)
            r.returnType = value.toString().trimmed();
        else if (field == u"returnsTable" && function && options)
            r.returnsTable = argumentsOf(value, false);
        else if (field == u"language" && options)
            r.language = value.toString().trimmed();
        else if (field == u"body")
            r.body = value.toString();
        else if (field == u"standardBody" && options)
            r.standardBody = value.toBool();
        else if (field == u"comment")
            r.comment = value.toString();
        else if (field == u"volatility" && options && function)
            r.volatility = value.toString().toUpper();
        else if (field == u"strict" && options && function)
            r.strict = value.toBool();
        else if (field == u"securityDefiner" && options)
            r.securityDefiner = value.toBool();
        else if (field == u"leakproof" && options && function)
            r.leakproof = value.toBool();
        else if (field == u"parallel" && options && function)
            r.parallel = value.toString().toUpper();
        else if (field == u"cost" && options && function)
            r.cost = value.toDouble();
        else if (field == u"rows" && options && function)
            r.rows = value.toDouble();
        else if (field == u"config" && options) {
            QStringList lines;
            for (const QVariant &line : listOf(value)) {
                if (!line.toString().trimmed().isEmpty())
                    lines << line.toString().trimmed();
            }
            r.config = lines;
        } else if (field == u"deterministic" && characteristics)
            r.deterministic = value.toBool();
        else if (field == u"dataAccess" && characteristics)
            r.dataAccess = value.toString().toUpper();
        else if (field == u"definer" && characteristics)
            r.definer = value.toString().trimmed();
        else if (field == u"sqlSecurity" && characteristics)
            r.sqlSecurity = value.toString().toUpper();
        else
            return false;
        editsUpdated();
        return true;
    }
    if (!m_before)
        return false;
    ViewDef &v = m_after;
    const bool matview = v.kind == kind::MaterializedView;
    if (matview
        && (field == u"checkOption" || field == u"securityBarrier" || field == u"securityInvoker"))
        return false;
    if (field == u"withData" && matview)
        v.withData = value.toBool();
    else if (field == u"tablespace" && matview)
        v.tablespace = value.toString().trimmed();
    else if (field == u"accessMethod" && matview)
        v.accessMethod = value.toString().trimmed();
    else if (field == u"name")
        v.name = value.toString().trimmed();
    else if (field == u"query")
        v.query = value.toString();
    else if (field == u"columnNames")
        v.columnNames = value.toStringList();
    else if (field == u"comment" && f.viewComments)
        v.comment = value.toString();
    else if (field == u"checkOption" && f.checkOption)
        v.checkOption = value.toString().toUpper();
    else if (field == u"securityBarrier" && f.securityBarrier)
        v.securityBarrier = value.toBool();
    else if (field == u"securityInvoker" && f.securityInvoker)
        v.securityInvoker = value.toBool();
    else if (field == u"algorithm" && f.algorithm)
        v.algorithm = value.toString().toUpper();
    else if (field == u"definer" && f.definer)
        v.definer = value.toString().trimmed();
    else if (field == u"sqlSecurity" && f.definer)
        v.sqlSecurity = value.toString().toUpper();
    else
        return false;
    editsUpdated();
    return true;
}

RoutineChange ObjectEditor::routineChange() const
{
    RoutineChange change;
    if (m_routineBefore)
        change.before = *m_routineBefore;
    // A new routine's `before` has the schema only: the dialects read an empty name as create.
    if (isCreating())
        change.before.name.clear();
    change.after = m_routineAfter;
    return change;
}

TriggerChange ObjectEditor::triggerChange() const
{
    TriggerChange change;
    if (m_triggerBefore)
        change.before = *m_triggerBefore;
    if (isCreating())
        change.before.name.clear();
    change.after = m_triggerAfter;
    return change;
}

EventChange ObjectEditor::eventChange() const
{
    EventChange change;
    if (m_eventBefore)
        change.before = *m_eventBefore;
    if (isCreating())
        change.before.name.clear();
    change.after = m_eventAfter;
    return change;
}

SequenceChange ObjectEditor::sequenceChange() const
{
    SequenceChange change;
    if (m_sequenceBefore)
        change.before = *m_sequenceBefore;
    if (isCreating())
        change.before.name.clear();
    change.after = m_sequenceAfter;
    return change;
}

TypeChange ObjectEditor::typeChange() const
{
    TypeChange change;
    if (m_typeBefore)
        change.before = *m_typeBefore;
    if (isCreating())
        change.before.name.clear();
    change.after = m_typeAfter;
    return change;
}

ExtensionChange ObjectEditor::extensionChange() const
{
    ExtensionChange change;
    if (m_extensionBefore)
        change.before = *m_extensionBefore;
    if (isCreating())
        change.before.name.clear();
    change.after = m_extensionAfter;
    return change;
}

RoleChange ObjectEditor::roleChange() const
{
    RoleChange change;
    if (m_roleBefore)
        change.before = *m_roleBefore;
    if (isCreating())
        change.before.name.clear();
    change.after = m_roleAfter;
    change.user = kind() == kind::User;
    change.features = m_accounts;
    return change;
}

bool ObjectEditor::isAccount() const
{
    return kind() == kind::Role || kind() == kind::User;
}

void ObjectEditor::setAccountChoices(const EditChoices &choices)
{
    m_users = choices.users;
    m_authPlugins = choices.authPlugins;
    m_accounts = choices.accounts;
    m_privileges = choices.privileges;
    m_privilegeObjects = choices.privilegeObjects;
    m_defaultPrivileges = choices.defaultPrivileges;
    // A new MySQL 8 role is an account too: from any host.
    if (isCreating() && kind() == kind::Role && m_accounts.roleHosts
        && m_roleAfter.host.isEmpty()) {
        m_roleAfter.host = u"%"_s;
        if (m_roleBefore)
            editsUpdated();
    }
}

QVariantMap ObjectEditor::privilegeKinds() const
{
    QVariantMap out;
    for (auto it = m_privileges.cbegin(); it != m_privileges.cend(); ++it)
        out.insert(it.key(), it.value());
    return out;
}

QVariantMap ObjectEditor::defaultPrivilegeKinds() const
{
    QVariantMap out;
    for (auto it = m_defaultPrivileges.cbegin(); it != m_defaultPrivileges.cend(); ++it)
        out.insert(it.key(), it.value());
    return out;
}

QVariantList ObjectEditor::privilegeObjects() const
{
    QVariantList out;
    out.reserve(m_privilegeObjects.size());
    for (const PrivilegeObject &o : m_privilegeObjects)
        out << privilegeObjectMap(o);
    return out;
}

QVariantMap ObjectEditor::accounts() const
{
    const Session *s = session();
    bool plain = false;
    if (s) {
        const QString host = s->info().params.host.trimmed().toLower();
        const bool local = host.isEmpty() || host == u"localhost" || host == u"127.0.0.1"
            || host == u"::1" || !s->info().params.socketPath.isEmpty();
        plain = !s->serverInfo().encrypted && !Session::usesTunnel(s->info()) && !local;
    }
    const AccountFeatures &f = m_accounts;
    return {{u"hosts"_s, f.hosts},
            {u"roles"_s, f.roles},
            {u"roleHosts"_s, f.roleHosts},
            {u"defaultRoles"_s, f.defaultRoles},
            {u"singleDefaultRole"_s, f.singleDefaultRole},
            {u"comments"_s, f.comments},
            {u"passwordLifetime"_s, f.passwordLifetime},
            {u"grantOptionPrivilege"_s, f.grantOptionPrivilege},
            {u"plainPassword"_s, plain}};
}

bool ObjectEditor::hasSecret() const
{
    return !m_handEdited && m_plan && m_plan->has_value()
        && std::ranges::any_of((*m_plan)->steps,
                               [](const DdlStep &step) { return !step.display.isEmpty(); });
}

ViewChange ObjectEditor::viewChange() const
{
    ViewChange change;
    if (m_before)
        change.before = *m_before;
    change.after = m_after;
    change.recreate = m_recreate;
    return change;
}

int ObjectEditor::changeCount() const
{
    if (m_handEdited)
        return 1;
    const QStringList fields = changed();
    return static_cast<int>(fields.size()) - (fields.contains(u"indexes"_s) ? 1 : 0)
        + indexChangeCount();
}

QStringList ObjectEditor::statements() const
{
    if (m_handEdited) {
        const IDialect *dia = dialect();
        QStringList out;
        if (dia) {
            for (const DdlStep &step : scriptPlan(*dia, m_handText, false).steps)
                out << step.sql;
        }
        return out;
    }
    // A password shows masked.
    QStringList out;
    if (m_plan && m_plan->has_value()) {
        for (const DdlStep &step : (*m_plan)->steps)
            out << step.shown();
    }
    return out;
}

QString ObjectEditor::previewError() const
{
    if (m_handEdited || !m_plan || m_plan->has_value() || changeCount() == 0)
        return {};
    return m_plan->error().message;
}

QStringList ObjectEditor::destructive() const
{
    QStringList out;
    if (m_handEdited || !m_plan || !m_plan->has_value())
        return out;
    for (const DdlStep &step : (*m_plan)->steps) {
        if (step.destructive)
            out << step.note;
    }
    return out;
}

bool ObjectEditor::isTransactional() const
{
    if (m_handEdited) {
        const Session *s = session();
        return s && s->driver() && s->driver()->capabilities().has(Capability::TransactionalDdl);
    }
    return m_plan && m_plan->has_value() && (*m_plan)->transactional;
}

QString ObjectEditor::ddl() const
{
    if (m_handEdited)
        return m_handText;
    const QStringList steps = statements();
    if (!steps.isEmpty())
        return statementText(steps);
    return m_createText;
}

void ObjectEditor::setDdl(const QString &text)
{
    if (!isLoaded() || m_applying || !lockReason().isEmpty())
        return;
    if (!m_handEdited && text == ddl())
        return;
    if (m_handEdited && text == m_handText)
        return;
    m_handEdited = true;
    m_handText = text;
    emit editsChanged();
}

void ObjectEditor::backToForm()
{
    if (!m_handEdited)
        return;
    m_handEdited = false;
    m_handText.clear();
    emit editsChanged();
}

void ObjectEditor::discard()
{
    if (m_applying)
        return;
    if (m_before)
        m_after = *m_before;
    if (m_routineBefore)
        m_routineAfter = *m_routineBefore;
    if (m_triggerBefore)
        m_triggerAfter = *m_triggerBefore;
    if (m_eventBefore)
        m_eventAfter = *m_eventBefore;
    if (m_sequenceBefore)
        m_sequenceAfter = *m_sequenceBefore;
    if (m_typeBefore)
        m_typeAfter = *m_typeBefore;
    if (m_extensionBefore)
        m_extensionAfter = *m_extensionBefore;
    if (m_roleBefore)
        m_roleAfter = *m_roleBefore;
    m_recreate = false;
    m_handEdited = false;
    m_handText.clear();
    resetIndexes();
    editsUpdated();
}

void ObjectEditor::editsUpdated()
{
    const IDialect *dia = dialect();
    m_plan.reset();
    if (dia && !changed().isEmpty()) {
        if (m_triggerBefore)
            m_plan = dia->triggerChanges(triggerChange());
        else if (m_eventBefore)
            m_plan = dia->eventChanges(eventChange());
        else if (m_sequenceBefore)
            m_plan = dia->sequenceChanges(sequenceChange());
        else if (m_typeBefore)
            m_plan = dia->typeChanges(typeChange());
        else if (m_extensionBefore)
            m_plan = dia->extensionChanges(extensionChange());
        else if (m_roleBefore)
            m_plan = dia->roleChanges(roleChange());
        else if (m_routineBefore)
            m_plan = dia->routineChanges(routineChange());
        else if (m_before)
            m_plan = dia->viewChanges(viewChange());
    }
    emit editsChanged();
}

void ObjectEditor::apply()
{
    Session *s = session();
    const IDialect *dia = dialect();
    if (m_applying || !s || !dia || !isLoaded() || !lockReason().isEmpty())
        return;
    DdlPlan plan;
    if (m_handEdited && m_roleBefore && m_handText.contains(maskedPassword)) {
        // The DDL tab only ever shows a password masked: running that would set it to •••.
        m_applyError = tr("The DDL holds a masked password (%1): type the password in the form, "
                          "or write it into the statement.")
                           .arg(maskedPassword);
        m_failedStatement.clear();
        emit applyStateChanged();
        return;
    }
    if (m_handEdited) {
        plan = scriptPlan(*dia, m_handText,
                          s->driver()->capabilities().has(Capability::TransactionalDdl));
    } else if (m_plan && m_plan->has_value()) {
        plan = **m_plan;
    }
    if (plan.steps.isEmpty())
        return;
    // A rename or a create moves the tab to the new name; a hand-typed script keeps the path
    // (its names aren't read back).
    ObjectPath newPath = m_path;
    bool resolve = false; // a PostgreSQL routine or trigger to find again
    if (!m_handEdited && !newPath.isRoot()) {
        if (m_triggerBefore) {
            // On another table: the path below a table follows it. A PostgreSQL trigger dropped
            // and created again has another OID: found again by its name on its table.
            const TriggerChange change = triggerChange();
            for (ObjectRef &part : newPath.parts) {
                if (part.kind == kind::Table && part.name != change.after.table) {
                    part.name = change.after.table;
                    part.oid.clear();
                }
            }
            newPath.parts.last().name = change.after.name;
            newPath.parts.last().oid.clear();
            resolve = true;
        } else if (m_eventBefore) {
            newPath.parts.last().name = m_eventAfter.name;
        } else if (m_sequenceBefore) {
            // ALTER SEQUENCE … RENAME TO keeps a PostgreSQL sequence's OID; a new one is found
            // by its name.
            newPath.parts.last().name = m_sequenceAfter.name;
            if (isCreating())
                newPath.parts.last().oid.clear();
        } else if (m_typeBefore) {
            // ALTER TYPE … RENAME TO keeps the OID, and so do the other changes but a range's
            // drop and create; the catalog finds a new one by its name.
            const TypeChange change = typeChange();
            const bool recreated = std::ranges::any_of(
                plan.steps, [](const DdlStep &step) { return step.sql.startsWith(u"DROP "_s); });
            newPath.parts.last().name = m_typeAfter.name;
            if (change.creates() || recreated)
                newPath.parts.last().oid.clear();
        } else if (m_extensionBefore) {
            // Extensions keep their name; a new one is found by its name.
            if (isCreating()) {
                newPath.parts.last().name = m_extensionAfter.name;
                newPath.parts.last().oid.clear();
            }
        } else if (m_roleBefore) {
            // ALTER ROLE … RENAME TO keeps the OID; a new role is found by its name (a MySQL
            // account by name@host).
            newPath.parts.last().name = accountName(m_roleAfter);
            if (isCreating())
                newPath.parts.last().oid.clear();
        } else if (m_routineBefore) {
            const RoutineChange change = routineChange();
            const bool signature = change.after.arguments != change.before.arguments
                || change.after.returnType != change.before.returnType
                || change.after.returnsTable != change.before.returnsTable;
            const bool overloads = dia->objectEditFeatures().routineOverloads;
            newPath.parts.last().name = change.after.name;
            // ALTER … RENAME TO keeps the OID; a drop and create, or a create, makes another.
            if (change.creates() || signature || !overloads) {
                newPath.parts.last().oid = overloads ? inputSignature(change.after) : QString();
                resolve = overloads;
            }
        } else if (const std::optional<ViewDef> &view = m_before;
                   view && m_after.name != view->name) {
            newPath.parts.last().name = m_after.name;
            newPath.parts.last().oid.clear();
        }
    }
    const QString database = m_path.find(kind::Database);
    QPointer<ObjectEditor> self(this);
    const auto finished = [self, database, newPath, resolve](const QString &error,
                                                             const QString &failed) {
        if (!self)
            return;
        Session *current = self->session();
        ConnectionWorker *worker
            = resolve && error.isEmpty() && current ? current->workerFor(database) : nullptr;
        if (!worker) {
            self->applyFinished(error, failed, newPath);
            return;
        }
        worker->runTask([self, worker, newPath](IConnection *c) {
            ObjectPath resolved = newPath;
            if (c && newPath.last().kind == kind::Trigger) {
                if (Result<TriggerDef> t = c->catalog().trigger(newPath); t && !t->oid.isEmpty())
                    resolved.parts.last().oid = t->oid;
            } else if (c) {
                if (Result<RoutineDef> r = c->catalog().routine(newPath); r && !r->oid.isEmpty())
                    resolved.parts.last().oid = r->oid;
            }
            QMetaObject::invokeMethod(
                worker,
                [self, resolved] {
                    if (self)
                        self->applyFinished({}, {}, resolved);
                },
                Qt::QueuedConnection);
        });
    };
    const bool started = runDdlPlan(s, database, plan, this, finished);
    if (!started)
        return;
    m_applying = true;
    m_applyError.clear();
    m_failedStatement.clear();
    emit applyStateChanged();
}

void ObjectEditor::applyFinished(const QString &error, const QString &failedSql,
                                 const ObjectPath &newPath)
{
    m_applying = false;
    if (!error.isEmpty()) {
        m_applyError = error;
        m_failedStatement = failedSql;
        emit applyStateChanged();
        return;
    }
    m_applyError.clear();
    m_failedStatement.clear();
    emit applyStateChanged();
    const ObjectPath parent = m_path.parent();
    if (newPath != m_path) {
        m_path = newPath;
        emit targetChanged();
    }
    // What was applied stands until the reload brings the server's own definition.
    if (m_triggerBefore) {
        if (!m_handEdited)
            m_triggerBefore = m_triggerAfter;
        else
            m_triggerAfter = *m_triggerBefore;
    } else if (m_eventBefore) {
        if (!m_handEdited)
            m_eventBefore = m_eventAfter;
        else
            m_eventAfter = *m_eventBefore;
    } else if (m_sequenceBefore) {
        if (!m_handEdited)
            m_sequenceBefore = m_sequenceAfter;
        else
            m_sequenceAfter = *m_sequenceBefore;
    } else if (m_typeBefore) {
        if (!m_handEdited) {
            // Each value, check and attribute is now there under its name.
            for (QList<TypeMember> *members :
                 {&m_typeAfter.values, &m_typeAfter.checks, &m_typeAfter.attributes}) {
                for (TypeMember &m : *members)
                    m.origin = m.name;
            }
            m_typeBefore = m_typeAfter;
        } else {
            m_typeAfter = *m_typeBefore;
        }
    } else if (m_extensionBefore) {
        if (!m_handEdited)
            m_extensionBefore = m_extensionAfter;
        else
            m_extensionAfter = *m_extensionBefore;
    } else if (m_roleBefore) {
        // The password is sent: it isn't kept, nor sent again with the next change.
        m_roleAfter.password.clear();
        if (!m_handEdited)
            m_roleBefore = m_roleAfter;
        else
            m_roleAfter = *m_roleBefore;
    } else if (m_routineBefore) {
        if (!m_handEdited)
            m_routineBefore = m_routineAfter;
        else
            m_routineAfter = *m_routineBefore;
    } else if (!m_handEdited || !m_before) {
        m_before = m_after;
    } else {
        m_after = *m_before;
    }
    m_recreate = false;
    m_handEdited = false;
    m_handText.clear();
    resetIndexes();
    editsUpdated();
    // The parent covers both names: the tree lists the object again, and this tab reloads.
    Session *s = session();
    CatalogCache *cache = s ? s->catalogFor(m_path.find(kind::Database)) : nullptr;
    if (cache && !parent.isRoot())
        cache->invalidate(parent);
    else
        start();
    emit applied(m_path.toVariant());
}

} // namespace owl::app
