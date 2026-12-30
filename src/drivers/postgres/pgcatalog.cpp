// SPDX-License-Identifier: GPL-3.0-or-later
#include "pgcatalog.h"

#include "owl/core/catalogsupport.h"
#include "pgdialect.h"
#include "pgvalues.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>

#include <algorithm>
#include <array>
#include <tuple>
#include <utility>

namespace owl::postgres {

using catalog::boolean;
using catalog::integer;
using catalog::query;
using catalog::Row;
using catalog::text;

namespace {

const PgDialect &dialect()
{
    static const PgDialect d;
    return d;
}

// The privileges each kind of object takes, in GRANT's order (decision 268); MAINTAIN from
// PostgreSQL 17.
QStringList privilegesOf(const QString &of, bool maintain)
{
    if (of == kind::Database)
        return {QStringLiteral("CREATE"), QStringLiteral("CONNECT"), QStringLiteral("TEMPORARY")};
    if (of == kind::Schema || of == u"schemas")
        return {QStringLiteral("USAGE"), QStringLiteral("CREATE")};
    if (of == kind::Table || of == kind::View || of == kind::MaterializedView || of == u"tables") {
        QStringList out{QStringLiteral("SELECT"),   QStringLiteral("INSERT"),
                        QStringLiteral("UPDATE"),   QStringLiteral("DELETE"),
                        QStringLiteral("TRUNCATE"), QStringLiteral("REFERENCES"),
                        QStringLiteral("TRIGGER")};
        if (maintain)
            out << QStringLiteral("MAINTAIN");
        return out;
    }
    if (of == kind::Sequence || of == u"sequences")
        return {QStringLiteral("USAGE"), QStringLiteral("SELECT"), QStringLiteral("UPDATE")};
    if (of == kind::Function || of == kind::Procedure || of == u"functions")
        return {QStringLiteral("EXECUTE")};
    if (of == u"types")
        return {QStringLiteral("USAGE")};
    return {};
}

// Each object's (or default's) privileges in that order, the objects as read.
template<typename Item>
void sortPrivileges(QList<Item> &items, auto keyOf, auto kindOf)
{
    QList<decltype(keyOf(items.first()))> keys;
    for (const Item &i : std::as_const(items)) {
        if (!keys.contains(keyOf(i)))
            keys << keyOf(i);
    }
    std::ranges::stable_sort(items, {}, [&](const Item &i) {
        return std::pair(keys.indexOf(keyOf(i)),
                         privilegesOf(kindOf(i), true).indexOf(i.privilege));
    });
}

QString literal(const QString &s)
{
    return dialect().quoteLiteral(Value::text(s));
}

QStringList strings(const Value &v)
{
    QStringList out;
    for (const Value &e : v.toArray())
        out << text(e);
    return out;
}

ObjectNode node(QLatin1StringView kind, const QString &name, const QString &oid, bool hasChildren,
                QStringView iconDetail = {})
{
    ObjectNode n;
    n.ref = {.kind = kind, .name = name, .oid = oid};
    n.displayName = name;
    n.icon = iconFor(kind, iconDetail);
    n.hasChildren = hasChildren;
    return n;
}

void addComment(ObjectNode &n, const Value &comment)
{
    if (const QString c = text(comment); !c.isEmpty())
        n.badges.insert(QStringLiteral("comment"), c);
}

DbError badPath(const ObjectPath &path)
{
    DbError e;
    e.category = DbError::Category::Unsupported;
    e.message = QStringLiteral("No catalog entry for %1").arg(path.toString());
    return e;
}

QString fkAction(const QString &code)
{
    if (code == u"c")
        return QStringLiteral("CASCADE");
    if (code == u"n")
        return QStringLiteral("SET NULL");
    if (code == u"d")
        return QStringLiteral("SET DEFAULT");
    if (code == u"r")
        return QStringLiteral("RESTRICT");
    return QStringLiteral("NO ACTION");
}

// pg_trigger.tgtype bits (src/include/catalog/pg_trigger.h).
void decodeTriggerType(qint64 type, TriggerDef &t)
{
    t.timing = (type & 64) ? QStringLiteral("INSTEAD OF")
        : (type & 2)       ? QStringLiteral("BEFORE")
                           : QStringLiteral("AFTER");
    if (type & 4)
        t.events << QStringLiteral("INSERT");
    if (type & 16)
        t.events << QStringLiteral("UPDATE");
    if (type & 8)
        t.events << QStringLiteral("DELETE");
    if (type & 32)
        t.events << QStringLiteral("TRUNCATE");
}

// Relation kinds per group, and the node kind they become.
struct RelationGroup
{
    QLatin1StringView group;
    const char *relkinds;
    QLatin1StringView kind;
};
constexpr std::array relationGroups{
    RelationGroup{.group = group::Tables, .relkinds = "'r','p'", .kind = kind::Table},
    RelationGroup{.group = group::Views, .relkinds = "'v'", .kind = kind::View},
    RelationGroup{
        .group = group::MaterializedViews, .relkinds = "'m'", .kind = kind::MaterializedView},
    RelationGroup{.group = group::Sequences, .relkinds = "'S'", .kind = kind::Sequence},
};

} // namespace

QString PgCatalog::ident(const QString &name)
{
    if (m_keywords.isEmpty()) {
        auto rows = query(m_conn,
                          QStringLiteral("SELECT word FROM pg_catalog.pg_get_keywords() "
                                         "WHERE catcode <> 'U'"));
        if (rows) {
            for (const Row &r : *rows)
                m_keywords.insert(text(r.at(0)));
        }
        if (m_keywords.isEmpty())
            m_keywords.insert(QStringLiteral("select")); // not loaded: never ask again
    }
    static const QRegularExpression plain(QStringLiteral("^[a-z_][a-z0-9_$]*$"));
    if (plain.match(name).hasMatch() && !m_keywords.contains(name))
        return name;
    return dialect().quoteIdentifier(name);
}

Result<void> PgCatalog::checkDatabase(const ObjectPath &path)
{
    if (m_currentDatabase.isEmpty()) {
        auto r = query(m_conn, QStringLiteral("SELECT current_database()"));
        if (!r)
            return fail(r.error());
        m_currentDatabase = text(r->value(0).value(0));
    }
    const QString db = path.find(kind::Database);
    if (!db.isEmpty() && db != m_currentDatabase) {
        DbError e;
        e.category = DbError::Category::Unsupported;
        e.message = QStringLiteral("Database \"%1\" needs its own connection (this one is "
                                   "connected to \"%2\")")
                        .arg(db, m_currentDatabase);
        return fail(e);
    }
    return {};
}

Result<QList<ObjectNode>> PgCatalog::children(const ObjectPath &path)
{
    if (Result<void> ok = checkDatabase(path); !ok)
        return fail(ok.error());
    QList<ObjectNode> out;

    if (path.isRoot()) {
        auto rows
            = query(m_conn,
                    QStringLiteral("SELECT datname, oid, shobj_description(oid, 'pg_database') "
                                   "FROM pg_catalog.pg_database "
                                   "WHERE NOT datistemplate AND datallowconn ORDER BY datname"));
        if (!rows)
            return fail(rows.error());
        for (const Row &r : *rows) {
            ObjectNode n = node(kind::Database, text(r.at(0)), text(r.at(1)), true);
            addComment(n, r.at(2));
            if (n.ref.name == m_currentDatabase)
                n.badges.insert(QStringLiteral("current"), true);
            out.append(n);
        }
        out.append(groupNode(group::Roles)); // the server's, after its databases
        return out;
    }

    if (path.depth() == 1 && path.last().kind == kind::Group && path.last().name == group::Roles) {
        // The predefined roles (pg_monitor…) aren't listed: they can't be changed.
        auto rows = query(m_conn,
                          QStringLiteral("SELECT rolname, oid, rolcanlogin, "
                                         "pg_catalog.shobj_description(oid, 'pg_authid') "
                                         "FROM pg_catalog.pg_roles WHERE rolname !~ '^pg_' "
                                         "ORDER BY rolname COLLATE \"C\""));
        if (!rows)
            return fail(rows.error());
        for (const Row &r : *rows) {
            const bool login = boolean(r.at(2));
            ObjectNode n = node(kind::Role, text(r.at(0)), text(r.at(1)), false,
                                login ? QStringView() : u"group");
            if (login)
                n.badges.insert(QStringLiteral("login"), true);
            addComment(n, r.at(3));
            out.append(n);
        }
        return out;
    }

    const ObjectRef &last = path.last();
    if (path.depth() == 1) { // a database: its schemas, then the extensions group
        auto rows = query(
            m_conn,
            QStringLiteral("SELECT nspname, oid, obj_description(oid, 'pg_namespace') "
                           "FROM pg_catalog.pg_namespace "
                           "WHERE nspname !~ '^pg_toast' AND nspname !~ '^pg_temp_' "
                           "ORDER BY nspname IN ('pg_catalog', 'information_schema'), nspname"));
        if (!rows)
            return fail(rows.error());
        for (const Row &r : *rows) {
            ObjectNode n = node(kind::Schema, text(r.at(0)), text(r.at(1)), true);
            n.isSystem = n.ref.name == u"pg_catalog" || n.ref.name == u"information_schema";
            addComment(n, r.at(2));
            out.append(n);
        }
        out.append(groupNode(group::Extensions));
        return out;
    }

    if (path.depth() == 2 && last.kind == kind::Group && last.name == group::Extensions) {
        auto rows = query(m_conn,
                          QStringLiteral("SELECT e.extname, e.oid, e.extversion, n.nspname "
                                         "FROM pg_catalog.pg_extension e "
                                         "JOIN pg_catalog.pg_namespace n ON n.oid = e.extnamespace "
                                         "ORDER BY e.extname"));
        if (!rows)
            return fail(rows.error());
        for (const Row &r : *rows) {
            ObjectNode n = node(kind::Extension, text(r.at(0)), text(r.at(1)), false);
            n.badges.insert(QStringLiteral("version"), text(r.at(2)));
            n.badges.insert(QStringLiteral("schema"), text(r.at(3)));
            out.append(n);
        }
        return out;
    }

    const QString schema = path.find(kind::Schema);
    if (path.depth() == 2 && last.kind == kind::Schema) {
        return QList<ObjectNode>{groupNode(group::Tables),
                                 groupNode(group::Views),
                                 groupNode(group::MaterializedViews),
                                 groupNode(group::Sequences),
                                 groupNode(group::Functions),
                                 groupNode(group::Procedures),
                                 groupNode(group::Types)};
    }
    if (path.depth() == 3 && last.kind == kind::Group)
        return schemaGroup(schema, last.name);

    // Below a relation.
    Result<QString> oid = relationOid(path);
    if (!oid)
        return fail(oid.error());
    if (last.kind == kind::Table)
        return QList<ObjectNode>{groupNode(group::Columns), groupNode(group::Indexes),
                                 groupNode(group::Constraints), groupNode(group::Triggers)};
    if (last.kind == kind::View)
        return QList<ObjectNode>{groupNode(group::Columns)};
    if (last.kind == kind::MaterializedView)
        return QList<ObjectNode>{groupNode(group::Columns), groupNode(group::Indexes)};
    if (last.kind == kind::Group)
        return relationGroup(path, *oid, last.name);
    return out; // leaves
}

Result<QList<ObjectNode>> PgCatalog::schemaGroup(const QString &schema, const QString &group)
{
    QList<ObjectNode> out;
    const QList<Value> params{Value::text(schema)};
    for (const RelationGroup &g : relationGroups) {
        if (group != g.group)
            continue;
        auto rows = query(m_conn,
                          QStringLiteral("SELECT c.relname, c.oid, c.reltuples::bigint, "
                                         "obj_description(c.oid, 'pg_class'), c.relkind "
                                         "FROM pg_catalog.pg_class c "
                                         "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
                                         "WHERE n.nspname = $1 AND c.relkind IN (%1) "
                                         "AND NOT c.relispartition ORDER BY c.relname")
                              .arg(QLatin1String(g.relkinds)),
                          params);
        if (!rows)
            return fail(rows.error());
        for (const Row &r : *rows) {
            ObjectNode n = node(g.kind, text(r.at(0)), text(r.at(1)), g.kind != kind::Sequence);
            if (const qint64 rowsEstimate = integer(r.at(2));
                rowsEstimate >= 0 && g.kind != kind::Sequence && g.kind != kind::View)
                n.badges.insert(QStringLiteral("rows"), rowsEstimate);
            if (text(r.at(4)) == u"p")
                n.badges.insert(QStringLiteral("partitioned"), true);
            addComment(n, r.at(3));
            out.append(n);
        }
        return out;
    }
    if (group == group::Functions || group == group::Procedures) {
        const bool procedures = group == group::Procedures;
        auto rows = query(
            m_conn,
            QStringLiteral("SELECT p.proname, p.oid, pg_get_function_identity_arguments(p.oid), "
                           "obj_description(p.oid, 'pg_proc'), p.prokind, "
                           "pg_get_function_result(p.oid) "
                           "FROM pg_catalog.pg_proc p "
                           "JOIN pg_catalog.pg_namespace n ON n.oid = p.pronamespace "
                           "WHERE n.nspname = $1 AND p.prokind %1 ORDER BY 1, 3")
                .arg(procedures ? QStringLiteral("= 'p'") : QStringLiteral("IN ('f', 'a', 'w')")),
            params);
        if (!rows)
            return fail(rows.error());
        for (const Row &r : *rows) {
            ObjectNode n = node(procedures ? kind::Procedure : kind::Function, text(r.at(0)),
                                text(r.at(1)), false);
            n.displayName = QStringLiteral("%1(%2)").arg(n.ref.name, text(r.at(2)));
            if (text(r.at(4)) == u"a")
                n.badges.insert(QStringLiteral("aggregate"), true);
            if (!procedures && !text(r.at(5)).isEmpty()) // completion's detail
                n.badges.insert(QStringLiteral("returns"), text(r.at(5)));
            addComment(n, r.at(3));
            out.append(n);
        }
        return out;
    }
    if (group == group::Types) {
        // Enums, domains, ranges and standalone composite types (not arrays, not table rows).
        auto rows = query(
            m_conn,
            QStringLiteral("SELECT t.typname, t.oid, t.typtype, obj_description(t.oid, 'pg_type') "
                           "FROM pg_catalog.pg_type t "
                           "JOIN pg_catalog.pg_namespace n ON n.oid = t.typnamespace "
                           "LEFT JOIN pg_catalog.pg_class c ON c.oid = t.typrelid "
                           "WHERE n.nspname = $1 AND (t.typtype IN ('e', 'd', 'r') "
                           "OR (t.typtype = 'c' AND c.relkind = 'c')) ORDER BY t.typname"),
            params);
        if (!rows)
            return fail(rows.error());
        static const QHash<QString, QString> flavours{
            {QStringLiteral("e"), QStringLiteral("enum")},
            {QStringLiteral("d"), QStringLiteral("domain")},
            {QStringLiteral("r"), QStringLiteral("range")},
            {QStringLiteral("c"), QStringLiteral("composite")}};
        for (const Row &r : *rows) {
            ObjectNode n = node(kind::Type, text(r.at(0)), text(r.at(1)), false);
            n.badges.insert(QStringLiteral("type"), flavours.value(text(r.at(2))));
            addComment(n, r.at(3));
            out.append(n);
        }
        return out;
    }
    DbError e;
    e.category = DbError::Category::Unsupported;
    e.message = QStringLiteral("Unknown group \"%1\"").arg(group);
    return fail(e);
}

Result<QList<ObjectNode>> PgCatalog::relationGroup(const ObjectPath &path, const QString &oid,
                                                   const QString &group)
{
    QList<ObjectNode> out;
    const QList<Value> params{Value::text(oid)};
    if (group == group::Columns) {
        Result<TableDef> def = table(path);
        if (!def)
            return fail(def.error());
        for (const ColumnDef &c : def->columns) {
            const bool pk = def->primaryKey.contains(c.name);
            ObjectNode n = node(kind::Column, c.name, {}, false, pk ? u"primary" : u"");
            n.badges.insert(QStringLiteral("type"), c.type);
            n.badges.insert(QStringLiteral("nullable"), c.nullable);
            if (!c.comment.isEmpty())
                n.badges.insert(QStringLiteral("comment"), c.comment);
            out.append(n);
        }
        return out;
    }
    if (group == group::Indexes) {
        auto rows = query(m_conn,
                          QStringLiteral("SELECT c.relname, c.oid, i.indisunique, i.indisprimary "
                                         "FROM pg_catalog.pg_index i "
                                         "JOIN pg_catalog.pg_class c ON c.oid = i.indexrelid "
                                         "WHERE i.indrelid = $1::oid ORDER BY c.relname"),
                          params);
        if (!rows)
            return fail(rows.error());
        for (const Row &r : *rows) {
            ObjectNode n = node(kind::Index, text(r.at(0)), text(r.at(1)), false);
            n.badges.insert(QStringLiteral("unique"), boolean(r.at(2)));
            n.badges.insert(QStringLiteral("primary"), boolean(r.at(3)));
            out.append(n);
        }
        return out;
    }
    if (group == group::Constraints) {
        auto rows
            = query(m_conn,
                    QStringLiteral("SELECT conname, oid, contype, pg_get_constraintdef(oid, true) "
                                   "FROM pg_catalog.pg_constraint "
                                   "WHERE conrelid = $1::oid AND contype <> 'n' "
                                   "ORDER BY position(contype IN 'pufcx'), conname"),
                    params);
        if (!rows)
            return fail(rows.error());
        static const QHash<QString, QString> flavours{
            {QStringLiteral("p"), QStringLiteral("primary")},
            {QStringLiteral("u"), QStringLiteral("unique")},
            {QStringLiteral("f"), QStringLiteral("foreign")},
            {QStringLiteral("c"), QStringLiteral("check")},
            {QStringLiteral("x"), QStringLiteral("exclusion")}};
        for (const Row &r : *rows) {
            const QString flavour = flavours.value(text(r.at(2)));
            ObjectNode n = node(kind::Constraint, text(r.at(0)), text(r.at(1)), false, flavour);
            n.badges.insert(QStringLiteral("type"), flavour);
            n.badges.insert(QStringLiteral("definition"), text(r.at(3)));
            out.append(n);
        }
        return out;
    }
    if (group == group::Triggers) {
        auto rows
            = query(m_conn,
                    QStringLiteral("SELECT tgname, oid, tgenabled FROM pg_catalog.pg_trigger "
                                   "WHERE tgrelid = $1::oid AND NOT tgisinternal ORDER BY tgname"),
                    params);
        if (!rows)
            return fail(rows.error());
        for (const Row &r : *rows) {
            ObjectNode n = node(kind::Trigger, text(r.at(0)), text(r.at(1)), false);
            n.badges.insert(QStringLiteral("enabled"), text(r.at(2)) != u"D");
            out.append(n);
        }
        return out;
    }
    return fail(badPath(path));
}

Result<void> PgCatalog::resolveColumnOrigins(QList<ColumnInfo> &columns)
{
    QStringList oids;
    for (const ColumnInfo &c : std::as_const(columns)) {
        if (c.tableId != 0 && c.tableColumnId > 0 && c.table.isEmpty()
            && !oids.contains(QString::number(c.tableId)))
            oids << QString::number(c.tableId);
    }
    if (oids.isEmpty())
        return {};
    auto rows = query(m_conn,
                      QStringLiteral("SELECT a.attrelid::bigint, a.attnum, n.nspname, c.relname, "
                                     "a.attname FROM pg_catalog.pg_attribute a "
                                     "JOIN pg_catalog.pg_class c ON c.oid = a.attrelid "
                                     "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
                                     "WHERE a.attrelid = ANY($1::oid[]) AND a.attnum > 0 "
                                     "AND NOT a.attisdropped"),
                      {Value::text(u'{' + oids.join(u',') + u'}')});
    if (!rows)
        return fail(rows.error());
    for (const Row &r : *rows) {
        const qint64 table = integer(r.at(0));
        const qint64 number = integer(r.at(1));
        for (ColumnInfo &c : columns) {
            if (qint64{c.tableId} == table && c.tableColumnId == number && c.table.isEmpty()) {
                c.schema = text(r.at(2));
                c.table = text(r.at(3));
                c.tableColumn = text(r.at(4));
            }
        }
    }
    return {};
}

// Types as a column takes them (format_type: qualified when outside the search path), built-in
// ones first; arrays, pseudo-types and the row types of tables are left out. Index methods from
// pg_am.
Result<QStringList> PgCatalog::defaultSchemas(const ObjectPath &path)
{
    if (Result<void> ok = checkDatabase(path); !ok)
        return fail(ok.error());
    auto rows = query(m_conn,
                      QStringLiteral("SELECT s FROM unnest(pg_catalog.current_schemas(false)) "
                                     "WITH ORDINALITY AS t(s, n) ORDER BY n"));
    if (!rows)
        return fail(rows.error());
    QStringList out;
    for (const Row &r : *rows)
        out << text(r.at(0));
    return out;
}

// What the Privileges tab offers (decision 268): each kind's privileges (MAINTAIN from
// PostgreSQL 17), the databases, and the schemas, relations (not partitions) and routines of
// this database outside the system schemas, the schemas also for default privileges.
Result<void> PgCatalog::privilegeChoices(EditChoices &out)
{
    auto version
        = query(m_conn, QStringLiteral("SELECT current_setting('server_version_num')::int"));
    if (!version)
        return fail(version.error());
    const bool maintain = !version->isEmpty() && version->first().at(0).toInt() >= 170000;
    for (const QLatin1StringView k :
         {kind::Database, kind::Schema, kind::Table, kind::View, kind::MaterializedView,
          kind::Sequence, kind::Function, kind::Procedure})
        out.privileges.insert(k, privilegesOf(k, maintain));
    for (const QString &objects :
         {QStringLiteral("tables"), QStringLiteral("sequences"), QStringLiteral("functions"),
          QStringLiteral("types"), QStringLiteral("schemas")})
        out.defaultPrivileges.insert(objects, privilegesOf(objects, maintain));
    auto objects = query(
        m_conn,
        QStringLiteral(
            "SELECT kind, schema, name, args FROM ("
            "SELECT 0 AS ord, 'database' AS kind, '' AS schema, datname AS name, '' AS args "
            "FROM pg_catalog.pg_database WHERE NOT datistemplate "
            "UNION ALL SELECT 1, 'schema', '', n.nspname, '' FROM pg_catalog.pg_namespace n "
            "WHERE n.nspname NOT IN ('pg_catalog', 'information_schema') "
            "AND n.nspname !~ '^pg_(toast|temp_)' "
            "UNION ALL SELECT 2, CASE c.relkind WHEN 'S' THEN 'sequence' WHEN 'v' THEN 'view' "
            "WHEN 'm' THEN 'matview' ELSE 'table' END, n.nspname, c.relname, '' "
            "FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
            "WHERE c.relkind IN ('r', 'p', 'v', 'm', 'S', 'f') AND NOT c.relispartition "
            "AND n.nspname NOT IN ('pg_catalog', 'information_schema') "
            "AND n.nspname !~ '^pg_(toast|temp_)' "
            "UNION ALL SELECT 3, CASE p.prokind WHEN 'p' THEN 'procedure' ELSE 'function' END, "
            "n.nspname, p.proname, pg_catalog.pg_get_function_identity_arguments(p.oid) "
            "FROM pg_catalog.pg_proc p JOIN pg_catalog.pg_namespace n ON n.oid = p.pronamespace "
            "WHERE p.prokind IN ('f', 'p') "
            "AND n.nspname NOT IN ('pg_catalog', 'information_schema') "
            "AND n.nspname !~ '^pg_(toast|temp_)') o "
            "ORDER BY ord, schema COLLATE \"C\", name COLLATE \"C\", args, kind"));
    if (!objects)
        return fail(objects.error());
    for (const Row &r : *objects) {
        out.privilegeObjects << PrivilegeObject{.kind = text(r.at(0)),
                                                .schema = text(r.at(1)),
                                                .name = text(r.at(2)),
                                                .arguments = text(r.at(3))};
        if (text(r.at(0)) == kind::Schema)
            out.schemas << text(r.at(2));
    }
    return {};
}

Result<EditChoices> PgCatalog::editChoices(const ObjectPath &path)
{
    if (Result<void> ok = checkDatabase(path); !ok)
        return fail(ok.error());
    if (path.find(kind::Group) == group::Roles) {
        // A role's memberships pick from every role, the predefined ones too.
        auto roles = query(m_conn,
                           QStringLiteral("SELECT rolname FROM pg_catalog.pg_roles "
                                          "ORDER BY rolname ~ '^pg_', rolname COLLATE \"C\""));
        if (!roles)
            return fail(roles.error());
        EditChoices out;
        for (const Row &r : *roles)
            out.roles << text(r.at(0));
        if (Result<void> ok = privilegeChoices(out); !ok)
            return fail(ok.error());
        return out;
    }
    auto types = query(
        m_conn,
        QStringLiteral("SELECT pg_catalog.format_type(t.oid, NULL) FROM pg_catalog.pg_type t "
                       "JOIN pg_catalog.pg_namespace n ON n.oid = t.typnamespace "
                       "WHERE t.typtype IN ('b', 'c', 'd', 'e', 'm', 'r') AND t.typisdefined "
                       "AND t.typcategory <> 'A' "
                       "AND (t.typrelid = 0 OR (SELECT c.relkind FROM pg_catalog.pg_class c "
                       "WHERE c.oid = t.typrelid) = 'c') "
                       "AND n.nspname <> 'information_schema' AND n.nspname !~ '^pg_(toast|temp_)' "
                       "ORDER BY n.nspname <> 'pg_catalog', 1"));
    if (!types)
        return fail(types.error());
    auto methods = query(m_conn,
                         QStringLiteral("SELECT amname FROM pg_catalog.pg_am WHERE amtype = 'i' "
                                        "ORDER BY amname"));
    if (!methods)
        return fail(methods.error());
    // What a function can be written in: C and internal name objects this editor doesn't write.
    auto languages = query(m_conn,
                           QStringLiteral("SELECT lanname FROM pg_catalog.pg_language "
                                          "WHERE lanname NOT IN ('c', 'internal') "
                                          "ORDER BY lanname <> 'plpgsql', lanname <> 'sql', "
                                          "lanname COLLATE \"C\""));
    if (!languages)
        return fail(languages.error());
    // A trigger's table (tables, partitioned tables, views) and its function (returning
    // trigger), in the path's schema; functions as regproc prints them (qualified outside the
    // search path).
    auto tables = query(m_conn,
                        QStringLiteral("SELECT c.relname FROM pg_catalog.pg_class c "
                                       "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
                                       "WHERE n.nspname = $1 AND c.relkind IN ('r', 'p', 'v') "
                                       "AND NOT c.relispartition ORDER BY c.relname COLLATE \"C\""),
                        {Value::text(path.find(kind::Schema))});
    if (!tables)
        return fail(tables.error());
    auto functions
        = query(m_conn,
                QStringLiteral("SELECT p.oid::regproc::text FROM pg_catalog.pg_proc p "
                               "JOIN pg_catalog.pg_namespace n ON n.oid = p.pronamespace "
                               "WHERE p.prorettype = 'pg_catalog.trigger'::regtype "
                               "AND n.nspname NOT IN ('pg_catalog', 'information_schema') "
                               "ORDER BY n.nspname <> $1, p.oid::regproc::text COLLATE \"C\""),
                {Value::text(path.find(kind::Schema))});
    if (!functions)
        return fail(functions.error());
    EditChoices out;
    for (const Row &r : *tables)
        out.tables << text(r.at(0));
    for (const Row &r : *functions)
        out.triggerFunctions << text(r.at(0));
    for (const Row &r : *languages)
        out.languages << text(r.at(0));
    for (const Row &r : *types)
        out.types << text(r.at(0));
    out.types.removeDuplicates();
    for (const Row &r : *methods)
        out.indexMethods << text(r.at(0));
    if (path.find(kind::Group) == group::Extensions) {
        // What New Extension… picks from: each extension with its versions (the default first),
        // and the schemas it can go in.
        auto available = query(
            m_conn,
            QStringLiteral("SELECT a.name, a.default_version, a.installed_version, a.comment, "
                           "(SELECT string_agg(v.version, chr(1) ORDER BY "
                           "v.version = a.default_version DESC, v.version COLLATE \"C\" DESC) "
                           "FROM pg_catalog.pg_available_extension_versions v "
                           "WHERE v.name = a.name), "
                           "(SELECT v.schema FROM pg_catalog.pg_available_extension_versions v "
                           "WHERE v.name = a.name AND v.version = a.default_version) "
                           "FROM pg_catalog.pg_available_extensions a "
                           "ORDER BY a.name COLLATE \"C\""));
        if (!available)
            return fail(available.error());
        for (const Row &r : *available) {
            out.extensions << AvailableExtension{
                .name = text(r.at(0)),
                .defaultVersion = text(r.at(1)),
                .installedVersion = text(r.at(2)),
                .comment = text(r.at(3)),
                .versions = text(r.at(4)).split(QChar(1), Qt::SkipEmptyParts),
                .schema = text(r.at(5))};
        }
        auto schemas = query(m_conn,
                             QStringLiteral("SELECT nspname FROM pg_catalog.pg_namespace "
                                            "WHERE nspname NOT IN ('pg_catalog', "
                                            "'information_schema') AND nspname !~ '^pg_' "
                                            "ORDER BY nspname COLLATE \"C\""));
        if (!schemas)
            return fail(schemas.error());
        for (const Row &r : *schemas)
            out.schemas << text(r.at(0));
    }
    return out;
}

// Tables (partitions are found through their parent), views and materialized views of the
// connection's database, outside pg_catalog / information_schema / TOAST / temp schemas; paths
// carry OIDs as the tree's do (decision 221).
Result<QList<FoundObject>> PgCatalog::search(const QString &typed, int limit)
{
    const catalog::SearchPatterns patterns = catalog::searchPatterns(typed);
    auto rows = query(
        m_conn,
        QStringLiteral("SELECT c.relname, c.oid, c.relkind, n.nspname, n.oid, d.datname, d.oid "
                       "FROM pg_catalog.pg_class c "
                       "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
                       "JOIN pg_catalog.pg_database d ON d.datname = current_database() "
                       "WHERE c.relkind IN ('r', 'p', 'v', 'm') AND NOT c.relispartition "
                       "AND n.nspname NOT IN ('pg_catalog', 'information_schema') "
                       "AND n.nspname !~ '^pg_toast' AND n.nspname !~ '^pg_temp_' "
                       "AND lower(c.relname) LIKE $1 ESCAPE '!' "
                       "ORDER BY lower(c.relname) LIKE $2 ESCAPE '!' DESC, "
                       "lower(c.relname) LIKE $3 ESCAPE '!' DESC, length(c.relname), c.relname "
                       "LIMIT %1")
            .arg(qMax(0, limit)),
        {Value::text(patterns.subsequence), Value::text(patterns.prefix),
         Value::text(patterns.contains)});
    if (!rows)
        return fail(rows.error());
    QList<FoundObject> out;
    out.reserve(rows->size());
    for (const Row &r : *rows) {
        const QString relkind = text(r.at(2));
        const QLatin1StringView k = relkind == u"v" ? kind::View
            : relkind == u"m"                       ? kind::MaterializedView
                                                    : kind::Table;
        const ObjectPath path
            = ObjectPath{}
                  .child({.kind = kind::Database, .name = text(r.at(5)), .oid = text(r.at(6))})
                  .child({.kind = kind::Schema, .name = text(r.at(3)), .oid = text(r.at(4))})
                  .child({.kind = kind::Group, .name = catalog::groupOf(k), .oid = {}})
                  .child({.kind = k, .name = text(r.at(0)), .oid = text(r.at(1))});
        out.append({.path = path, .icon = iconFor(k)});
    }
    return out;
}

Result<QList<SearchTable>> PgCatalog::searchableColumns(const ObjectPath &container)
{
    if (Result<void> ok = checkDatabase(container); !ok)
        return fail(ok.error());
    // A schema asked for by name is searched even if it is a system one.
    auto rows = query(
        m_conn,
        QStringLiteral(
            "SELECT d.datname, d.oid, n.nspname, n.oid, c.relname, c.oid, c.relkind, a.attname, "
            "format_type(a.atttypid, a.atttypmod), a.atttypid, "
            "t.typcategory IN ('S', 'E') OR a.atttypid IN (114, 2950, 3802) "
            "FROM pg_catalog.pg_class c "
            "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
            "JOIN pg_catalog.pg_database d ON d.datname = current_database() "
            "LEFT JOIN pg_catalog.pg_attribute a "
            "ON a.attrelid = c.oid AND a.attnum > 0 AND NOT a.attisdropped "
            "LEFT JOIN pg_catalog.pg_type t ON t.oid = a.atttypid "
            "WHERE c.relkind IN ('r', 'p', 'v', 'm') AND NOT c.relispartition "
            "AND (n.nspname = $1 OR ($1 = '' AND n.nspname NOT IN ('pg_catalog', "
            "'information_schema') AND n.nspname !~ '^pg_toast' AND n.nspname !~ '^pg_temp_')) "
            "ORDER BY n.nspname COLLATE \"C\", c.relname COLLATE \"C\", c.oid, a.attnum"),
        {Value::text(container.find(kind::Schema))});
    if (!rows)
        return fail(rows.error());
    QList<SearchTable> out;
    QString lastOid;
    for (const Row &r : *rows) {
        if (const QString oid = text(r.at(5)); oid != lastOid) {
            lastOid = oid;
            const QString relkind = text(r.at(6));
            const QLatin1StringView k = relkind == u"v" ? kind::View
                : relkind == u"m"                       ? kind::MaterializedView
                                                        : kind::Table;
            const ObjectPath path
                = ObjectPath{}
                      .child({.kind = kind::Database, .name = text(r.at(0)), .oid = text(r.at(1))})
                      .child({.kind = kind::Schema, .name = text(r.at(2)), .oid = text(r.at(3))})
                      .child({.kind = kind::Group, .name = catalog::groupOf(k), .oid = {}})
                      .child({.kind = k, .name = text(r.at(4)), .oid = oid});
            out.append({.path = path, .kind = k, .columns = {}});
        }
        if (r.at(7).isNull())
            continue; // a relation without columns
        const auto typeOid = static_cast<quint32>(integer(r.at(9)));
        const ValueKind valueKind = m_types.kind(typeOid);
        if (valueKind == ValueKind::Bytes || typeOid == oid::Bytea)
            continue;
        out.last().columns.append({.name = text(r.at(7)),
                                   .type = text(r.at(8)),
                                   .kind = valueKind,
                                   .textLike = boolean(r.at(10)) || valueKind == ValueKind::Text
                                       || valueKind == ValueKind::Json
                                       || valueKind == ValueKind::Uuid});
    }
    catalog::sortSearchTables(out);
    return out;
}

Result<QString> PgCatalog::relationOid(const ObjectPath &path)
{
    for (qsizetype i = path.parts.size() - 1; i >= 0; --i) {
        const ObjectRef &r = path.parts.at(i);
        if (r.kind != kind::Table && r.kind != kind::View && r.kind != kind::MaterializedView
            && r.kind != kind::Sequence)
            continue;
        if (!r.oid.isEmpty())
            return r.oid;
        auto rows = query(m_conn,
                          QStringLiteral("SELECT c.oid FROM pg_catalog.pg_class c "
                                         "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
                                         "WHERE n.nspname = $1 AND c.relname = $2"),
                          {Value::text(path.find(kind::Schema)), Value::text(r.name)});
        if (!rows)
            return fail(rows.error());
        if (rows->isEmpty())
            break;
        return text(rows->first().at(0));
    }
    DbError e;
    e.message = QStringLiteral("No such table or view: %1").arg(path.toString());
    return fail(e);
}

Result<ViewDef> PgCatalog::view(const ObjectPath &path)
{
    if (Result<void> ok = checkDatabase(path); !ok)
        return fail(ok.error());
    if (path.isRoot()
        || (path.last().kind != kind::View && path.last().kind != kind::MaterializedView))
        return fail(badPath(path));
    Result<QString> oid = relationOid(path);
    if (!oid)
        return fail(oid.error());
    auto rows = query(m_conn,
                      QStringLiteral("SELECT c.relname, n.nspname, c.relkind, "
                                     "pg_get_viewdef(c.oid, true), "
                                     "obj_description(c.oid, 'pg_class'), "
                                     "array_to_string(c.reloptions, chr(1)), "
                                     "coalesce(t.spcname, ''), "
                                     // relam is PostgreSQL 12+: read it without naming it.
                                     "(SELECT a.amname FROM pg_catalog.pg_am a "
                                     "WHERE a.oid = (to_jsonb(c) ->> 'relam')::oid), "
                                     "c.relispopulated "
                                     "FROM pg_catalog.pg_class c "
                                     "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
                                     "LEFT JOIN pg_catalog.pg_tablespace t "
                                     "ON t.oid = c.reltablespace "
                                     "WHERE c.oid = $1::oid AND c.relkind IN ('v', 'm')"),
                      {Value::text(*oid)});
    if (!rows)
        return fail(rows.error());
    if (rows->isEmpty())
        return fail(badPath(path));
    const Row &r = rows->first();
    ViewDef v;
    v.name = text(r.at(0));
    v.schema = text(r.at(1));
    v.kind = text(r.at(2)) == u"m" ? QString(kind::MaterializedView) : QString(kind::View);
    v.query = text(r.at(3)).trimmed();
    if (v.query.endsWith(u';'))
        v.query.chop(1);
    v.comment = text(r.at(4));
    // name=value pairs as written ("security_barrier" alone, "=on", "=true"…).
    for (const QString &option : text(r.at(5)).split(QChar(1), Qt::SkipEmptyParts)) {
        const qsizetype eq = option.indexOf(u'=');
        const QString name = option.left(eq).trimmed().toLower();
        const QString value = eq < 0 ? QStringLiteral("true") : option.mid(eq + 1).trimmed();
        static const QStringList truthy{QStringLiteral("true"), QStringLiteral("on"),
                                        QStringLiteral("1"), QStringLiteral("yes")};
        const bool on = truthy.contains(value.toLower());
        if (name == u"security_barrier")
            v.securityBarrier = on;
        else if (name == u"security_invoker")
            v.securityInvoker = on;
        else if (name == u"check_option")
            v.checkOption = value.toUpper();
    }
    Result<TableDef> columns = table(path);
    if (!columns)
        return fail(columns.error());
    v.columns = columns->columns;
    if (v.kind == kind::MaterializedView) {
        v.tablespace = text(r.at(6));
        v.accessMethod = text(r.at(7));
        v.withData = boolean(r.at(8));
        v.indexes = columns->indexes;
    }
    return v;
}

// A function or procedure (decision 257) by the OID its path carries, or by its input argument
// types when that "OID" is "(integer, text)" (what the object editor knows after creating one),
// or by name when the path has none and the name has one overload: its arguments with their
// defaults, its return type (a table when it has TABLE arguments), language, options and body.
Result<RoutineDef> PgCatalog::routine(const ObjectPath &path)
{
    if (Result<void> ok = checkDatabase(path); !ok)
        return fail(ok.error());
    if (path.isRoot()
        || (path.last().kind != kind::Function && path.last().kind != kind::Procedure))
        return fail(badPath(path));
    QString oid = path.last().oid;
    if (oid.startsWith(u'(')) {
        auto found = query(m_conn,
                           QStringLiteral("SELECT to_regprocedure(quote_ident($1) || '.' || "
                                          "quote_ident($2) || $3)::oid"),
                           {Value::text(path.find(kind::Schema)), Value::text(path.last().name),
                            Value::text(oid)});
        if (!found)
            return fail(found.error());
        if (found->isEmpty() || found->first().at(0).isNull())
            return fail(badPath(path));
        oid = text(found->first().at(0));
    } else if (oid.isEmpty()) {
        auto found = query(m_conn,
                           QStringLiteral("SELECT p.oid FROM pg_catalog.pg_proc p "
                                          "JOIN pg_catalog.pg_namespace n "
                                          "ON n.oid = p.pronamespace "
                                          "WHERE n.nspname = $1 AND p.proname = $2"),
                           {Value::text(path.find(kind::Schema)), Value::text(path.last().name)});
        if (!found)
            return fail(found.error());
        if (found->size() != 1)
            return fail(badPath(path));
        oid = text(found->first().at(0));
    }
    // prosqlbody (a SQL-standard body) is PostgreSQL 14+: asked for without naming it.
    auto rows = query(m_conn,
                      QStringLiteral("SELECT p.proname, n.nspname, p.prokind, l.lanname, "
                                     "p.prosrc, p.provolatile, p.proisstrict, p.prosecdef, "
                                     "p.proleakproof, p.proparallel, p.procost, p.prorows, "
                                     "array_to_string(p.proconfig, chr(1)), "
                                     "obj_description(p.oid, 'pg_proc'), p.proretset, "
                                     "pg_catalog.format_type(p.prorettype, NULL), "
                                     "(to_jsonb(p) ->> 'prosqlbody') IS NOT NULL "
                                     "FROM pg_catalog.pg_proc p "
                                     "JOIN pg_catalog.pg_namespace n ON n.oid = p.pronamespace "
                                     "JOIN pg_catalog.pg_language l ON l.oid = p.prolang "
                                     "WHERE p.oid = $1::oid"),
                      {Value::text(oid)});
    if (!rows)
        return fail(rows.error());
    if (rows->isEmpty())
        return fail(badPath(path));
    const Row &r = rows->first();
    const QString prokind = text(r.at(2));
    if (prokind == u"a" || prokind == u"w")
        return fail(DbError::Category::Unsupported,
                    QStringLiteral("Aggregate and window functions can't be edited here."));
    RoutineDef out;
    out.oid = oid;
    out.name = text(r.at(0));
    out.schema = text(r.at(1));
    out.kind = prokind == u"p" ? QString(kind::Procedure) : QString(kind::Function);
    out.language = text(r.at(3));
    // The body as written between the dollar quotes, without the line breaks that put it on
    // lines of its own (createRoutine() adds them).
    out.body = text(r.at(4));
    if (out.body.startsWith(u'\n'))
        out.body.remove(0, 1);
    if (out.body.endsWith(u'\n'))
        out.body.chop(1);
    const QString volatility = text(r.at(5));
    out.volatility = volatility == u"i" ? QStringLiteral("IMMUTABLE")
        : volatility == u"s"            ? QStringLiteral("STABLE")
                                        : QStringLiteral("VOLATILE");
    out.strict = boolean(r.at(6));
    out.securityDefiner = boolean(r.at(7));
    out.leakproof = boolean(r.at(8));
    const QString parallel = text(r.at(9));
    out.parallel = parallel == u"s" ? QStringLiteral("SAFE")
        : parallel == u"r"          ? QStringLiteral("RESTRICTED")
                                    : QStringLiteral("UNSAFE");
    out.cost = text(r.at(10)).toDouble();
    const bool set = boolean(r.at(14));
    out.rows = set ? text(r.at(11)).toDouble() : 0;
    out.config = text(r.at(12)).split(QChar(1), Qt::SkipEmptyParts);
    out.comment = text(r.at(13));
    const QString returnType = text(r.at(15));
    if (boolean(r.at(16))) {
        auto body = query(m_conn, QStringLiteral("SELECT pg_get_function_sqlbody($1::oid)"),
                          {Value::text(oid)});
        if (!body)
            return fail(body.error());
        if (!body->isEmpty())
            out.body = text(body->first().at(0)).trimmed();
        out.standardBody = true;
    }
    // Every argument in order (proallargtypes when some are OUT, else proargtypes, all IN).
    auto arguments = query(
        m_conn,
        QStringLiteral("SELECT coalesce(p.proargmodes[a.ord]::text, 'i'), "
                       "coalesce(p.proargnames[a.ord], ''), "
                       "pg_catalog.format_type(a.typ, NULL), "
                       "coalesce(pg_catalog.pg_get_function_arg_default(p.oid, a.ord::int), '') "
                       "FROM pg_catalog.pg_proc p, "
                       "unnest(coalesce(p.proallargtypes, p.proargtypes::oid[])) "
                       "WITH ORDINALITY a(typ, ord) "
                       "WHERE p.oid = $1::oid ORDER BY a.ord"),
        {Value::text(oid)});
    if (!arguments)
        return fail(arguments.error());
    for (const Row &a : *arguments) {
        RoutineArgument argument;
        const QString mode = text(a.at(0));
        argument.name = text(a.at(1));
        argument.type = text(a.at(2));
        argument.defaultValue = text(a.at(3));
        if (mode == u"t") {
            argument.mode.clear();
            out.returnsTable << argument;
            continue;
        }
        argument.mode = mode == u"o" ? QStringLiteral("OUT")
            : mode == u"b"           ? QStringLiteral("INOUT")
            : mode == u"v"           ? QStringLiteral("VARIADIC")
                                     : QStringLiteral("IN");
        out.arguments << argument;
    }
    if (out.kind == kind::Function && out.returnsTable.isEmpty())
        out.returnType = set ? QStringLiteral("SETOF ") + returnType : returnType;
    return out;
}

Result<SequenceDef> PgCatalog::sequence(const ObjectPath &path)
{
    if (Result<void> ok = checkDatabase(path); !ok)
        return fail(ok.error());
    if (path.isRoot() || path.last().kind != kind::Sequence)
        return fail(badPath(path));
    Result<QString> oid = relationOid(path);
    if (!oid)
        return fail(oid.error());
    // The owner column: an OWNED BY (auto) or identity dependency on a table's column.
    auto rows = query(
        m_conn,
        QStringLiteral(
            "SELECT c.relname, n.nspname, pg_catalog.format_type(s.seqtypid, NULL), "
            "s.seqstart, s.seqincrement, s.seqmin, s.seqmax, s.seqcache, s.seqcycle, "
            "pg_catalog.obj_description(c.oid, 'pg_class'), "
            "CASE WHEN pg_catalog.has_sequence_privilege(c.oid, 'SELECT,USAGE') "
            "THEN pg_catalog.pg_sequence_last_value(c.oid) END, "
            "ot.relname, a.attname, d.deptype = 'i' "
            "FROM pg_catalog.pg_sequence s "
            "JOIN pg_catalog.pg_class c ON c.oid = s.seqrelid "
            "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
            "LEFT JOIN pg_catalog.pg_depend d ON d.classid = 'pg_catalog.pg_class'::regclass "
            "AND d.objid = c.oid AND d.refclassid = 'pg_catalog.pg_class'::regclass "
            "AND d.refobjsubid > 0 AND d.deptype IN ('a', 'i') "
            "LEFT JOIN pg_catalog.pg_class ot ON ot.oid = d.refobjid "
            "LEFT JOIN pg_catalog.pg_attribute a "
            "ON a.attrelid = d.refobjid AND a.attnum = d.refobjsubid "
            "WHERE s.seqrelid = $1::oid"),
        {Value::text(*oid)});
    if (!rows)
        return fail(rows.error());
    if (rows->isEmpty())
        return fail(badPath(path));
    const Row &r = rows->first();
    SequenceDef out;
    out.name = text(r.at(0));
    out.schema = text(r.at(1));
    out.dataType = text(r.at(2));
    out.start = text(r.at(3));
    out.increment = text(r.at(4));
    out.minimum = text(r.at(5));
    out.maximum = text(r.at(6));
    out.cache = text(r.at(7));
    out.cycle = boolean(r.at(8));
    out.comment = text(r.at(9));
    out.lastValue = text(r.at(10));
    out.ownedByTable = text(r.at(11));
    out.ownedByColumn = text(r.at(12));
    out.identity = boolean(r.at(13));
    return out;
}

Result<TriggerDef> PgCatalog::trigger(const ObjectPath &path)
{
    if (Result<void> ok = checkDatabase(path); !ok)
        return fail(ok.error());
    if (path.isRoot() || path.last().kind != kind::Trigger)
        return fail(badPath(path));
    QString oid = path.last().oid;
    if (oid.isEmpty()) {
        Result<QString> table = relationOid(path);
        if (!table)
            return fail(table.error());
        auto found = query(m_conn,
                           QStringLiteral("SELECT oid FROM pg_catalog.pg_trigger "
                                          "WHERE tgrelid = $1::oid AND tgname = $2"),
                           {Value::text(*table), Value::text(path.last().name)});
        if (!found)
            return fail(found.error());
        if (found->isEmpty())
            return fail(badPath(path));
        oid = text(found->first().at(0));
    }
    auto rows = query(
        m_conn,
        QStringLiteral(
            "SELECT t.tgname, n.nspname, c.relname, t.tgtype, t.tgenabled, "
            "t.tgfoid::pg_catalog.regproc::text, encode(t.tgargs, 'hex'), t.tgnargs, "
            "array_to_string(ARRAY(SELECT a.attname FROM "
            "unnest(t.tgattr::pg_catalog.int2[]) WITH ORDINALITY u(attnum, ord) "
            "JOIN pg_catalog.pg_attribute a ON a.attrelid = t.tgrelid AND a.attnum = u.attnum "
            "ORDER BY u.ord), chr(1)), "
            "t.tgoldtable, t.tgnewtable, t.tgconstraint <> 0, "
            "pg_catalog.pg_get_triggerdef(t.oid, true), "
            "obj_description(t.oid, 'pg_trigger'), t.tgisinternal "
            "FROM pg_catalog.pg_trigger t "
            "JOIN pg_catalog.pg_class c ON c.oid = t.tgrelid "
            "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
            "WHERE t.oid = $1::oid"),
        {Value::text(oid)});
    if (!rows)
        return fail(rows.error());
    if (rows->isEmpty())
        return fail(badPath(path));
    const Row &r = rows->first();
    if (boolean(r.at(14)))
        return fail(DbError::Category::Unsupported,
                    QStringLiteral("Internal triggers (a foreign key's) can't be edited."));
    TriggerDef out;
    out.oid = oid;
    out.name = text(r.at(0));
    out.schema = text(r.at(1));
    out.table = text(r.at(2));
    // tgtype: ROW 1, BEFORE 2, INSERT 4, DELETE 8, UPDATE 16, TRUNCATE 32, INSTEAD 64.
    const qint64 type = integer(r.at(3));
    out.forEachRow = (type & 1) != 0;
    out.timing = (type & 64) != 0 ? QStringLiteral("INSTEAD OF")
        : (type & 2) != 0         ? QStringLiteral("BEFORE")
                                  : QStringLiteral("AFTER");
    if ((type & 4) != 0)
        out.events << QStringLiteral("INSERT");
    if ((type & 16) != 0)
        out.events << QStringLiteral("UPDATE");
    if ((type & 8) != 0)
        out.events << QStringLiteral("DELETE");
    if ((type & 32) != 0)
        out.events << QStringLiteral("TRUNCATE");
    const QString enabled = text(r.at(4));
    out.enabled = enabled == u"D" ? QStringLiteral("DISABLED")
        : enabled == u"A"         ? QStringLiteral("ALWAYS")
        : enabled == u"R"         ? QStringLiteral("REPLICA")
                                  : QStringLiteral("ORIGIN");
    out.function = text(r.at(5));
    // tgargs: each argument followed by a NUL byte.
    const QList<QByteArray> arguments = QByteArray::fromHex(text(r.at(6)).toLatin1()).split('\0');
    for (qint64 i = 0; i < integer(r.at(7)) && i < arguments.size(); ++i)
        out.functionArguments << QString::fromUtf8(arguments.at(i));
    out.updateColumns = text(r.at(8)).split(QChar(1), Qt::SkipEmptyParts);
    out.oldTable = text(r.at(9));
    out.newTable = text(r.at(10));
    out.constraint = boolean(r.at(11));
    out.definition = text(r.at(12));
    out.comment = text(r.at(13));
    // WHEN (condition) as pg_get_triggerdef() prints it: up to EXECUTE, one pair of
    // parentheses off (createTrigger() puts them back).
    const qsizetype when = out.definition.indexOf(QStringLiteral(" WHEN ("));
    const qsizetype execute = out.definition.lastIndexOf(QStringLiteral(" EXECUTE "));
    if (when >= 0 && execute > when) {
        QString condition = out.definition.mid(when + 6, execute - when - 6).trimmed();
        if (condition.startsWith(u'(') && condition.endsWith(u')'))
            condition = condition.mid(1, condition.size() - 2).trimmed();
        out.when = condition;
    }
    return out;
}

Result<QList<DependencyDef>> PgCatalog::dependencies(const ObjectPath &path)
{
    if (Result<void> ok = checkDatabase(path); !ok)
        return fail(ok.error());
    if (!path.isRoot() && path.last().kind == kind::Trigger) {
        // A trigger uses its table and its function; nothing uses it.
        Result<TriggerDef> t = trigger(path);
        if (!t)
            return fail(t.error());
        auto rows = query(m_conn,
                          QStringLiteral("SELECT c.relname, c.oid, c.relkind, n.nspname, n.oid, "
                                         "d.datname, d.oid, p.proname, p.oid, pn.nspname, pn.oid "
                                         "FROM pg_catalog.pg_trigger t "
                                         "JOIN pg_catalog.pg_class c ON c.oid = t.tgrelid "
                                         "JOIN pg_catalog.pg_namespace n "
                                         "ON n.oid = c.relnamespace "
                                         "JOIN pg_catalog.pg_proc p ON p.oid = t.tgfoid "
                                         "JOIN pg_catalog.pg_namespace pn "
                                         "ON pn.oid = p.pronamespace "
                                         "JOIN pg_catalog.pg_database d "
                                         "ON d.datname = current_database() "
                                         "WHERE t.oid = $1::oid"),
                          {Value::text(t->oid)});
        if (!rows)
            return fail(rows.error());
        QList<DependencyDef> out;
        for (const Row &r : *rows) {
            const ObjectPath database = ObjectPath{}.child(
                {.kind = kind::Database, .name = text(r.at(5)), .oid = text(r.at(6))});
            const QLatin1StringView k = text(r.at(2)) == u"v" ? kind::View : kind::Table;
            const ObjectPath table
                = database
                      .child({.kind = kind::Schema, .name = text(r.at(3)), .oid = text(r.at(4))})
                      .child({.kind = kind::Group, .name = catalog::groupOf(k), .oid = {}})
                      .child({.kind = k, .name = text(r.at(0)), .oid = text(r.at(1))});
            const ObjectPath function
                = database
                      .child({.kind = kind::Schema, .name = text(r.at(9)), .oid = text(r.at(10))})
                      .child({.kind = kind::Group, .name = group::Functions, .oid = {}})
                      .child({.kind = kind::Function, .name = text(r.at(7)), .oid = text(r.at(8))});
            out.append({.usedBy = false, .object = {.path = table, .icon = iconFor(k)}});
            out.append(
                {.usedBy = false, .object = {.path = function, .icon = iconFor(kind::Function)}});
        }
        return out;
    }
    if (!path.isRoot() && path.last().kind == kind::Type)
        return typeDependencies(path);
    if (!path.isRoot() && path.last().kind == kind::Extension)
        return extensionDependencies(path);
    const bool routine = !path.isRoot()
        && (path.last().kind == kind::Function || path.last().kind == kind::Procedure);
    QString objectOid;
    QString related;
    if (routine) {
        // A function: the views calling it (their rewrite rules depend on it) and the tables
        // whose triggers run it use it; it uses the relations a SQL-standard body reads.
        objectOid = path.last().oid;
        if (objectOid.isEmpty() || objectOid.startsWith(u'(')) {
            Result<RoutineDef> r = this->routine(path);
            if (!r)
                return fail(r.error());
            objectOid = r->oid;
        }
        related = QStringLiteral(
            "SELECT false AS used_by, dep.refobjid AS rel FROM pg_catalog.pg_depend dep "
            "WHERE dep.classid = 'pg_catalog.pg_proc'::regclass AND dep.objid = $1::oid "
            "AND dep.refclassid = 'pg_catalog.pg_class'::regclass "
            "UNION SELECT true, r.ev_class FROM pg_catalog.pg_depend dep "
            "JOIN pg_catalog.pg_rewrite r ON dep.classid = 'pg_catalog.pg_rewrite'::regclass "
            "AND r.oid = dep.objid "
            "WHERE dep.refclassid = 'pg_catalog.pg_proc'::regclass AND dep.refobjid = $1::oid "
            "UNION SELECT true, t.tgrelid FROM pg_catalog.pg_trigger t "
            "WHERE t.tgfoid = $1::oid AND NOT t.tgisinternal");
    } else {
        Result<QString> oid = relationOid(path);
        if (!oid)
            return fail(oid.error());
        objectOid = *oid;
        // A view's rewrite rule depends on what its query reads: what it uses are the relations
        // its rule depends on, what uses it the views whose rules depend on it. A sequence is
        // used by the tables whose column defaults call it, and by the table owning it.
        const bool sequence = !path.isRoot() && path.last().kind == kind::Sequence;
        const QString sequenceUsers = sequence
            ? QStringLiteral(
                  " UNION SELECT true, ad.adrelid FROM pg_catalog.pg_depend dep "
                  "JOIN pg_catalog.pg_attrdef ad ON dep.classid = "
                  "'pg_catalog.pg_attrdef'::regclass "
                  "AND ad.oid = dep.objid "
                  "WHERE dep.refclassid = 'pg_catalog.pg_class'::regclass "
                  "AND dep.refobjid = $1::oid "
                  "UNION SELECT true, dep.refobjid FROM pg_catalog.pg_depend dep "
                  "WHERE dep.classid = 'pg_catalog.pg_class'::regclass AND dep.objid = $1::oid "
                  "AND dep.refclassid = 'pg_catalog.pg_class'::regclass "
                  "AND dep.deptype IN ('a', 'i')")
            : QString();
        related
            = QStringLiteral(
                  "SELECT false AS used_by, dep.refobjid AS rel "
                  "FROM pg_catalog.pg_rewrite r "
                  "JOIN pg_catalog.pg_depend dep ON dep.classid = "
                  "'pg_catalog.pg_rewrite'::regclass "
                  "AND dep.objid = r.oid AND dep.refclassid = 'pg_catalog.pg_class'::regclass "
                  "WHERE r.ev_class = $1::oid "
                  "UNION SELECT true, r.ev_class "
                  "FROM pg_catalog.pg_depend dep "
                  "JOIN pg_catalog.pg_rewrite r ON dep.classid = 'pg_catalog.pg_rewrite'::regclass "
                  "AND r.oid = dep.objid "
                  "WHERE dep.refclassid = 'pg_catalog.pg_class'::regclass AND dep.refobjid = "
                  "$1::oid")
            + sequenceUsers;
    }
    auto rows = query(m_conn,
                      QStringLiteral("SELECT u.used_by, c.relname, c.oid, c.relkind, n.nspname, "
                                     "n.oid, d.datname, d.oid FROM (%1) u "
                                     "JOIN pg_catalog.pg_class c ON c.oid = u.rel "
                                     "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
                                     "JOIN pg_catalog.pg_database d "
                                     "ON d.datname = current_database() "
                                     "WHERE c.oid <> $1::oid AND c.relkind IN ('r', 'p', 'v', 'm') "
                                     "ORDER BY u.used_by, n.nspname COLLATE \"C\", "
                                     "c.relname COLLATE \"C\"")
                          .arg(related),
                      {Value::text(objectOid)});
    if (!rows)
        return fail(rows.error());
    QList<DependencyDef> out;
    for (const Row &r : *rows) {
        const QString relkind = text(r.at(3));
        const QLatin1StringView k = relkind == u"v" ? kind::View
            : relkind == u"m"                       ? kind::MaterializedView
                                                    : kind::Table;
        const ObjectPath found
            = ObjectPath{}
                  .child({.kind = kind::Database, .name = text(r.at(6)), .oid = text(r.at(7))})
                  .child({.kind = kind::Schema, .name = text(r.at(4)), .oid = text(r.at(5))})
                  .child({.kind = kind::Group, .name = catalog::groupOf(k), .oid = {}})
                  .child({.kind = k, .name = text(r.at(1)), .oid = text(r.at(2))});
        out.append({.usedBy = boolean(r.at(0)), .object = {.path = found, .icon = iconFor(k)}});
    }
    return out;
}

Result<QList<DependencyDef>> PgCatalog::typeDependencies(const ObjectPath &path)
{
    Result<TypeDef> t = type(path);
    if (!t)
        return fail(t.error());
    // What uses the type: tables with columns of it, views whose queries do, composite types
    // with attributes of it, domains and ranges over it, functions taking or returning it.
    // What it uses: the base type, subtype or attribute types of its own, and a range's
    // functions — the database's own, not the server's.
    auto rows = query(
        m_conn,
        QStringLiteral(
            "WITH dep AS ("
            "SELECT true AS used_by, d.classid AS cls, d.objid AS obj FROM pg_catalog.pg_depend d "
            "WHERE d.refclassid = 'pg_catalog.pg_type'::regclass AND d.refobjid = $1::oid "
            "AND d.deptype = 'n' "
            "UNION SELECT false, d.refclassid, d.refobjid FROM pg_catalog.pg_depend d "
            "WHERE d.deptype = 'n' AND ((d.classid = 'pg_catalog.pg_type'::regclass "
            "AND d.objid = $1::oid) OR (d.classid = 'pg_catalog.pg_class'::regclass "
            "AND d.objid = (SELECT typrelid FROM pg_catalog.pg_type WHERE oid = $1::oid "
            "AND typrelid <> 0)))) "
            "SELECT * FROM (SELECT DISTINCT u.used_by, x.k, x.name, x.oid, n.nspname, "
            "n.oid AS nsp_oid, db.datname, db.oid AS db_oid "
            "FROM dep u CROSS JOIN LATERAL ("
            "SELECT CASE WHEN c.relkind = 'c' THEN 'type' ELSE c.relkind::text END, "
            "CASE WHEN c.relkind = 'c' THEN ct.typname ELSE c.relname END, "
            "CASE WHEN c.relkind = 'c' THEN ct.oid ELSE c.oid END, c.relnamespace "
            "FROM pg_catalog.pg_class c LEFT JOIN pg_catalog.pg_type ct ON ct.oid = c.reltype "
            "WHERE u.cls = 'pg_catalog.pg_class'::regclass AND c.oid = u.obj "
            "AND c.relkind IN ('r', 'p', 'v', 'm', 'c') "
            "UNION ALL SELECT CASE c.relkind WHEN 'm' THEN 'm' ELSE 'v' END, c.relname, c.oid, "
            "c.relnamespace FROM pg_catalog.pg_rewrite r "
            "JOIN pg_catalog.pg_class c ON c.oid = r.ev_class "
            "WHERE u.cls = 'pg_catalog.pg_rewrite'::regclass AND r.oid = u.obj "
            "UNION ALL SELECT 'type', t.typname, t.oid, t.typnamespace FROM pg_catalog.pg_type t "
            "WHERE u.cls = 'pg_catalog.pg_type'::regclass AND t.oid = u.obj "
            "AND t.typtype IN ('c', 'd', 'e', 'r') "
            "UNION ALL SELECT CASE p.prokind WHEN 'p' THEN 'procedure' ELSE 'function' END, "
            "p.proname, p.oid, p.pronamespace FROM pg_catalog.pg_proc p "
            "WHERE u.cls = 'pg_catalog.pg_proc'::regclass AND p.oid = u.obj"
            ") x(k, name, oid, nsp) "
            "JOIN pg_catalog.pg_namespace n ON n.oid = x.nsp "
            "JOIN pg_catalog.pg_database db ON db.datname = current_database() "
            "WHERE x.oid <> $1::oid AND n.nspname NOT IN ('pg_catalog', 'information_schema')"
            ") found ORDER BY used_by, nspname COLLATE \"C\", name COLLATE \"C\""),
        {Value::text(t->oid)});
    if (!rows)
        return fail(rows.error());
    QList<DependencyDef> out;
    for (const Row &r : *rows) {
        const QString k = text(r.at(1));
        const QLatin1StringView found = k == u"type" ? kind::Type
            : k == u"function"                       ? kind::Function
            : k == u"procedure"                      ? kind::Procedure
            : k == u"v"                              ? kind::View
            : k == u"m"                              ? kind::MaterializedView
                                                     : kind::Table;
        const QLatin1StringView group = found == kind::Type ? group::Types
            : found == kind::Function                       ? group::Functions
            : found == kind::Procedure                      ? group::Procedures
                                                            : catalog::groupOf(found);
        const ObjectPath object
            = ObjectPath{}
                  .child({.kind = kind::Database, .name = text(r.at(6)), .oid = text(r.at(7))})
                  .child({.kind = kind::Schema, .name = text(r.at(4)), .oid = text(r.at(5))})
                  .child({.kind = kind::Group, .name = group, .oid = {}})
                  .child({.kind = found, .name = text(r.at(2)), .oid = text(r.at(3))});
        out.append(
            {.usedBy = boolean(r.at(0)), .object = {.path = object, .icon = iconFor(found)}});
    }
    return out;
}

Result<TableDef> PgCatalog::table(const ObjectPath &path)
{
    if (Result<void> ok = checkDatabase(path); !ok)
        return fail(ok.error());
    Result<QString> oid = relationOid(path);
    if (!oid)
        return fail(oid.error());
    Result<QList<TableDef>> tables = tablesByOid({*oid});
    if (!tables)
        return fail(tables.error());
    if (tables->isEmpty()) {
        DbError e;
        e.message = QStringLiteral("No such table or view: %1").arg(path.toString());
        return fail(e);
    }
    return tables->first();
}

Result<QList<TableDef>> PgCatalog::tables(const ObjectPath &container)
{
    if (Result<void> ok = checkDatabase(container); !ok)
        return fail(ok.error());
    // The objects children() lists, in its order, read together.
    QStringList oids;
    Result<QList<ObjectNode>> groups = children(container);
    if (!groups)
        return fail(groups.error());
    for (const ObjectNode &g : *groups) {
        if (g.ref.kind != kind::Group
            || (g.ref.name != group::Tables && g.ref.name != group::Views
                && g.ref.name != group::MaterializedViews))
            continue;
        Result<QList<ObjectNode>> nodes = children(container.child(g.ref));
        if (!nodes)
            return fail(nodes.error());
        for (const ObjectNode &n : *nodes) {
            if (n.isSystem)
                continue;
            Result<QString> oid = relationOid(container.child(g.ref).child(n.ref));
            if (!oid)
                return fail(oid.error());
            oids << *oid;
        }
    }
    return tablesByOid(oids);
}

// Tables, views and materialized views by pg_class oid, in that order (unknown oids left out):
// five catalog queries however many there are.
Result<QList<TableDef>> PgCatalog::tablesByOid(const QStringList &oids)
{
    QList<TableDef> out;
    if (oids.isEmpty())
        return out;
    const QList<Value> params{Value::text(u'{' + oids.join(u',') + u'}')};
    QHash<QString, qsizetype> index; // oid -> position in `out`

    auto head = query(m_conn,
                      QStringLiteral("SELECT c.relname, n.nspname, c.relkind, "
                                     "obj_description(c.oid, 'pg_class'), c.reltuples::bigint, "
                                     "c.relpersistence, c.oid "
                                     "FROM pg_catalog.pg_class c "
                                     "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
                                     "WHERE c.oid = ANY($1::oid[])"),
                      params);
    if (!head)
        return fail(head.error());
    QHash<QString, TableDef> byOid;
    for (const Row &h : *head) {
        TableDef t;
        t.name = text(h.at(0));
        t.schema = text(h.at(1));
        const QString relkind = text(h.at(2));
        t.kind = relkind == u"v" ? QString(kind::View)
            : relkind == u"m"    ? QString(kind::MaterializedView)
                                 : QString(kind::Table);
        t.comment = text(h.at(3));
        if (const qint64 rows = integer(h.at(4)); rows >= 0 && t.kind != kind::View)
            t.options.insert(QStringLiteral("rows"), rows);
        if (relkind == u"p")
            t.options.insert(QStringLiteral("partitioned"), true);
        if (text(h.at(5)) == u"u")
            t.options.insert(QStringLiteral("unlogged"), true);
        byOid.insert(text(h.at(6)), t);
    }
    for (const QString &oid : oids) {
        if (const auto it = byOid.constFind(oid); it != byOid.constEnd() && !index.contains(oid)) {
            index.insert(oid, out.size());
            out.append(*it);
        }
    }
    // Each row's table, by the oid in column `at`.
    const auto tableOf = [&](const Row &r, qsizetype at) -> TableDef * {
        const auto it = index.constFind(text(r.at(at)));
        return it == index.constEnd() ? nullptr : &out[*it];
    };

    auto cols = query(
        m_conn,
        QStringLiteral("SELECT a.attname, format_type(a.atttypid, a.atttypmod), a.atttypid, "
                       "a.attnotnull, pg_get_expr(d.adbin, d.adrelid), a.attidentity, "
                       "a.attgenerated, co.collname, col_description(a.attrelid, a.attnum), "
                       // Enum labels in their order, as a JSON array (NULL for other types).
                       "(SELECT json_agg(e.enumlabel ORDER BY e.enumsortorder) "
                       "FROM pg_catalog.pg_enum e WHERE e.enumtypid = a.atttypid), a.attrelid "
                       "FROM pg_catalog.pg_attribute a "
                       "LEFT JOIN pg_catalog.pg_attrdef d "
                       "ON d.adrelid = a.attrelid AND d.adnum = a.attnum "
                       "LEFT JOIN pg_catalog.pg_type ty ON ty.oid = a.atttypid "
                       "LEFT JOIN pg_catalog.pg_collation co "
                       "ON co.oid = a.attcollation AND a.attcollation <> ty.typcollation "
                       "WHERE a.attrelid = ANY($1::oid[]) AND a.attnum > 0 "
                       "AND NOT a.attisdropped ORDER BY a.attrelid, a.attnum"),
        params);
    if (!cols)
        return fail(cols.error());
    for (const Row &r : *cols) {
        TableDef *t = tableOf(r, 10);
        if (!t)
            continue;
        ColumnDef c;
        c.name = text(r.at(0));
        c.type = text(r.at(1));
        c.kind = m_types.kind(static_cast<quint32>(integer(r.at(2))));
        c.nullable = !boolean(r.at(3));
        c.defaultExpr = text(r.at(4));
        const QString identity = text(r.at(5));
        // Generated column ('s' STORED; 'v' VIRTUAL, PostgreSQL 18): the "default" is its
        // expression.
        if (const QString generated = text(r.at(6)); generated == u"s" || generated == u"v") {
            c.generatedExpr = c.defaultExpr;
            c.generatedStored = generated == u"s";
            c.defaultExpr.clear();
        }
        c.autoIncrement = !identity.isEmpty() || c.defaultExpr.startsWith(u"nextval(");
        c.collation = text(r.at(7));
        c.comment = text(r.at(8));
        if (!r.at(9).isNull()) {
            const QJsonArray labels = QJsonDocument::fromJson(text(r.at(9)).toUtf8()).array();
            for (const auto &label : labels)
                c.enumValues << label.toString();
        }
        t->columns.append(c);
    }
    // Views have no constraints, indexes or triggers here (INSTEAD OF triggers aren't shown).
    const auto isView = [&](const TableDef *t) {
        return t && t->kind == kind::View;
    };

    // Constraints, with column names resolved in key order (NOT NULL constraints of PostgreSQL 18
    // are already in ColumnDef::nullable).
    const QString keyNames
        = QStringLiteral("ARRAY(SELECT a.attname FROM unnest(%1) WITH ORDINALITY k(attnum, ord) "
                         "JOIN pg_catalog.pg_attribute a ON a.attrelid = %2 AND a.attnum = "
                         "k.attnum ORDER BY k.ord)");
    auto cons = query(
        m_conn,
        QStringLiteral("SELECT c.conname, c.contype, %1, %2, rn.nspname, rc.relname, "
                       "c.confupdtype, c.confdeltype, pg_get_expr(c.conbin, c.conrelid), "
                       "c.conrelid "
                       "FROM pg_catalog.pg_constraint c "
                       "LEFT JOIN pg_catalog.pg_class rc ON rc.oid = c.confrelid "
                       "LEFT JOIN pg_catalog.pg_namespace rn ON rn.oid = rc.relnamespace "
                       "WHERE c.conrelid = ANY($1::oid[]) "
                       "AND c.contype IN ('p', 'u', 'f', 'c') ORDER BY c.conrelid, c.conname")
            .arg(keyNames.arg(QStringLiteral("c.conkey"), QStringLiteral("c.conrelid")),
                 keyNames.arg(QStringLiteral("c.confkey"), QStringLiteral("c.confrelid"))),
        params);
    if (!cons)
        return fail(cons.error());
    for (const Row &r : *cons) {
        TableDef *t = tableOf(r, 9);
        if (!t || isView(t))
            continue;
        const QString type = text(r.at(1));
        const QString name = text(r.at(0));
        const QStringList columns = strings(r.at(2));
        if (type == u"p") {
            t->primaryKeyName = name;
            t->primaryKey = columns;
        } else if (type == u"u") {
            t->uniques.append({.name = name, .columns = columns, .expression = {}});
        } else if (type == u"c") {
            t->checks.append({.name = name, .columns = {}, .expression = text(r.at(8))});
        } else {
            t->foreignKeys.append({.name = name,
                                   .columns = columns,
                                   .refSchema = text(r.at(4)),
                                   .refTable = text(r.at(5)),
                                   .refColumns = strings(r.at(3)),
                                   .onUpdate = fkAction(text(r.at(6))),
                                   .onDelete = fkAction(text(r.at(7)))});
        }
    }

    auto idx
        = query(m_conn,
                QStringLiteral("SELECT ic.relname, i.indisunique, i.indisprimary, am.amname, "
                               "pg_get_indexdef(i.indexrelid), pg_get_expr(i.indpred, i.indrelid), "
                               "ARRAY(SELECT pg_get_indexdef(i.indexrelid, k, true) "
                               "FROM generate_series(1, i.indnkeyatts) k ORDER BY k), i.indrelid "
                               "FROM pg_catalog.pg_index i "
                               "JOIN pg_catalog.pg_class ic ON ic.oid = i.indexrelid "
                               "JOIN pg_catalog.pg_am am ON am.oid = ic.relam "
                               "WHERE i.indrelid = ANY($1::oid[]) "
                               "ORDER BY i.indrelid, ic.relname"),
                params);
    if (!idx)
        return fail(idx.error());
    for (const Row &r : *idx) {
        TableDef *t = tableOf(r, 7);
        if (!t || isView(t))
            continue;
        t->indexes.append({.name = text(r.at(0)),
                           .columns = strings(r.at(6)),
                           .unique = boolean(r.at(1)),
                           .primary = boolean(r.at(2)),
                           .method = text(r.at(3)),
                           .predicate = text(r.at(5)),
                           .definition = text(r.at(4))});
    }

    auto trg = query(m_conn,
                     QStringLiteral("SELECT tgname, pg_get_triggerdef(oid, true), tgtype, tgrelid "
                                    "FROM pg_catalog.pg_trigger WHERE tgrelid = ANY($1::oid[]) "
                                    "AND NOT tgisinternal ORDER BY tgrelid, tgname"),
                     params);
    if (!trg)
        return fail(trg.error());
    for (const Row &r : *trg) {
        TableDef *t = tableOf(r, 3);
        if (!t || isView(t))
            continue;
        TriggerDef tr;
        tr.name = text(r.at(0));
        tr.definition = text(r.at(1));
        decodeTriggerType(integer(r.at(2)), tr);
        t->triggers.append(tr);
    }
    return out;
}

Result<QString> PgCatalog::tableDdl(const QString &oid)
{
    ObjectPath byOid;
    byOid.parts.append({.kind = kind::Table, .name = {}, .oid = oid});
    Result<TableDef> t = table(byOid);
    if (!t)
        return fail(t.error());
    const QString name = qualified(t->schema, t->name);
    const QList<Value> params{Value::text(oid)};

    QStringList lines;
    for (const ColumnDef &c : t->columns) {
        QString line = QStringLiteral("    %1 %2").arg(ident(c.name), c.type);
        if (!c.collation.isEmpty())
            line += QStringLiteral(" COLLATE ") + ident(c.collation);
        if (!c.generatedExpr.isEmpty())
            line += QStringLiteral(" GENERATED ALWAYS AS (%1) %2")
                        .arg(c.generatedExpr,
                             c.generatedStored ? QStringLiteral("STORED")
                                               : QStringLiteral("VIRTUAL"));
        else if (!c.defaultExpr.isEmpty())
            line += QStringLiteral(" DEFAULT ") + c.defaultExpr;
        if (!c.nullable)
            line += QStringLiteral(" NOT NULL");
        lines << line;
    }
    auto ident_ = query(m_conn,
                        QStringLiteral("SELECT attname, attidentity FROM pg_catalog.pg_attribute "
                                       "WHERE attrelid = $1::oid AND attidentity <> ''"),
                        params);
    if (!ident_)
        return fail(ident_.error());
    for (const Row &r : *ident_) {
        const QString column = QStringLiteral("    %1 ").arg(ident(text(r.at(0))));
        for (QString &line : lines) {
            if (line.startsWith(column)) {
                line += text(r.at(1)) == u"a" ? QStringLiteral(" GENERATED ALWAYS AS IDENTITY")
                                              : QStringLiteral(" GENERATED BY DEFAULT AS IDENTITY");
            }
        }
    }
    auto cons = query(m_conn,
                      QStringLiteral("SELECT conname, pg_get_constraintdef(oid, true) "
                                     "FROM pg_catalog.pg_constraint "
                                     "WHERE conrelid = $1::oid AND contype <> 'n' "
                                     "ORDER BY position(contype IN 'pucxf'), conname"),
                      params);
    if (!cons)
        return fail(cons.error());
    for (const Row &r : *cons)
        lines << QStringLiteral("    CONSTRAINT %1 %2").arg(ident(text(r.at(0))), text(r.at(1)));

    const bool unlogged = t->options.value(QStringLiteral("unlogged")).toBool();
    QString out = QStringLiteral("CREATE %1TABLE %2 (\n%3\n)")
                      .arg(unlogged ? QStringLiteral("UNLOGGED ") : QString(), name,
                           lines.join(QStringLiteral(",\n")));
    if (t->options.value(QStringLiteral("partitioned")).toBool()) {
        auto key = query(m_conn, QStringLiteral("SELECT pg_get_partkeydef($1::oid)"), params);
        if (key && !key->isEmpty())
            out += QStringLiteral(" PARTITION BY ") + text(key->first().at(0));
    }
    out += QStringLiteral(";\n");

    if (!t->comment.isEmpty())
        out += QStringLiteral("\nCOMMENT ON TABLE %1 IS %2;\n").arg(name, literal(t->comment));
    for (const ColumnDef &c : t->columns) {
        if (!c.comment.isEmpty())
            out += QStringLiteral("COMMENT ON COLUMN %1.%2 IS %3;\n")
                       .arg(name, ident(c.name), literal(c.comment));
    }
    // Indexes that do not back a constraint (those are part of the CREATE TABLE).
    auto idx
        = query(m_conn,
                QStringLiteral("SELECT pg_get_indexdef(i.indexrelid) FROM pg_catalog.pg_index i "
                               "WHERE i.indrelid = $1::oid AND NOT EXISTS (SELECT 1 FROM "
                               "pg_catalog.pg_constraint c WHERE c.conindid = i.indexrelid "
                               "AND c.conrelid = i.indrelid) ORDER BY 1"),
                params);
    if (!idx)
        return fail(idx.error());
    if (!idx->isEmpty())
        out += u'\n';
    for (const Row &r : *idx)
        out += text(r.at(0)) + QStringLiteral(";\n");
    if (!t->triggers.isEmpty())
        out += u'\n';
    for (const TriggerDef &tr : t->triggers)
        out += tr.definition + QStringLiteral(";\n");
    return out;
}

Result<QString> PgCatalog::typeDdl(const ObjectPath &path)
{
    Result<TypeDef> t = type(path);
    if (!t)
        return fail(t.error());
    // As typeChanges() creates it, names quoted only where they need it.
    const QString name = qualified(t->schema, t->name);
    const auto collate = [this](const QString &collation) {
        return collation.isEmpty() ? QString() : QStringLiteral(" COLLATE ") + ident(collation);
    };
    QString out;
    if (t->variety == u"enum") {
        QStringList labels;
        for (const TypeMember &m : t->values)
            labels << literal(m.name);
        out = QStringLiteral("CREATE TYPE %1 AS ENUM (%2);\n").arg(name, labels.join(u", "));
    } else if (t->variety == u"domain") {
        out = QStringLiteral("CREATE DOMAIN %1 AS %2").arg(name, t->baseType)
            + collate(t->collation);
        if (!t->defaultValue.isEmpty())
            out += QStringLiteral(" DEFAULT ") + t->defaultValue;
        if (t->notNull)
            out += QStringLiteral(" NOT NULL");
        for (const TypeMember &m : t->checks)
            out += QStringLiteral("\n    CONSTRAINT %1 CHECK (%2)")
                       .arg(ident(m.name), m.expression);
        out += QStringLiteral(";\n");
    } else if (t->variety == u"composite") {
        QStringList attributes;
        for (const TypeMember &m : t->attributes)
            attributes << QStringLiteral("    %1 %2").arg(ident(m.name), m.type)
                    + collate(m.collation);
        out = QStringLiteral("CREATE TYPE %1 AS (\n%2\n);\n")
                  .arg(name, attributes.join(QStringLiteral(",\n")));
    } else {
        QStringList options{QStringLiteral("SUBTYPE = ") + t->subtype};
        if (!t->subtypeOpClass.isEmpty())
            options << QStringLiteral("SUBTYPE_OPCLASS = ") + t->subtypeOpClass;
        if (!t->collation.isEmpty())
            options << QStringLiteral("COLLATION = ") + ident(t->collation);
        if (!t->canonical.isEmpty())
            options << QStringLiteral("CANONICAL = ") + t->canonical;
        if (!t->subtypeDiff.isEmpty())
            options << QStringLiteral("SUBTYPE_DIFF = ") + t->subtypeDiff;
        out = QStringLiteral("CREATE TYPE %1 AS RANGE (%2);\n")
                  .arg(name, options.join(QStringLiteral(", ")));
    }
    if (!t->comment.isEmpty())
        out += QStringLiteral("COMMENT ON %1 %2 IS %3;\n")
                   .arg(t->variety == u"domain" ? QStringLiteral("DOMAIN") : QStringLiteral("TYPE"),
                        name, literal(t->comment));
    return out;
}

Result<TypeDef> PgCatalog::type(const ObjectPath &path)
{
    if (Result<void> ok = checkDatabase(path); !ok)
        return fail(ok.error());
    if (path.isRoot() || path.last().kind != kind::Type)
        return fail(badPath(path));
    QString oid = path.last().oid;
    if (oid.isEmpty()) {
        auto found = query(m_conn,
                           QStringLiteral("SELECT t.oid FROM pg_catalog.pg_type t "
                                          "JOIN pg_catalog.pg_namespace n "
                                          "ON n.oid = t.typnamespace "
                                          "WHERE n.nspname = $1 AND t.typname = $2"),
                           {Value::text(path.find(kind::Schema)), Value::text(path.last().name)});
        if (!found)
            return fail(found.error());
        if (found->isEmpty())
            return fail(badPath(path));
        oid = text(found->first().at(0));
    }
    const QList<Value> params{Value::text(oid)};
    // A collation is shown when it isn't the one the type (or base type) has anyway.
    auto head = query(
        m_conn,
        QStringLiteral(
            "SELECT t.typname, n.nspname, t.typtype, "
            "pg_catalog.format_type(t.typbasetype, t.typtypmod), t.typnotnull, t.typdefault, "
            "CASE WHEN t.typcollation <> 0 AND t.typcollation <> COALESCE(bt.typcollation, 0) "
            "THEN co.collname END, pg_catalog.obj_description(t.oid, 'pg_type'), c.relkind "
            "FROM pg_catalog.pg_type t "
            "JOIN pg_catalog.pg_namespace n ON n.oid = t.typnamespace "
            "LEFT JOIN pg_catalog.pg_type bt ON bt.oid = t.typbasetype "
            "LEFT JOIN pg_catalog.pg_collation co ON co.oid = t.typcollation "
            "LEFT JOIN pg_catalog.pg_class c ON c.oid = t.typrelid "
            "WHERE t.oid = $1::oid"),
        params);
    if (!head)
        return fail(head.error());
    if (head->isEmpty())
        return fail(badPath(path));
    const Row &h = head->first();
    const QString typtype = text(h.at(2));
    TypeDef out;
    out.oid = oid;
    out.name = text(h.at(0));
    out.schema = text(h.at(1));
    out.comment = text(h.at(7));
    const auto member = [](const QString &name) {
        return TypeMember{
            .name = name, .type = {}, .collation = {}, .expression = {}, .origin = name};
    };
    if (typtype == u"e") {
        out.variety = QStringLiteral("enum");
        auto labels = query(m_conn,
                            QStringLiteral("SELECT enumlabel FROM pg_catalog.pg_enum "
                                           "WHERE enumtypid = $1::oid ORDER BY enumsortorder"),
                            params);
        if (!labels)
            return fail(labels.error());
        for (const Row &r : *labels)
            out.values << member(text(r.at(0)));
        return out;
    }
    if (typtype == u"d") {
        out.variety = QStringLiteral("domain");
        out.baseType = text(h.at(3));
        out.notNull = boolean(h.at(4));
        out.defaultValue = text(h.at(5));
        out.collation = text(h.at(6));
        auto checks
            = query(m_conn,
                    QStringLiteral("SELECT conname, pg_catalog.pg_get_constraintdef(oid, true) "
                                   "FROM pg_catalog.pg_constraint "
                                   "WHERE contypid = $1::oid AND contype = 'c' ORDER BY conname"),
                    params);
        if (!checks)
            return fail(checks.error());
        for (const Row &r : *checks) {
            // "CHECK (expression)", as pg_get_constraintdef() writes it.
            QString expression = text(r.at(1));
            if (expression.endsWith(u" NOT VALID"))
                expression.chop(10);
            if (expression.startsWith(u"CHECK (") && expression.endsWith(u')'))
                expression = expression.mid(7, expression.size() - 8);
            TypeMember m = member(text(r.at(0)));
            m.expression = expression;
            out.checks << m;
        }
        return out;
    }
    if (typtype == u"r") {
        out.variety = QStringLiteral("range");
        // The operator class and functions only when they aren't the subtype's defaults.
        auto range = query(
            m_conn,
            QStringLiteral("SELECT pg_catalog.format_type(r.rngsubtype, NULL), "
                           "CASE WHEN r.rngcollation <> 0 AND r.rngcollation <> st.typcollation "
                           "THEN co.collname END, "
                           "CASE WHEN NOT oc.opcdefault THEN oc.opcname END, "
                           "CASE WHEN r.rngcanonical::oid <> 0 THEN r.rngcanonical::text END, "
                           "CASE WHEN r.rngsubdiff::oid <> 0 THEN r.rngsubdiff::text END "
                           "FROM pg_catalog.pg_range r "
                           "JOIN pg_catalog.pg_type st ON st.oid = r.rngsubtype "
                           "JOIN pg_catalog.pg_opclass oc ON oc.oid = r.rngsubopc "
                           "LEFT JOIN pg_catalog.pg_collation co ON co.oid = r.rngcollation "
                           "WHERE r.rngtypid = $1::oid"),
            params);
        if (!range)
            return fail(range.error());
        if (range->isEmpty())
            return fail(badPath(path));
        const Row &r = range->first();
        out.subtype = text(r.at(0));
        out.collation = text(r.at(1));
        out.subtypeOpClass = text(r.at(2));
        out.canonical = text(r.at(3));
        out.subtypeDiff = text(r.at(4));
        return out;
    }
    if (typtype != u"c" || text(h.at(8)) != u"c")
        return fail(DbError::Category::Unsupported,
                    QStringLiteral("Only enums, domains, composite and range types can be "
                                   "edited."));
    out.variety = QStringLiteral("composite");
    auto attributes = query(
        m_conn,
        QStringLiteral("SELECT a.attname, pg_catalog.format_type(a.atttypid, a.atttypmod), "
                       "CASE WHEN a.attcollation <> 0 AND a.attcollation <> at.typcollation "
                       "THEN co.collname END "
                       "FROM pg_catalog.pg_type t "
                       "JOIN pg_catalog.pg_attribute a ON a.attrelid = t.typrelid "
                       "JOIN pg_catalog.pg_type at ON at.oid = a.atttypid "
                       "LEFT JOIN pg_catalog.pg_collation co ON co.oid = a.attcollation "
                       "WHERE t.oid = $1::oid AND a.attnum > 0 AND NOT a.attisdropped "
                       "ORDER BY a.attnum"),
        params);
    if (!attributes)
        return fail(attributes.error());
    for (const Row &r : *attributes) {
        TypeMember m = member(text(r.at(0)));
        m.type = text(r.at(1));
        m.collation = text(r.at(2));
        out.attributes << m;
    }
    return out;
}

Result<QString> PgCatalog::ddl(const ObjectPath &path)
{
    if (Result<void> ok = checkDatabase(path); !ok)
        return fail(ok.error());
    if (path.isRoot())
        return fail(badPath(path));
    const ObjectRef &last = path.last();
    const QString schema = path.find(kind::Schema);
    // One value from one query, as DDL text.
    const auto single = [this](const QString &sql, const QString &oid) -> Result<QString> {
        auto rows = query(m_conn, sql, {Value::text(oid)});
        if (!rows)
            return fail(rows.error());
        if (rows->isEmpty())
            return fail(DbError::Category::Other, QStringLiteral("Object not found"));
        return text(rows->first().at(0));
    };

    if (last.kind == kind::Table) {
        Result<QString> oid = relationOid(path);
        if (!oid)
            return fail(oid.error());
        return tableDdl(*oid);
    }
    if (last.kind == kind::View || last.kind == kind::MaterializedView) {
        Result<QString> oid = relationOid(path);
        if (!oid)
            return fail(oid.error());
        Result<QString> def = single(QStringLiteral("SELECT pg_get_viewdef($1::oid, true)"), *oid);
        if (!def)
            return def;
        const QString name = qualified(schema, last.name);
        if (last.kind == kind::View)
            return QStringLiteral("CREATE OR REPLACE VIEW %1 AS\n%2\n").arg(name, *def);
        QString out = QStringLiteral("CREATE MATERIALIZED VIEW %1 AS\n%2\nWITH DATA;\n")
                          .arg(name, def->chopped(1));
        auto idx = query(m_conn,
                         QStringLiteral("SELECT pg_get_indexdef(indexrelid) "
                                        "FROM pg_catalog.pg_index WHERE indrelid = $1::oid "
                                        "ORDER BY 1"),
                         {Value::text(*oid)});
        if (idx) {
            for (const Row &r : *idx)
                out += text(r.at(0)) + QStringLiteral(";\n");
        }
        return out;
    }
    if (last.kind == kind::Function || last.kind == kind::Procedure)
        return single(QStringLiteral("SELECT pg_get_functiondef($1::oid)"), last.oid);
    if (last.kind == kind::Index)
        return single(QStringLiteral("SELECT pg_get_indexdef($1::oid) || ';'"), last.oid);
    if (last.kind == kind::Trigger)
        return single(QStringLiteral("SELECT pg_get_triggerdef($1::oid, true) || ';'"), last.oid);
    if (last.kind == kind::Constraint) {
        return single(
            QStringLiteral("SELECT format('ALTER TABLE %s ADD CONSTRAINT %I %s;', "
                           "conrelid::regclass, conname, pg_get_constraintdef(oid, true)) "
                           "FROM pg_catalog.pg_constraint WHERE oid = $1::oid"),
            last.oid);
    }
    if (last.kind == kind::Sequence) {
        Result<SequenceDef> sq = sequence(path);
        if (!sq)
            return fail(sq.error());
        const QString name = ident(sq->schema) + u'.' + ident(sq->name);
        QString out
            = QStringLiteral("CREATE SEQUENCE %1 AS %2 INCREMENT BY %3 MINVALUE %4 "
                             "MAXVALUE %5 START WITH %6 CACHE %7%8;\n")
                  .arg(name, sq->dataType, sq->increment, sq->minimum, sq->maximum, sq->start,
                       sq->cache, sq->cycle ? QStringLiteral(" CYCLE") : QString());
        if (!sq->ownedByTable.isEmpty() && !sq->identity)
            out += QStringLiteral("ALTER SEQUENCE %1 OWNED BY %2.%3.%4;\n")
                       .arg(name, ident(sq->schema), ident(sq->ownedByTable),
                            ident(sq->ownedByColumn));
        if (!sq->comment.isEmpty())
            out += QStringLiteral("COMMENT ON SEQUENCE %1 IS %2;\n")
                       .arg(name, literal(sq->comment));
        return out;
    }
    if (last.kind == kind::Type)
        return typeDdl(path);
    if (last.kind == kind::Schema) {
        return single(QStringLiteral("SELECT format('CREATE SCHEMA %I AUTHORIZATION %I;', nspname, "
                                     "pg_get_userbyid(nspowner)) "
                                     "FROM pg_catalog.pg_namespace WHERE oid = $1::oid"),
                      last.oid);
    }
    if (last.kind == kind::Extension) {
        // By its OID, or its name for a path without one (a new extension's).
        Result<ExtensionDef> e = extension(path);
        if (!e)
            return fail(e.error());
        return single(
            QStringLiteral("SELECT format('CREATE EXTENSION %I WITH SCHEMA %I VERSION %L;', "
                           "e.extname, n.nspname, e.extversion) "
                           "FROM pg_catalog.pg_extension e "
                           "JOIN pg_catalog.pg_namespace n ON n.oid = e.extnamespace "
                           "WHERE e.oid = $1::oid"),
            e->oid);
    }
    if (last.kind == kind::Role) {
        // What creates it as it is (without its password, which can't be read), as the editor
        // would.
        Result<RoleDef> role = this->role(path);
        if (!role)
            return fail(role.error());
        Result<DdlPlan> plan = dialect().roleChanges({.before = {}, .after = *role});
        if (!plan)
            return fail(plan.error());
        QString out;
        for (const DdlStep &step : plan->steps)
            out += step.shown() + QStringLiteral(";\n");
        return out;
    }
    if (last.kind == kind::Database) {
        return single(QStringLiteral("SELECT format('CREATE DATABASE %I WITH OWNER = %I "
                                     "ENCODING = %L TEMPLATE = template0;', datname, "
                                     "pg_get_userbyid(datdba), pg_encoding_to_char(encoding)) "
                                     "FROM pg_catalog.pg_database WHERE oid = $1::oid"),
                      last.oid);
    }
    return fail(badPath(path));
}

namespace {

bool isOid(const QString &text)
{
    return !text.isEmpty() && std::ranges::all_of(text, [](QChar c) { return c.isDigit(); });
}

} // namespace

Result<ExtensionDef> PgCatalog::extension(const ObjectPath &path)
{
    if (Result<void> ok = checkDatabase(path); !ok)
        return fail(ok.error());
    if (path.isRoot() || path.last().kind != kind::Extension)
        return fail(badPath(path));
    const QString select = QStringLiteral(
        "SELECT e.extname, n.nspname, e.extversion, "
        "pg_catalog.obj_description(e.oid, 'pg_extension'), e.extrelocatable, e.oid "
        "FROM pg_catalog.pg_extension e "
        "JOIN pg_catalog.pg_namespace n ON n.oid = e.extnamespace ");
    // By its OID; a new one's path (or one typed) by its name.
    auto head = isOid(path.last().oid)
        ? query(m_conn, select + QStringLiteral("WHERE e.oid = $1::oid"),
                {Value::text(path.last().oid)})
        : query(m_conn, select + QStringLiteral("WHERE e.extname = $1"),
                {Value::text(path.last().name)});
    if (!head)
        return fail(head.error());
    if (head->isEmpty())
        return fail(badPath(path));
    const Row &h = head->first();
    ExtensionDef out;
    out.name = text(h.at(0));
    out.schema = text(h.at(1));
    out.version = text(h.at(2));
    out.comment = text(h.at(3));
    out.relocatable = boolean(h.at(4));
    out.oid = text(h.at(5));
    // The versions an update reaches from this one (each a path of the extension's scripts).
    auto updates
        = query(m_conn,
                QStringLiteral("SELECT target FROM pg_catalog.pg_extension_update_paths($1) "
                               "WHERE source = $2 AND path IS NOT NULL "
                               "ORDER BY target COLLATE \"C\" DESC"),
                {Value::text(out.name), Value::text(out.version)});
    if (!updates)
        return fail(updates.error());
    for (const Row &r : *updates)
        out.updates << text(r.at(0));
    // Its objects, with the tree's path where the tree lists their kind.
    auto members = query(
        m_conn,
        QStringLiteral(
            "SELECT i.type, i.identity, x.k, x.name, x.oid, n.nspname, n.oid, db.datname, db.oid "
            "FROM pg_catalog.pg_depend d "
            "CROSS JOIN LATERAL pg_catalog.pg_identify_object(d.classid, d.objid, 0) i "
            "LEFT JOIN LATERAL ("
            "SELECT CASE c.relkind WHEN 'v' THEN 'view' WHEN 'm' THEN 'matview' "
            "WHEN 'S' THEN 'sequence' ELSE 'table' END, c.relname, c.oid, c.relnamespace "
            "FROM pg_catalog.pg_class c WHERE d.classid = 'pg_catalog.pg_class'::regclass "
            "AND c.oid = d.objid AND c.relkind IN ('r', 'p', 'v', 'm', 'S') "
            "UNION ALL SELECT CASE p.prokind WHEN 'p' THEN 'procedure' ELSE 'function' END, "
            "p.proname, p.oid, p.pronamespace FROM pg_catalog.pg_proc p "
            "WHERE d.classid = 'pg_catalog.pg_proc'::regclass AND p.oid = d.objid "
            "UNION ALL SELECT 'type', t.typname, t.oid, t.typnamespace "
            "FROM pg_catalog.pg_type t LEFT JOIN pg_catalog.pg_class tc ON tc.oid = t.typrelid "
            "WHERE d.classid = 'pg_catalog.pg_type'::regclass AND t.oid = d.objid "
            "AND (t.typtype IN ('d', 'e', 'r') OR (t.typtype = 'c' AND tc.relkind = 'c'))"
            ") x(k, name, oid, nsp) ON true "
            "LEFT JOIN pg_catalog.pg_namespace n ON n.oid = x.nsp "
            "JOIN pg_catalog.pg_database db ON db.datname = current_database() "
            "WHERE d.refclassid = 'pg_catalog.pg_extension'::regclass AND d.refobjid = $1::oid "
            "AND d.deptype = 'e' "
            "ORDER BY i.type COLLATE \"C\", i.identity COLLATE \"C\""),
        {Value::text(out.oid)});
    if (!members)
        return fail(members.error());
    for (const Row &r : *members) {
        ExtensionMember m{.kind = text(r.at(0)), .name = text(r.at(1)), .object = {}};
        const QString k = text(r.at(2));
        if (!k.isEmpty()) {
            const QLatin1StringView found = k == u"type" ? kind::Type
                : k == u"function"                       ? kind::Function
                : k == u"procedure"                      ? kind::Procedure
                : k == u"view"                           ? kind::View
                : k == u"matview"                        ? kind::MaterializedView
                : k == u"sequence"                       ? kind::Sequence
                                                         : kind::Table;
            const QLatin1StringView group = found == kind::Type ? group::Types
                : found == kind::Function                       ? group::Functions
                : found == kind::Procedure                      ? group::Procedures
                                                                : catalog::groupOf(found);
            m.object.path
                = ObjectPath{}
                      .child({.kind = kind::Database, .name = text(r.at(7)), .oid = text(r.at(8))})
                      .child({.kind = kind::Schema, .name = text(r.at(5)), .oid = text(r.at(6))})
                      .child({.kind = kind::Group, .name = group, .oid = {}})
                      .child({.kind = found, .name = text(r.at(3)), .oid = text(r.at(4))});
            m.object.icon = iconFor(found);
        }
        out.members << m;
    }
    return out;
}

Result<QList<DependencyDef>> PgCatalog::extensionDependencies(const ObjectPath &path)
{
    Result<ExtensionDef> e = extension(path);
    if (!e)
        return fail(e.error());
    // Extensions depend on the ones they require (CREATE EXTENSION records it).
    auto rows = query(
        m_conn,
        QStringLiteral(
            "SELECT * FROM (SELECT d.objid = $1::oid AS uses, x.extname, x.oid, db.datname, "
            "db.oid AS db_oid FROM pg_catalog.pg_depend d "
            "JOIN pg_catalog.pg_extension x ON x.oid = CASE WHEN d.objid = $1::oid "
            "THEN d.refobjid ELSE d.objid END "
            "JOIN pg_catalog.pg_database db ON db.datname = current_database() "
            "WHERE d.classid = 'pg_catalog.pg_extension'::regclass "
            "AND d.refclassid = 'pg_catalog.pg_extension'::regclass "
            "AND (d.objid = $1::oid OR d.refobjid = $1::oid) AND d.objid <> d.refobjid) found "
            "ORDER BY uses DESC, extname COLLATE \"C\""),
        {Value::text(e->oid)});
    if (!rows)
        return fail(rows.error());
    QList<DependencyDef> out;
    for (const Row &r : *rows) {
        const ObjectPath object
            = ObjectPath{}
                  .child({.kind = kind::Database, .name = text(r.at(3)), .oid = text(r.at(4))})
                  .child({.kind = kind::Group, .name = group::Extensions, .oid = {}})
                  .child({.kind = kind::Extension, .name = text(r.at(1)), .oid = text(r.at(2))});
        out.append({.usedBy = !boolean(r.at(0)),
                    .object = {.path = object, .icon = iconFor(kind::Extension)}});
    }
    return out;
}

Result<QString> PgCatalog::extensionOf(const ObjectPath &path)
{
    if (Result<void> ok = checkDatabase(path); !ok)
        return fail(ok.error());
    if (path.isRoot())
        return QString();
    const QString k = path.last().kind;
    QString catalogTable;
    QString oid = path.last().oid;
    if (k == kind::Table || k == kind::View || k == kind::MaterializedView || k == kind::Sequence) {
        catalogTable = QStringLiteral("pg_class");
        Result<QString> relation = relationOid(path);
        if (!relation)
            return fail(relation.error());
        oid = *relation;
    } else if (k == kind::Function || k == kind::Procedure) {
        catalogTable = QStringLiteral("pg_proc");
    } else if (k == kind::Type) {
        catalogTable = QStringLiteral("pg_type");
    }
    if (catalogTable.isEmpty() || !isOid(oid))
        return QString();
    auto rows = query(m_conn,
                      QStringLiteral("SELECT e.extname FROM pg_catalog.pg_depend d "
                                     "JOIN pg_catalog.pg_extension e ON e.oid = d.refobjid "
                                     "WHERE d.classid = 'pg_catalog.%1'::regclass "
                                     "AND d.objid = $1::oid AND d.deptype = 'e' "
                                     "AND d.refclassid = 'pg_catalog.pg_extension'::regclass")
                          .arg(catalogTable),
                      {Value::text(oid)});
    if (!rows)
        return fail(rows.error());
    return rows->isEmpty() ? QString() : text(rows->first().at(0));
}

Result<RoleDef> PgCatalog::role(const ObjectPath &path)
{
    if (path.isRoot() || path.last().kind != kind::Role)
        return fail(badPath(path));
    // pg_roles: readable by every role (pg_authid isn't); the password never shows.
    const QString select = QStringLiteral(
        "SELECT rolname, rolcanlogin, CASE WHEN rolvaliduntil = 'infinity' THEN NULL "
        "ELSE rolvaliduntil::text END, rolconnlimit, rolsuper, rolcreatedb, rolcreaterole, "
        "rolinherit, rolreplication, rolbypassrls, "
        "pg_catalog.shobj_description(oid, 'pg_authid'), oid "
        "FROM pg_catalog.pg_roles ");
    // By its OID (a renamed role keeps it); a new one's path (or one typed) by its name.
    auto head = isOid(path.last().oid)
        ? query(m_conn, select + QStringLiteral("WHERE oid = $1::oid"),
                {Value::text(path.last().oid)})
        : query(m_conn, select + QStringLiteral("WHERE rolname = $1"),
                {Value::text(path.last().name)});
    if (!head)
        return fail(head.error());
    if (head->isEmpty())
        return fail(badPath(path));
    const Row &h = head->first();
    RoleDef out;
    out.name = text(h.at(0));
    out.canLogin = boolean(h.at(1));
    out.validUntil = text(h.at(2));
    out.connectionLimit = static_cast<int>(h.at(3).toInt());
    out.superuser = boolean(h.at(4));
    out.createDb = boolean(h.at(5));
    out.createRole = boolean(h.at(6));
    out.inherit = boolean(h.at(7));
    out.replication = boolean(h.at(8));
    out.bypassRls = boolean(h.at(9));
    out.comment = text(h.at(10));
    out.oid = text(h.at(11));
    // Its memberships both ways (PostgreSQL 16 keeps one per grantor: admin if any has it).
    auto memberships
        = query(m_conn,
                QStringLiteral("SELECT m.member = $1::oid, r.rolname, bool_or(m.admin_option) "
                               "FROM pg_catalog.pg_auth_members m "
                               "JOIN pg_catalog.pg_roles r ON r.oid = CASE WHEN m.member = $1::oid "
                               "THEN m.roleid ELSE m.member END "
                               "WHERE m.member = $1::oid OR m.roleid = $1::oid "
                               "GROUP BY 1, 2 ORDER BY 1 DESC, r.rolname COLLATE \"C\""),
                {Value::text(out.oid)});
    if (!memberships)
        return fail(memberships.error());
    for (const Row &r : *memberships) {
        (boolean(r.at(0)) ? out.memberOf : out.members)
            << RoleMembership{.role = text(r.at(1)), .admin = boolean(r.at(2))};
    }
    if (Result<void> ok = readPrivileges(out); !ok)
        return fail(ok.error());
    return out;
}

// Its privileges (decision 268): on every database, and on the schemas, relations and
// routines of this one; not those it holds as an owner, and once whoever granted them.
Result<void> PgCatalog::readPrivileges(RoleDef &role)
{
    const Value oid = Value::text(role.oid);
    auto grants = query(
        m_conn,
        QStringLiteral(
            "SELECT o.kind, o.schema, o.name, o.args, a.privilege_type, bool_or(a.is_grantable) "
            "FROM ("
            "SELECT 0 AS ord, 'database' AS kind, '' AS schema, d.datname AS name, '' AS args, "
            "d.datacl AS acl, d.datdba AS owner FROM pg_catalog.pg_database d "
            "UNION ALL SELECT 1, 'schema', '', n.nspname, '', n.nspacl, n.nspowner "
            "FROM pg_catalog.pg_namespace n "
            "UNION ALL SELECT 2, CASE c.relkind WHEN 'S' THEN 'sequence' WHEN 'v' THEN 'view' "
            "WHEN 'm' THEN 'matview' ELSE 'table' END, n.nspname, c.relname, '', c.relacl, "
            "c.relowner FROM pg_catalog.pg_class c "
            "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace "
            "WHERE c.relkind IN ('r', 'p', 'v', 'm', 'S', 'f') "
            "UNION ALL SELECT 3, CASE p.prokind WHEN 'p' THEN 'procedure' ELSE 'function' END, "
            "n.nspname, p.proname, pg_catalog.pg_get_function_identity_arguments(p.oid), "
            "p.proacl, p.proowner FROM pg_catalog.pg_proc p "
            "JOIN pg_catalog.pg_namespace n ON n.oid = p.pronamespace "
            "WHERE p.prokind IN ('f', 'p')"
            ") o, LATERAL pg_catalog.aclexplode(o.acl) a "
            "WHERE a.grantee = $1::oid AND a.grantee <> o.owner "
            "GROUP BY o.ord, o.kind, o.schema, o.name, o.args, a.privilege_type "
            "ORDER BY o.ord, o.schema COLLATE \"C\", o.name COLLATE \"C\", o.args, o.kind"),
        {oid});
    if (!grants)
        return fail(grants.error());
    for (const Row &r : *grants) {
        role.privileges << PrivilegeGrant{.object = {.kind = text(r.at(0)),
                                                     .schema = text(r.at(1)),
                                                     .name = text(r.at(2)),
                                                     .arguments = text(r.at(3))},
                                          .privilege = text(r.at(4)),
                                          .grantOption = boolean(r.at(5))};
    }
    auto defaults = query(
        m_conn,
        QStringLiteral(
            "SELECT pg_catalog.pg_get_userbyid(d.defaclrole), coalesce(n.nspname, ''), "
            "CASE d.defaclobjtype WHEN 'r' THEN 'tables' WHEN 'S' THEN 'sequences' "
            "WHEN 'f' THEN 'functions' WHEN 'T' THEN 'types' ELSE 'schemas' END, "
            "a.privilege_type, bool_or(a.is_grantable) "
            "FROM pg_catalog.pg_default_acl d "
            "LEFT JOIN pg_catalog.pg_namespace n ON n.oid = d.defaclnamespace, "
            "LATERAL pg_catalog.aclexplode(d.defaclacl) a "
            "WHERE a.grantee = $1::oid AND a.grantee <> d.defaclrole "
            "AND d.defaclobjtype IN ('r', 'S', 'f', 'T', 'n') "
            "GROUP BY 1, 2, 3, 4 ORDER BY pg_catalog.pg_get_userbyid(d.defaclrole) COLLATE \"C\", "
            "coalesce(n.nspname, '') COLLATE \"C\", 3"),
        {oid});
    if (!defaults)
        return fail(defaults.error());
    for (const Row &r : *defaults) {
        role.defaultPrivileges << DefaultPrivilege{.owner = text(r.at(0)),
                                                   .schema = text(r.at(1)),
                                                   .objects = text(r.at(2)),
                                                   .privilege = text(r.at(3)),
                                                   .grantOption = boolean(r.at(4))};
    }
    auto columns = query(
        m_conn,
        QStringLiteral(
            "SELECT format('%I.%I (%I): %s', n.nspname, c.relname, t.attname, "
            "string_agg(DISTINCT a.privilege_type, ', ')) "
            "FROM pg_catalog.pg_attribute t JOIN pg_catalog.pg_class c ON c.oid = t.attrelid "
            "JOIN pg_catalog.pg_namespace n ON n.oid = c.relnamespace, "
            "LATERAL pg_catalog.aclexplode(t.attacl) a "
            "WHERE a.grantee = $1::oid AND NOT t.attisdropped "
            "GROUP BY n.nspname, c.relname, t.attname, t.attnum "
            "ORDER BY n.nspname COLLATE \"C\", c.relname COLLATE \"C\", t.attnum"),
        {oid});
    if (!columns)
        return fail(columns.error());
    for (const Row &r : *columns)
        role.columnPrivileges << text(r.at(0));
    sortPrivileges(
        role.privileges, [](const PrivilegeGrant &g) { return g.object; },
        [](const PrivilegeGrant &g) { return g.object.kind; });
    sortPrivileges(
        role.defaultPrivileges,
        [](const DefaultPrivilege &d) { return std::tuple(d.owner, d.schema, d.objects); },
        [](const DefaultPrivilege &d) { return d.objects; });
    return {};
}

} // namespace owl::postgres
