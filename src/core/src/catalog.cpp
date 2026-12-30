// SPDX-License-Identifier: GPL-3.0-or-later
#include "owl/core/catalog.h"

#include "owl/core/catalogsupport.h"

#include <QHash>
#include <QHashFunctions>

namespace owl {

ObjectPath ObjectPath::child(ObjectRef ref) const
{
    ObjectPath p = *this;
    p.parts.append(std::move(ref));
    return p;
}

bool ObjectPath::startsWith(const ObjectPath &other) const
{
    if (other.parts.size() > parts.size())
        return false;
    for (qsizetype i = 0; i < other.parts.size(); ++i) {
        if (!(parts.at(i) == other.parts.at(i)))
            return false;
    }
    return true;
}

QString ObjectPath::find(QLatin1StringView kind) const
{
    for (const ObjectRef &r : parts) {
        if (r.kind == kind)
            return r.name;
    }
    return {};
}

QString ObjectPath::toString() const
{
    QStringList out;
    for (const ObjectRef &r : parts)
        out << r.kind + u':' + r.name + (r.oid.isEmpty() ? QString() : u'#' + r.oid);
    return out.join(u'/');
}

QVariantList ObjectPath::toVariant() const
{
    QVariantList out;
    for (const ObjectRef &r : parts) {
        QVariantMap m{{QStringLiteral("kind"), r.kind}, {QStringLiteral("name"), r.name}};
        if (!r.oid.isEmpty())
            m.insert(QStringLiteral("oid"), r.oid);
        out << m;
    }
    return out;
}

ObjectPath ObjectPath::fromVariant(const QVariant &value)
{
    ObjectPath path;
    const QVariantList list = value.toList();
    for (const QVariant &v : list) {
        const QVariantMap m = v.toMap();
        path.parts.append({.kind = m.value(QStringLiteral("kind")).toString(),
                           .name = m.value(QStringLiteral("name")).toString(),
                           .oid = m.value(QStringLiteral("oid")).toString()});
    }
    return path;
}

size_t qHash(const ObjectRef &ref, size_t seed)
{
    return qHashMulti(seed, ref.kind, ref.name, ref.oid);
}

size_t qHash(const ObjectPath &path, size_t seed)
{
    return qHashRange(path.parts.cbegin(), path.parts.cend(), seed);
}

const ColumnDef *TableDef::column(QStringView columnName) const
{
    for (const ColumnDef &c : columns) {
        if (c.name == columnName)
            return &c;
    }
    return nullptr;
}

bool TableDef::isConstraintIndex(const IndexDef &index) const
{
    if (index.primary)
        return true;
    for (const ConstraintDef &u : uniques) {
        if (u.name == index.name)
            return true;
    }
    return false;
}

QString iconFor(QAnyStringView kind, QAnyStringView detail)
{
    if (kind == kind::Database)
        return QStringLiteral("database");
    if (kind == kind::Schema)
        return QStringLiteral("schema");
    if (kind == kind::Group) {
        // The plural Tabler icon of the children when there is one, else their icon stacked
        // (the "stacked-" prefix is drawn by the icon provider).
        if (detail == group::Types)
            return QStringLiteral("box-multiple");
        if (detail == group::Columns)
            return QStringLiteral("columns");
        if (detail == group::Roles)
            return QStringLiteral("users");
        if (detail == group::Users)
            return QStringLiteral("user");
        static const QHash<QString, QLatin1StringView> childKind{
            {group::Tables, kind::Table},
            {group::Views, kind::View},
            {group::MaterializedViews, kind::MaterializedView},
            {group::Sequences, kind::Sequence},
            {group::Functions, kind::Function},
            {group::Procedures, kind::Procedure},
            {group::Extensions, kind::Extension},
            {group::Events, kind::Event},
            {group::Indexes, kind::Index},
            {group::Constraints, kind::Constraint},
            {group::Triggers, kind::Trigger},
        };
        const auto it = childKind.constFind(detail.toString());
        return it == childKind.cend() ? QStringLiteral("folder")
                                      : QStringLiteral("stacked-") + iconFor(*it);
    }
    if (kind == kind::Table)
        return QStringLiteral("table");
    if (kind == kind::View)
        return QStringLiteral("eye");
    if (kind == kind::MaterializedView)
        return QStringLiteral("table-shortcut");
    if (kind == kind::Sequence)
        return QStringLiteral("list-numbers");
    if (kind == kind::Function)
        return QStringLiteral("math-function");
    if (kind == kind::Procedure)
        return QStringLiteral("terminal-2");
    if (kind == kind::Type)
        return QStringLiteral("box");
    if (kind == kind::Extension)
        return QStringLiteral("puzzle");
    if (kind == kind::Event)
        return QStringLiteral("calendar-event");
    if (kind == kind::Role) // a role that can't log in is a group of users
        return detail == u"group" ? QStringLiteral("users") : QStringLiteral("user");
    if (kind == kind::User)
        return QStringLiteral("user");
    if (kind == kind::Column)
        return detail == u"primary" ? QStringLiteral("key") : QStringLiteral("table-column");
    if (kind == kind::Index)
        return QStringLiteral("list-details");
    if (kind == kind::Trigger)
        return QStringLiteral("bolt");
    if (kind == kind::Constraint) {
        if (detail == u"primary")
            return QStringLiteral("key");
        if (detail == u"foreign")
            return QStringLiteral("link");
        if (detail == u"unique")
            return QStringLiteral("fingerprint");
        if (detail == u"check")
            return QStringLiteral("circle-check");
        return QStringLiteral("lock");
    }
    return QStringLiteral("file-text");
}

ObjectNode groupNode(QLatin1StringView group, bool hasChildren)
{
    ObjectNode n;
    n.ref = {.kind = kind::Group, .name = group, .oid = {}};
    // Display names are translated in the UI layer; this is the fallback.
    QString title = group;
    if (group == group::MaterializedViews)
        title = QStringLiteral("materialized views");
    title[0] = title.at(0).toUpper();
    n.displayName = title;
    n.icon = iconFor(kind::Group, group);
    n.hasChildren = hasChildren;
    return n;
}

namespace {

bool searchedByDefault(const ColumnDef &c)
{
    return c.kind == ValueKind::Text || c.kind == ValueKind::Json || c.kind == ValueKind::Uuid
        || !c.enumValues.isEmpty();
}

// Collects the tables, views and materialized views below `path` (schemas, databases and their
// groups walked; system ones skipped).
Result<void> collectSearchTables(ICatalog &catalog, const ObjectPath &path, int depth,
                                 QList<SearchTable> &out)
{
    if (depth > 4)
        return {};
    Result<QList<ObjectNode>> nodes = catalog.children(path);
    if (!nodes)
        return fail(nodes.error());
    for (const ObjectNode &n : *nodes) {
        if (n.isSystem)
            continue;
        const ObjectPath child = path.child(n.ref);
        if (n.ref.kind == kind::Table || n.ref.kind == kind::View
            || n.ref.kind == kind::MaterializedView) {
            Result<TableDef> def = catalog.table(child);
            if (!def)
                return fail(def.error());
            SearchTable t{.path = child, .kind = n.ref.kind, .columns = {}};
            for (const ColumnDef &c : def->columns) {
                if (c.kind == ValueKind::Bytes)
                    continue;
                t.columns.append({.name = c.name,
                                  .type = c.type,
                                  .kind = c.kind,
                                  .textLike = searchedByDefault(c)});
            }
            out.append(std::move(t));
        } else if (n.ref.kind == kind::Schema || n.ref.kind == kind::Database
                   || (n.ref.kind == kind::Group
                       && (n.ref.name == group::Tables || n.ref.name == group::Views
                           || n.ref.name == group::MaterializedViews))) {
            if (Result<void> ok = collectSearchTables(catalog, child, depth + 1, out); !ok)
                return ok;
        }
    }
    return {};
}

} // namespace

Result<QList<SearchTable>> ICatalog::searchableColumns(const ObjectPath &container)
{
    QList<SearchTable> out;
    if (Result<void> ok = collectSearchTables(*this, container, 0, out); !ok)
        return fail(ok.error());
    catalog::sortSearchTables(out);
    return out;
}

Result<QList<TableDef>> ICatalog::tables(const ObjectPath &container)
{
    QList<TableDef> out;
    Result<QList<ObjectNode>> groups = children(container);
    if (!groups)
        return fail(groups.error());
    for (const ObjectNode &g : *groups) {
        if (g.ref.kind != kind::Group
            || (g.ref.name != group::Tables && g.ref.name != group::Views
                && g.ref.name != group::MaterializedViews))
            continue;
        const ObjectPath groupPath = container.child(g.ref);
        Result<QList<ObjectNode>> nodes = children(groupPath);
        if (!nodes)
            return fail(nodes.error());
        for (const ObjectNode &n : *nodes) {
            if (n.isSystem)
                continue;
            Result<TableDef> def = table(groupPath.child(n.ref));
            if (!def)
                return fail(def.error());
            out.append(std::move(*def));
        }
    }
    return out;
}

Result<ViewDef> ICatalog::view(const ObjectPath &path)
{
    (void)path;
    return fail(DbError::Category::Unsupported,
                QStringLiteral("Editing views is not available for this engine."));
}

Result<RoutineDef> ICatalog::routine(const ObjectPath &path)
{
    (void)path;
    return fail(DbError::Category::Unsupported,
                QStringLiteral("Editing functions and procedures is not available for this "
                               "engine."));
}

Result<TriggerDef> ICatalog::trigger(const ObjectPath &path)
{
    (void)path;
    return fail(DbError::Category::Unsupported,
                QStringLiteral("Editing triggers is not available for this engine."));
}

Result<EventDef> ICatalog::event(const ObjectPath &path)
{
    (void)path;
    return fail(DbError::Category::Unsupported,
                QStringLiteral("Events are not available for this engine."));
}

Result<SequenceDef> ICatalog::sequence(const ObjectPath &path)
{
    (void)path;
    return fail(DbError::Category::Unsupported,
                QStringLiteral("Sequences are not available for this engine."));
}

Result<TypeDef> ICatalog::type(const ObjectPath &path)
{
    (void)path;
    return fail(DbError::Category::Unsupported,
                QStringLiteral("Types are not available for this engine."));
}

Result<ExtensionDef> ICatalog::extension(const ObjectPath &path)
{
    (void)path;
    return fail(DbError::Category::Unsupported,
                QStringLiteral("Extensions are not available for this engine."));
}

QString accountName(const RoleDef &role)
{
    return role.host.isEmpty() ? role.name : role.name + u'@' + role.host;
}

std::pair<QString, QString> splitAccountName(const QString &account)
{
    const qsizetype at = account.lastIndexOf(u'@');
    if (at < 0)
        return {account, QString()};
    return {account.left(at), account.mid(at + 1)};
}

Result<RoleDef> ICatalog::role(const ObjectPath &path)
{
    (void)path;
    return fail(DbError::Category::Unsupported,
                QStringLiteral("Roles are not available for this engine."));
}

Result<QList<DependencyDef>> ICatalog::dependencies(const ObjectPath &path)
{
    (void)path;
    return fail(DbError::Category::Unsupported,
                QStringLiteral("This engine doesn't report dependencies."));
}

} // namespace owl
