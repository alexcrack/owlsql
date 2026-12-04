// SPDX-License-Identifier: GPL-3.0-or-later
#include "tablestructure.h"

#include "appcontext.h"
#include "owl/core/catalogcache.h"
#include "session.h"
#include "sessionmanager.h"

#include <QSet>

using namespace Qt::StringLiterals;

namespace owl::app {

TableStructure::TableStructure(QObject *parent)
    : TableStructure(AppContext::current()->sessionManager(), parent)
{ }

TableStructure::TableStructure(SessionManager *sessions, QObject *parent)
    : QObject(parent)
    , m_sessions(sessions)
{
    if (m_sessions)
        connect(m_sessions, &SessionManager::sessionStateChanged, this,
                &TableStructure::sessionStateChanged);
}

TableStructure::~TableStructure()
{
    QObject::disconnect(m_loaded);
    QObject::disconnect(m_failed);
    QObject::disconnect(m_invalidated);
}

void TableStructure::setSessionId(const QString &id)
{
    if (id == m_sessionId)
        return;
    m_sessionId = id;
    emit targetChanged();
    emit stateChanged(); // connected
    if (m_complete)
        start();
}

void TableStructure::setPath(const QVariantList &path)
{
    const ObjectPath p = ObjectPath::fromVariant(path);
    if (p == m_path)
        return;
    m_path = p;
    emit targetChanged();
    if (m_complete)
        start();
}

void TableStructure::componentComplete()
{
    m_complete = true;
    start();
}

Session *TableStructure::session() const
{
    return m_sessions && !m_sessionId.isEmpty() ? m_sessions->session(m_sessionId) : nullptr;
}

bool TableStructure::isConnected() const
{
    const Session *s = session();
    return s && s->state() == Session::State::Connected;
}

QString TableStructure::driverId() const
{
    const Session *s = session();
    return s ? s->info().driverId : QString();
}

void TableStructure::setLoading(bool loading)
{
    if (loading == m_loading)
        return;
    m_loading = loading;
    emit stateChanged();
}

void TableStructure::setError(const QString &message)
{
    if (message == m_error)
        return;
    m_error = message;
    emit stateChanged();
}

void TableStructure::sessionStateChanged(const QString &sessionId)
{
    if (sessionId != m_sessionId)
        return;
    emit stateChanged(); // connected
    const Session *s = session();
    if (s && s->state() == Session::State::Connected) {
        if (!m_def || !m_error.isEmpty())
            start(); // (re)connected
    } else {
        // The cache went with the connection: what is shown stays, marked disconnected.
        QObject::disconnect(m_loaded);
        QObject::disconnect(m_failed);
        QObject::disconnect(m_invalidated);
        m_ddlPending = false;
        setLoading(false);
    }
}

// Listens to the database's catalog cache: answers for this path, and invalidations that cover
// it (F5 in the tree, DDL run anywhere on the session) reload it.
void TableStructure::watch()
{
    QObject::disconnect(m_loaded);
    QObject::disconnect(m_failed);
    QObject::disconnect(m_invalidated);
    Session *s = session();
    CatalogCache *cache = s ? s->catalogFor(m_path.find(kind::Database)) : nullptr;
    if (!cache)
        return;
    m_loaded = connect(cache, &CatalogCache::loaded, this,
                       [this](CatalogCache::What what, const ObjectPath &path) {
                           if (path != m_path)
                               return;
                           if (what == CatalogCache::What::Table)
                               takeDefinition();
                           else if (what == CatalogCache::What::Ddl)
                               takeDdl();
                       });
    m_failed
        = connect(cache, &CatalogCache::loadFailed, this,
                  [this](CatalogCache::What what, const ObjectPath &path, const DbError &error) {
                      if (path != m_path)
                          return;
                      if (what == CatalogCache::What::Table) {
                          setLoading(false);
                          setError(error.toString());
                      } else if (what == CatalogCache::What::Ddl) {
                          m_ddlPending = false;
                          m_ddlError = error.toString();
                          emit ddlChanged();
                      }
                  });
    m_invalidated
        = connect(cache, &CatalogCache::invalidated, this, [this](const ObjectPath &path) {
              if (m_path.startsWith(path))
                  start();
          });
}

void TableStructure::start()
{
    Session *s = session();
    if (m_path.isRoot() || !s || s->state() != Session::State::Connected) {
        setLoading(false);
        return;
    }
    CatalogCache *cache = s->catalogFor(m_path.find(kind::Database));
    if (!cache) {
        setError(tr("The database's catalog is not available."));
        return;
    }
    watch();
    setError({});
    if (cache->table(m_path)) {
        takeDefinition();
    } else {
        setLoading(true);
        cache->loadTable(m_path);
    }
    if (cache->ddl(m_path)) {
        takeDdl();
    } else {
        m_ddlPending = true;
        cache->loadDdl(m_path);
    }
}

void TableStructure::reload()
{
    Session *s = session();
    CatalogCache *cache = s && s->state() == Session::State::Connected
        ? s->catalogFor(m_path.find(kind::Database))
        : nullptr;
    if (cache && !m_path.isRoot())
        cache->invalidate(m_path); // the invalidation starts the load
    else
        start();
}

void TableStructure::takeDefinition()
{
    Session *s = session();
    CatalogCache *cache = s ? s->catalogFor(m_path.find(kind::Database)) : nullptr;
    std::optional<TableDef> def = cache ? cache->table(m_path) : std::nullopt;
    setLoading(false);
    if (!def)
        return;
    m_def = std::move(def);
    emit definitionChanged();
}

void TableStructure::takeDdl()
{
    Session *s = session();
    CatalogCache *cache = s ? s->catalogFor(m_path.find(kind::Database)) : nullptr;
    const std::optional<QString> text = cache ? cache->ddl(m_path) : std::nullopt;
    m_ddlPending = false;
    if (!text)
        return;
    m_ddl = *text;
    m_ddlError.clear();
    emit ddlChanged();
}

QVariantMap TableStructure::table() const
{
    const std::optional<TableDef> &def = m_def;
    if (!def)
        return {};
    return {{u"schema"_s, def->schema},
            {u"name"_s, def->name},
            {u"kind"_s, def->kind},
            {u"comment"_s, def->comment},
            {u"options"_s, def->options}};
}

QVariantList TableStructure::columns() const
{
    const std::optional<TableDef> &def = m_def;
    if (!def)
        return {};
    QSet<QString> referencing;
    for (const ForeignKeyDef &fk : def->foreignKeys) {
        for (const QString &c : fk.columns)
            referencing.insert(c);
    }
    QVariantList out;
    out.reserve(def->columns.size());
    for (const ColumnDef &c : def->columns) {
        out << QVariantMap{{u"name"_s, c.name},
                           {u"type"_s, c.type},
                           {u"nullable"_s, c.nullable},
                           {u"defaultExpr"_s, c.defaultExpr},
                           {u"autoIncrement"_s, c.autoIncrement},
                           {u"generatedExpr"_s, c.generatedExpr},
                           {u"collation"_s, c.collation},
                           {u"comment"_s, c.comment},
                           {u"enumValues"_s, c.enumValues},
                           {u"primaryKey"_s, static_cast<int>(def->primaryKey.indexOf(c.name)) + 1},
                           {u"foreignKey"_s, referencing.contains(c.name)}};
    }
    return out;
}

// Every index, plus UNIQUE constraints the engine lists without one; the primary key first.
QVariantList TableStructure::indexes() const
{
    const std::optional<TableDef> &def = m_def;
    if (!def)
        return {};
    QSet<QString> uniqueNames;
    for (const ConstraintDef &u : def->uniques)
        uniqueNames.insert(u.name);
    QVariantList primary;
    QVariantList rest;
    QSet<QString> listed;
    for (const IndexDef &index : def->indexes) {
        const QString kindName = index.primary ? u"primary"_s
            : index.unique                     ? u"unique"_s
                                               : u"index"_s;
        listed.insert(index.name);
        const QVariantMap row{{u"name"_s, index.name},
                              {u"kind"_s, kindName},
                              {u"columns"_s, index.columns},
                              {u"method"_s, index.method},
                              {u"predicate"_s, index.predicate},
                              {u"definition"_s, index.definition},
                              {u"constraint"_s, uniqueNames.contains(index.name)}};
        (index.primary ? primary : rest) << row;
    }
    if (primary.isEmpty() && !def->primaryKey.isEmpty()) {
        primary << QVariantMap{{u"name"_s, def->primaryKeyName},
                               {u"kind"_s, u"primary"_s},
                               {u"columns"_s, def->primaryKey},
                               {u"constraint"_s, true}};
    }
    for (const ConstraintDef &u : def->uniques) {
        if (!listed.contains(u.name))
            rest << QVariantMap{{u"name"_s, u.name},
                                {u"kind"_s, u"unique"_s},
                                {u"columns"_s, u.columns},
                                {u"constraint"_s, true}};
    }
    return primary + rest;
}

QVariantList TableStructure::foreignKeys() const
{
    const std::optional<TableDef> &def = m_def;
    if (!def)
        return {};
    QVariantList out;
    for (const ForeignKeyDef &fk : def->foreignKeys) {
        out << QVariantMap{{u"name"_s, fk.name},
                           {u"columns"_s, fk.columns},
                           {u"refSchema"_s, fk.refSchema},
                           {u"refTable"_s, fk.refTable},
                           {u"refColumns"_s, fk.refColumns},
                           {u"onUpdate"_s, fk.onUpdate},
                           {u"onDelete"_s, fk.onDelete}};
    }
    return out;
}

QVariantList TableStructure::checks() const
{
    const std::optional<TableDef> &def = m_def;
    if (!def)
        return {};
    QVariantList out;
    for (const ConstraintDef &c : def->checks)
        out << QVariantMap{{u"name"_s, c.name}, {u"expression"_s, c.expression}};
    return out;
}

QVariantList TableStructure::triggers() const
{
    const std::optional<TableDef> &def = m_def;
    if (!def)
        return {};
    QVariantList out;
    for (const TriggerDef &t : def->triggers) {
        out << QVariantMap{{u"name"_s, t.name},
                           {u"timing"_s, t.timing},
                           {u"events"_s, t.events},
                           {u"definition"_s, t.definition}};
    }
    return out;
}

} // namespace owl::app
