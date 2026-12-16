// SPDX-License-Identifier: GPL-3.0-or-later
#include "completionsource.h"

#include "owl/core/catalog.h"
#include "owl/core/fuzzymatch.h"

using namespace Qt::StringLiterals;

namespace owl::app {

namespace {

const QList<QLatin1StringView> &objectGroups()
{
    static const QList<QLatin1StringView> groups{group::Tables, group::Views,
                                                 group::MaterializedViews};
    return groups;
}

} // namespace

CatalogCompletionSource::CatalogCompletionSource(CatalogCache *cache, QString database)
    : m_cache(cache)
    , m_database(std::move(database))
{ }

QString CatalogCompletionSource::key(CatalogCache::What what, const ObjectPath &path)
{
    return QString::number(int(what)) + u'|' + path.toString();
}

void CatalogCompletionSource::noteFailed(CatalogCache::What what, const ObjectPath &path)
{
    m_failed.insert(key(what, path));
}

// The editor's database among the root's: by name, else the connection's own ("current"), else
// the first (SQLite's main, whose session names a file).
std::optional<ObjectPath> CatalogCompletionSource::databasePath() const
{
    if (!m_cache)
        return std::nullopt;
    const std::optional<QList<ObjectNode>> roots = m_cache->children({});
    if (!roots)
        return std::nullopt;
    const ObjectNode *found = nullptr;
    for (const ObjectNode &n : *roots) {
        if (n.ref.kind == kind::Database && n.ref.name == m_database)
            found = &n;
    }
    for (const ObjectNode &n : *roots) {
        if (!found && n.ref.kind == kind::Database && n.badges.value(u"current"_s).toBool())
            found = &n;
    }
    for (const ObjectNode &n : *roots) {
        if (!found && n.ref.kind == kind::Database)
            found = &n;
    }
    if (!found)
        return ObjectPath{};
    return ObjectPath{}.child(found->ref);
}

std::optional<bool> CatalogCompletionSource::hasSchemas() const
{
    const std::optional<ObjectPath> db = databasePath();
    if (!db)
        return std::nullopt;
    if (db->isRoot())
        return false;
    const std::optional<QList<ObjectNode>> children = m_cache->children(*db);
    if (!children)
        return std::nullopt;
    return std::ranges::any_of(*children,
                               [](const ObjectNode &n) { return n.ref.kind == kind::Schema; });
}

std::optional<QStringList> CatalogCompletionSource::schemas() const
{
    const std::optional<bool> schemaBased = hasSchemas();
    const std::optional<ObjectPath> db = databasePath(); // known whenever schemaBased is
    if (!schemaBased || !db)
        return std::nullopt;
    const std::optional<QList<ObjectNode>> nodes
        = *schemaBased ? m_cache->children(*db) : m_cache->children({});
    if (!nodes)
        return std::nullopt;
    QStringList out;
    const QLatin1StringView wanted = *schemaBased ? kind::Schema : kind::Database;
    for (const ObjectNode &n : *nodes) {
        if (n.ref.kind == wanted)
            out << n.ref.name;
    }
    return out;
}

std::optional<QStringList> CatalogCompletionSource::defaultSchemas() const
{
    const std::optional<ObjectPath> db = databasePath();
    if (!db)
        return std::nullopt;
    if (db->isRoot())
        return QStringList{};
    std::optional<QStringList> defaults = m_cache->defaultSchemas(*db);
    if (!defaults)
        return m_failed.contains(key(CatalogCache::What::DefaultSchemas, *db))
            ? std::optional(QStringList{db->last().name})
            : std::nullopt;
    if (defaults->isEmpty()) // the engine has no search path: the database itself
        return QStringList{db->last().name};
    return defaults;
}

std::optional<ObjectPath> CatalogCompletionSource::containerOf(const QString &schema) const
{
    const std::optional<bool> schemaBased = hasSchemas();
    const std::optional<ObjectPath> db = databasePath(); // known whenever schemaBased is
    if (!schemaBased || !db)
        return std::nullopt;
    const std::optional<QList<ObjectNode>> nodes
        = *schemaBased ? m_cache->children(*db) : m_cache->children({});
    if (!nodes)
        return std::nullopt;
    const QLatin1StringView wanted = *schemaBased ? kind::Schema : kind::Database;
    for (const ObjectNode &n : *nodes) {
        if (n.ref.kind == wanted && n.ref.name.compare(schema, Qt::CaseInsensitive) == 0)
            return (*schemaBased ? *db : ObjectPath{}).child(n.ref);
    }
    return ObjectPath{}; // no such schema
}

std::optional<QList<CatalogCompletionSource::Located>>
CatalogCompletionSource::located(const QString &schema) const
{
    const std::optional<ObjectPath> container = containerOf(schema);
    if (!container)
        return std::nullopt;
    if (container->isRoot())
        return QList<Located>{};
    const std::optional<QList<ObjectNode>> groups = m_cache->children(*container);
    if (!groups) {
        if (m_failed.contains(key(CatalogCache::What::Children, *container)))
            return QList<Located>{};
        return std::nullopt;
    }
    QList<Located> out;
    for (const ObjectNode &g : *groups) {
        if (g.ref.kind != kind::Group || !objectGroups().contains(g.ref.name))
            continue;
        const ObjectPath groupPath = container->child(g.ref);
        const std::optional<QList<ObjectNode>> objects = m_cache->children(groupPath);
        if (!objects) {
            if (m_failed.contains(key(CatalogCache::What::Children, groupPath)))
                continue;
            return std::nullopt;
        }
        for (const ObjectNode &o : *objects) {
            out.append(
                {.object
                 = {.schema = container->last().name, .name = o.ref.name, .kind = o.ref.kind},
                 .path = groupPath.child(o.ref)});
        }
    }
    return out;
}

std::optional<QList<CompletionObject>> CatalogCompletionSource::objects(const QString &schema) const
{
    const std::optional<QList<Located>> all = located(schema);
    if (!all)
        return std::nullopt;
    QList<CompletionObject> out;
    out.reserve(all->size());
    for (const Located &l : *all)
        out << l.object;
    return out;
}

std::optional<TableDef> CatalogCompletionSource::tableOf(const CompletionObject &object) const
{
    const std::optional<QList<Located>> all = located(object.schema);
    if (!all)
        return std::nullopt;
    for (const Located &l : *all) {
        if (l.object != object)
            continue;
        std::optional<TableDef> table = m_cache->table(l.path);
        if (!table && m_failed.contains(key(CatalogCache::What::Table, l.path)))
            return TableDef{};
        return table;
    }
    return TableDef{};
}

std::optional<QList<CompletionColumn>>
CatalogCompletionSource::columns(const CompletionObject &object) const
{
    const std::optional<TableDef> table = tableOf(object);
    if (!table)
        return std::nullopt;
    QList<CompletionColumn> out;
    out.reserve(table->columns.size());
    for (const ColumnDef &c : table->columns)
        out.append({.name = c.name, .type = c.type, .comment = c.comment});
    return out;
}

std::optional<QList<CompletionForeignKey>>
CatalogCompletionSource::foreignKeys(const CompletionObject &object) const
{
    const std::optional<TableDef> table = tableOf(object);
    if (!table)
        return std::nullopt;
    QList<CompletionForeignKey> out;
    out.reserve(table->foreignKeys.size());
    for (const ForeignKeyDef &fk : table->foreignKeys) {
        // SQLite's keys name no schema: the table's own database.
        const QString schema = fk.refSchema.isEmpty() ? object.schema : fk.refSchema;
        out.append({.name = fk.name,
                    .columns = fk.columns,
                    .target = {.schema = schema, .name = fk.refTable, .kind = QString(kind::Table)},
                    .targetColumns = fk.refColumns});
    }
    return out;
}

std::optional<ObjectPath> CatalogCompletionSource::functionsGroup(const QString &schema) const
{
    const std::optional<ObjectPath> container = containerOf(schema);
    if (!container)
        return std::nullopt;
    if (container->isRoot())
        return ObjectPath{};
    const std::optional<QList<ObjectNode>> groups = m_cache->children(*container);
    if (!groups) {
        if (m_failed.contains(key(CatalogCache::What::Children, *container)))
            return ObjectPath{};
        return std::nullopt;
    }
    for (const ObjectNode &g : *groups) {
        if (g.ref.kind == kind::Group && g.ref.name == group::Functions)
            return container->child(g.ref);
    }
    return ObjectPath{}; // SQLite: no functions
}

// PostgreSQL's nodes show "name(arguments)" and say what they return; MySQL's name them only.
std::optional<QList<CompletionFunction>>
CatalogCompletionSource::functions(const QString &schema) const
{
    const std::optional<ObjectPath> group = functionsGroup(schema);
    if (!group)
        return std::nullopt;
    if (group->isRoot())
        return QList<CompletionFunction>{};
    const std::optional<QList<ObjectNode>> nodes = m_cache->children(*group);
    if (!nodes) {
        if (m_failed.contains(key(CatalogCache::What::Children, *group)))
            return QList<CompletionFunction>{};
        return std::nullopt;
    }
    QList<CompletionFunction> out;
    out.reserve(nodes->size());
    for (const ObjectNode &n : *nodes) {
        if (n.ref.kind != kind::Function)
            continue;
        const QString &shown = n.displayName;
        const qsizetype open = shown.indexOf(u'(');
        const bool known = open > 0 && shown.endsWith(u')');
        out.append({.name = n.ref.name,
                    .arguments = known ? shown.mid(open + 1, shown.size() - open - 2) : QString(),
                    .returns = n.badges.value(u"returns"_s).toString(),
                    .description = n.badges.value(u"comment"_s).toString(),
                    .bare = false,
                    .argumentsKnown = known});
    }
    return out;
}

// A search for "in" answers "inv", "invoi"… too (their matches are among its), unless it was cut
// short at the limit: then the longer text is searched.
std::optional<QList<CompletionObject>> CatalogCompletionSource::search(const QString &text) const
{
    if (!m_cache || text.size() < 2)
        return QList<CompletionObject>{};
    if (m_failed.contains(key(CatalogCache::What::Search, {})))
        return QList<CompletionObject>{};
    const QString wanted = text.toLower();
    for (qsizetype n = wanted.size(); n >= 2; --n) {
        const QString prefix = wanted.left(n);
        const std::optional<QList<FoundObject>> found = m_cache->found(prefix);
        if (!found)
            continue;
        if (n < wanted.size() && found->size() >= CatalogCache::SearchLimit)
            return std::nullopt;
        QList<CompletionObject> out;
        for (const FoundObject &f : *found) {
            if (f.path.isRoot() || !fuzzyMatch(wanted, f.path.last().name))
                continue;
            QString schema = f.path.find(kind::Schema);
            if (schema.isEmpty())
                schema = f.path.find(kind::Database);
            out.append({.schema = schema, .name = f.path.last().name, .kind = f.path.last().kind});
        }
        return out;
    }
    return std::nullopt;
}

bool CatalogCompletionSource::ensureChildren(const ObjectPath &path)
{
    if (m_cache->children(path))
        return true;
    if (!m_failed.contains(key(CatalogCache::What::Children, path)))
        m_cache->loadChildren(path); // a no-op while it loads
    return false;
}

bool CatalogCompletionSource::loadContainer(const QString &schema)
{
    if (!ensureChildren({}))
        return false;
    const std::optional<ObjectPath> db = databasePath();
    if (!db || (!db->isRoot() && !ensureChildren(*db)))
        return false;
    const std::optional<ObjectPath> container = containerOf(schema);
    return container && !container->isRoot() && ensureChildren(*container);
}

// The next piece `schema`'s objects need: the root, the database's children, the schema's groups,
// each group's objects.
void CatalogCompletionSource::loadObjects(const QString &schema)
{
    if (!loadContainer(schema))
        return;
    const std::optional<ObjectPath> container = containerOf(schema);
    if (!container)
        return;
    for (const ObjectNode &g : m_cache->children(*container).value_or(QList<ObjectNode>{})) {
        if (g.ref.kind == kind::Group && objectGroups().contains(g.ref.name))
            ensureChildren(container->child(g.ref));
    }
}

void CatalogCompletionSource::load(const QList<CompletionNeed> &needs)
{
    if (!m_cache)
        return;
    for (const CompletionNeed &n : needs) {
        switch (n.what) {
        case CompletionNeed::What::Schemas:
            if (ensureChildren({})) {
                if (const std::optional<ObjectPath> db = databasePath(); db && !db->isRoot())
                    ensureChildren(*db);
            }
            break;
        case CompletionNeed::What::DefaultSchemas:
            if (ensureChildren({})) {
                const std::optional<ObjectPath> db = databasePath();
                if (db && !db->isRoot() && !m_cache->defaultSchemas(*db)
                    && !m_failed.contains(key(CatalogCache::What::DefaultSchemas, *db)))
                    m_cache->loadDefaultSchemas(*db);
            }
            break;
        case CompletionNeed::What::Objects:
            loadObjects(n.schema);
            break;
        case CompletionNeed::What::Columns: {
            loadObjects(n.schema);
            const std::optional<QList<Located>> all = located(n.schema);
            for (const Located &l : all.value_or(QList<Located>{})) {
                if (l.object.name == n.name && !m_cache->table(l.path)
                    && !m_failed.contains(key(CatalogCache::What::Table, l.path)))
                    m_cache->loadTable(l.path);
            }
            break;
        }
        case CompletionNeed::What::Search:
            if (!m_failed.contains(key(CatalogCache::What::Search, {})) && n.name.size() >= 2)
                m_cache->loadSearch(n.name.toLower());
            break;
        case CompletionNeed::What::Functions:
            if (loadContainer(n.schema)) {
                if (const std::optional<ObjectPath> group = functionsGroup(n.schema);
                    group && !group->isRoot())
                    ensureChildren(*group);
            }
            break;
        }
    }
}

} // namespace owl::app
