// SPDX-License-Identifier: GPL-3.0-or-later
#include "sqlitecatalog.h"

#include "owl/core/catalogsupport.h"
#include "sqlitecreatetable.h"
#include "sqlitedialect.h"

#include <QRegularExpression>

namespace owl::sqlite {

using namespace Qt::StringLiterals;

using catalog::boolean;
using catalog::integer;
using catalog::query;
using catalog::text;

namespace {

const SqliteDialect &dialect()
{
    static const SqliteDialect d;
    return d;
}

QString ident(const QString &name)
{
    return dialect().quoteIdentifier(name);
}

QString literal(const QString &s)
{
    return dialect().quoteLiteral(Value::text(s));
}

ObjectNode node(QLatin1StringView kind, const QString &name, bool hasChildren,
                QStringView iconDetail = {})
{
    ObjectNode n;
    n.ref = {.kind = kind, .name = name, .oid = {}};
    n.displayName = name;
    n.icon = iconFor(kind, iconDetail);
    n.hasChildren = hasChildren;
    return n;
}

// The table or view a path points at (or lies below).
struct Target
{
    QString database;
    QString name;
    QString kind; // kind::Table / kind::View
};

std::optional<Target> targetOf(const ObjectPath &path)
{
    Target t;
    t.database = path.find(kind::Database);
    for (const ObjectRef &r : path.parts) {
        if (r.kind == kind::Table || r.kind == kind::View) {
            t.name = r.name;
            t.kind = r.kind;
        }
    }
    if (t.database.isEmpty() || t.name.isEmpty())
        return std::nullopt;
    return t;
}

DbError badPath(const ObjectPath &path)
{
    DbError e;
    e.category = DbError::Category::Unsupported;
    e.message = QStringLiteral("No catalog entry for %1").arg(path.toString());
    return e;
}

// "BEFORE UPDATE OF x ON t" → timing and events from a CREATE TRIGGER statement.
void parseTrigger(const QString &sql, TriggerDef &t)
{
    static const QRegularExpression re(
        QStringLiteral("\\b(BEFORE|AFTER|INSTEAD\\s+OF)\\s+(INSERT|UPDATE|DELETE)\\b"),
        QRegularExpression::CaseInsensitiveOption);
    const QRegularExpressionMatch m = re.match(sql);
    t.timing = m.hasMatch() ? m.captured(1).toUpper().simplified() : QStringLiteral("BEFORE");
    if (m.hasMatch())
        t.events = {m.captured(2).toUpper()};
}

} // namespace

ValueKind kindForDeclaredType(const QString &declared)
{
    // SQLite type affinity rules (https://sqlite.org/datatype3.html §3.1).
    const QString t = declared.toUpper();
    if (t.isEmpty())
        return ValueKind::Unknown;
    if (t.contains(QLatin1String("BOOL")))
        return ValueKind::Bool;
    if (t.contains(QLatin1String("JSON")))
        return ValueKind::Json;
    if (t.contains(QLatin1String("INT")))
        return ValueKind::Int;
    if (t.contains(QLatin1String("CHAR")) || t.contains(QLatin1String("CLOB"))
        || t.contains(QLatin1String("TEXT")))
        return ValueKind::Text;
    if (t.contains(QLatin1String("BLOB")))
        return ValueKind::Bytes;
    if (t.contains(QLatin1String("REAL")) || t.contains(QLatin1String("FLOA"))
        || t.contains(QLatin1String("DOUB")))
        return ValueKind::Double;
    return ValueKind::Decimal; // NUMERIC affinity
}

// Tables and views of every attached database, not sqlite_* ones (decision 221): each database
// answers its best `limit`, and the lists are merged.
Result<QList<FoundObject>> SqliteCatalog::search(const QString &typed, int limit)
{
    auto dbs = query(m_conn, QStringLiteral("PRAGMA database_list"));
    if (!dbs)
        return fail(dbs.error());
    const catalog::SearchPatterns patterns = catalog::searchPatterns(typed);
    QList<FoundObject> out;
    for (const catalog::Row &db : *dbs) {
        const QString database = text(db.at(1));
        auto rows = query(
            m_conn,
            QStringLiteral("SELECT name, type FROM %1.sqlite_schema "
                           "WHERE type IN ('table', 'view') AND name NOT LIKE 'sqlite!_%' "
                           "ESCAPE '!' AND lower(name) LIKE ? ESCAPE '!' "
                           "ORDER BY lower(name) LIKE ? ESCAPE '!' DESC, "
                           "lower(name) LIKE ? ESCAPE '!' DESC, length(name), name LIMIT %2")
                .arg(ident(database))
                .arg(qMax(0, limit)),
            {Value::text(patterns.subsequence), Value::text(patterns.prefix),
             Value::text(patterns.contains)});
        if (!rows)
            return fail(rows.error());
        for (const catalog::Row &r : *rows) {
            const QLatin1StringView k = text(r.at(1)) == u"view" ? kind::View : kind::Table;
            const ObjectPath path
                = ObjectPath{}
                      .child({.kind = kind::Database, .name = database, .oid = {}})
                      .child({.kind = kind::Group, .name = catalog::groupOf(k), .oid = {}})
                      .child({.kind = k, .name = text(r.at(0)), .oid = {}});
            out.append({.path = path, .icon = iconFor(k)});
        }
    }
    catalog::rankFound(out, typed, limit);
    return out;
}

Result<QList<SearchTable>> SqliteCatalog::searchableColumns(const ObjectPath &container)
{
    QStringList databases;
    if (const QString asked = container.find(kind::Database); !asked.isEmpty()) {
        databases << asked;
    } else {
        auto dbs = query(m_conn, QStringLiteral("PRAGMA database_list"));
        if (!dbs)
            return fail(dbs.error());
        for (const catalog::Row &db : *dbs)
            databases << text(db.at(1));
    }
    QList<SearchTable> out;
    const auto addTable
        = [&out](const QString &database, const QString &name, const QString &type) {
              const QLatin1StringView k = type == u"view" ? kind::View : kind::Table;
              const ObjectPath path
                  = ObjectPath{}
                        .child({.kind = kind::Database, .name = database, .oid = {}})
                        .child({.kind = kind::Group, .name = catalog::groupOf(k), .oid = {}})
                        .child({.kind = k, .name = name, .oid = {}});
              out.append({.path = path, .kind = k, .columns = {}});
          };
    const auto addColumn = [&out](const QString &name, const QString &type) {
        const ValueKind valueKind = kindForDeclaredType(type);
        if (valueKind == ValueKind::Bytes)
            return;
        // Columns without a declared type hold anything, usually text.
        out.last().columns.append({.name = name,
                                   .type = type,
                                   .kind = valueKind,
                                   .textLike = valueKind == ValueKind::Text
                                       || valueKind == ValueKind::Json
                                       || valueKind == ValueKind::Unknown});
    };
    const QString objects = QStringLiteral("FROM %1.sqlite_schema m "
                                           "WHERE m.type IN ('table', 'view') "
                                           "AND m.name NOT LIKE 'sqlite!_%' ESCAPE '!' ");
    for (const QString &database : std::as_const(databases)) {
        auto rows = query(m_conn,
                          QStringLiteral("SELECT m.name, m.type, p.name, p.type "
                                         "FROM %1.sqlite_schema m "
                                         "LEFT JOIN pragma_table_info(m.name, ?) p "
                                         "WHERE m.type IN ('table', 'view') "
                                         "AND m.name NOT LIKE 'sqlite!_%' ESCAPE '!' "
                                         "ORDER BY m.name, p.cid")
                              .arg(ident(database)),
                          {Value::text(database)});
        if (rows) {
            for (const catalog::Row &r : *rows) {
                const QString name = text(r.at(0));
                if (out.isEmpty() || out.last().path.last().name != name
                    || out.last().path.find(kind::Database) != database)
                    addTable(database, name, text(r.at(1)));
                if (!r.at(2).isNull())
                    addColumn(text(r.at(2)), text(r.at(3)));
            }
            continue;
        }
        // An object whose columns can't be read (a view over a dropped table) fails the join:
        // read each one's columns on its own, and list those without any.
        const QString list = u"SELECT m.name, m.type "_s + objects + u"ORDER BY m.name"_s;
        auto names = query(m_conn, list.arg(ident(database)));
        if (!names)
            return fail(names.error());
        for (const catalog::Row &n : *names) {
            addTable(database, text(n.at(0)), text(n.at(1)));
            auto columns = query(m_conn,
                                 QStringLiteral("SELECT name, type FROM pragma_table_info(?, ?) "
                                                "ORDER BY cid"),
                                 {n.at(0), Value::text(database)});
            if (!columns)
                continue;
            for (const catalog::Row &c : *columns)
                addColumn(text(c.at(0)), text(c.at(1)));
        }
    }
    catalog::sortSearchTables(out);
    return out;
}

Result<QList<ObjectNode>> SqliteCatalog::children(const ObjectPath &path)
{
    QList<ObjectNode> out;
    if (path.isRoot()) {
        auto dbs = query(m_conn, QStringLiteral("PRAGMA database_list"));
        if (!dbs)
            return fail(dbs.error());
        for (const catalog::Row &row : *dbs) {
            const QString name = text(row.at(1));
            if (name == u"temp") {
                auto used
                    = query(m_conn, QStringLiteral("SELECT count(*) FROM temp.sqlite_schema"));
                if (!used || used->isEmpty() || integer(used->first().at(0)) == 0)
                    continue;
            }
            ObjectNode n = node(kind::Database, name, true);
            n.badges.insert(QStringLiteral("file"), text(row.at(2)));
            out.append(n);
        }
        return out;
    }

    const ObjectRef &last = path.last();
    const QString db = path.find(kind::Database);
    if (path.depth() == 1 && last.kind == kind::Database) {
        return QList<ObjectNode>{groupNode(group::Tables), groupNode(group::Views),
                                 groupNode(group::Indexes), groupNode(group::Triggers)};
    }

    if (path.depth() == 2 && last.kind == kind::Group) {
        static const QHash<QString, std::pair<QString, QLatin1StringView>> types{
            {group::Tables, {QStringLiteral("table"), kind::Table}},
            {group::Views, {QStringLiteral("view"), kind::View}},
            {group::Indexes, {QStringLiteral("index"), kind::Index}},
            {group::Triggers, {QStringLiteral("trigger"), kind::Trigger}},
        };
        const auto type = types.value(last.name);
        if (type.first.isEmpty())
            return fail(badPath(path));
        auto rows = query(m_conn,
                          QStringLiteral("SELECT name, tbl_name FROM %1.sqlite_schema "
                                         "WHERE type = ? ORDER BY name")
                              .arg(ident(db)),
                          {Value::text(type.first)});
        if (!rows)
            return fail(rows.error());
        const bool expandable = type.second == kind::Table || type.second == kind::View;
        for (const catalog::Row &row : *rows) {
            ObjectNode n = node(type.second, text(row.at(0)), expandable);
            n.isSystem = n.ref.name.startsWith(u"sqlite_");
            if (!expandable)
                n.badges.insert(QStringLiteral("table"), text(row.at(1)));
            out.append(n);
        }
        return out;
    }

    const std::optional<Target> target = targetOf(path);
    if (!target)
        return fail(badPath(path));
    if (last.kind == kind::Table)
        return QList<ObjectNode>{groupNode(group::Columns), groupNode(group::Indexes),
                                 groupNode(group::Constraints), groupNode(group::Triggers)};
    if (last.kind == kind::View)
        return QList<ObjectNode>{groupNode(group::Columns)};
    if (last.kind != kind::Group)
        return out; // leaves

    Result<TableDef> def = table(path);
    if (!def)
        return fail(def.error());
    if (last.name == group::Columns) {
        for (const ColumnDef &c : def->columns) {
            const bool pk = def->primaryKey.contains(c.name);
            ObjectNode n = node(kind::Column, c.name, false, pk ? u"primary" : u"");
            n.badges.insert(QStringLiteral("type"), c.type);
            n.badges.insert(QStringLiteral("nullable"), c.nullable);
            out.append(n);
        }
    } else if (last.name == group::Indexes) {
        for (const IndexDef &i : def->indexes) {
            ObjectNode n = node(kind::Index, i.name, false);
            n.isSystem = i.name.startsWith(u"sqlite_autoindex_");
            n.badges.insert(QStringLiteral("columns"), i.columns.join(u", "));
            n.badges.insert(QStringLiteral("unique"), i.unique);
            out.append(n);
        }
    } else if (last.name == group::Constraints) {
        if (!def->primaryKey.isEmpty()) {
            ObjectNode n = node(kind::Constraint, QStringLiteral("PRIMARY KEY"), false, u"primary");
            n.displayName = QStringLiteral("PRIMARY KEY (%1)").arg(def->primaryKey.join(u", "));
            out.append(n);
        }
        for (const ConstraintDef &u : def->uniques) {
            ObjectNode n = node(kind::Constraint, u.name, false, u"unique");
            n.displayName = QStringLiteral("UNIQUE (%1)").arg(u.columns.join(u", "));
            out.append(n);
        }
        for (const ForeignKeyDef &fk : def->foreignKeys) {
            ObjectNode n = node(kind::Constraint, fk.name, false, u"foreign");
            n.displayName
                = QStringLiteral("(%1) → %2(%3)")
                      .arg(fk.columns.join(u", "), fk.refTable, fk.refColumns.join(u", "));
            out.append(n);
        }
    } else if (last.name == group::Triggers) {
        for (const TriggerDef &t : def->triggers) {
            ObjectNode n = node(kind::Trigger, t.name, false);
            n.badges.insert(QStringLiteral("timing"), t.timing);
            out.append(n);
        }
    }
    return out;
}

// The affinity names first, then common declared types (any name is taken; decision 163); one
// kind of index.
Result<EditChoices> SqliteCatalog::editChoices(const ObjectPath &path)
{
    static const QStringList types{
        u"INTEGER"_s, u"TEXT"_s,    u"REAL"_s,   u"BLOB"_s,     u"NUMERIC"_s,
        u"ANY"_s,     u"BOOLEAN"_s, u"DATE"_s,   u"DATETIME"_s, u"TIMESTAMP"_s,
        u"VARCHAR"_s, u"DECIMAL"_s, u"DOUBLE"_s, u"JSON"_s,
    };
    // A trigger's table to pick: the database's tables and views.
    QStringList tables;
    const QString db = path.find(kind::Database);
    if (!db.isEmpty()) {
        auto rows = query(m_conn,
                          QStringLiteral("SELECT name FROM %1.sqlite_schema "
                                         "WHERE type IN ('table', 'view') "
                                         "AND name NOT LIKE 'sqlite!_%' ESCAPE '!' ORDER BY name")
                              .arg(ident(db)));
        if (!rows)
            return fail(rows.error());
        for (const catalog::Row &row : *rows)
            tables << text(row.at(0));
    }
    return EditChoices{.types = types,
                       .indexMethods = {},
                       .languages = {},
                       .tables = tables,
                       .triggerFunctions = {},
                       .extensions = {},
                       .schemas = {},
                       .roles = {},
                       .users = {},
                       .authPlugins = {},
                       .accounts = {},
                       .privileges = {},
                       .privilegeObjects = {},
                       .defaultPrivileges = {}};
}

Result<TableDef> SqliteCatalog::table(const ObjectPath &path)
{
    const std::optional<Target> target = targetOf(path);
    if (!target)
        return fail(badPath(path));
    const QString db = ident(target->database);
    const QString name = literal(target->name);

    TableDef t;
    t.schema = target->database;
    t.name = target->name;
    t.kind = target->kind;

    auto info = query(m_conn, QStringLiteral("PRAGMA %1.table_list(%2)").arg(db, name));
    if (!info)
        return fail(info.error());
    if (info->isEmpty()) {
        DbError e;
        e.message = QStringLiteral("No such table or view: %1").arg(target->name);
        return fail(e);
    }
    // schema, name, type, ncol, wr, strict
    const catalog::Row &tl = info->first();
    t.kind = text(tl.at(2)) == u"view" ? QString(kind::View) : QString(kind::Table);
    if (boolean(tl.at(4)))
        t.options.insert(QStringLiteral("withoutRowid"), true);
    if (boolean(tl.at(5)))
        t.options.insert(QStringLiteral("strict"), true);

    // cid, name, type, notnull, dflt_value, pk, hidden
    auto cols = query(m_conn, QStringLiteral("PRAGMA %1.table_xinfo(%2)").arg(db, name));
    if (!cols)
        return fail(cols.error());
    QList<std::pair<qint64, QString>> pk;
    for (const catalog::Row &row : *cols) {
        ColumnDef c;
        c.name = text(row.at(1));
        c.type = text(row.at(2));
        c.kind = kindForDeclaredType(c.type);
        c.nullable = !boolean(row.at(3));
        c.defaultExpr = text(row.at(4));
        if (integer(row.at(5)) > 0)
            pk.append({integer(row.at(5)), c.name});
        const qint64 hidden = integer(row.at(6));
        if (hidden == 2 || hidden == 3) { // generated VIRTUAL / STORED; the expression: below
            c.generatedExpr = hidden == 2 ? QStringLiteral("VIRTUAL") : QStringLiteral("STORED");
            c.generatedStored = hidden == 3;
        }
        t.columns.append(c);
    }
    std::ranges::sort(pk);
    for (const auto &[order, column] : pk)
        t.primaryKey.append(column);
    if (t.primaryKey.size() == 1 && !t.options.contains(QStringLiteral("withoutRowid"))) {
        // INTEGER PRIMARY KEY is the rowid: assigned automatically, never NULL (a NULL
        // inserted takes the next value), whatever table_info says.
        for (ColumnDef &c : t.columns) {
            if (c.name == t.primaryKey.first()
                && c.type.compare(u"INTEGER", Qt::CaseInsensitive) == 0) {
                c.autoIncrement = true;
                c.nullable = false;
            }
        }
    }
    if (t.kind == kind::View)
        return t;

    // What the PRAGMAs leave out, from the CREATE TABLE text (decision 215): checks, collations,
    // generated expressions, AUTOINCREMENT. Unnamed checks get "<table>_check<n>" (listed in
    // options.unnamedChecks); options.definitionParsed says the text was followed.
    auto create = query(m_conn,
                        QStringLiteral("SELECT sql FROM %1.sqlite_schema WHERE type = 'table' "
                                       "AND name = ?")
                            .arg(db),
                        {Value::text(target->name)});
    if (!create)
        return fail(create.error());
    const std::optional<CreateTableInfo> parsed
        = create->isEmpty() ? std::nullopt : parseCreateTable(text(create->first().at(0)));
    if (parsed) {
        for (const CreateTableInfo::Column &pc : parsed->columns) {
            for (ColumnDef &c : t.columns) {
                if (c.name.compare(pc.name, Qt::CaseInsensitive) != 0)
                    continue;
                c.collation = pc.collation;
                if (!pc.generatedExpr.isEmpty()) {
                    c.generatedExpr = pc.generatedExpr;
                    c.generatedStored = pc.generatedStored;
                }
                if (pc.autoincrement)
                    t.options.insert(QStringLiteral("autoincrement"), c.name);
            }
        }
        QStringList unnamed;
        for (const CreateTableInfo::Check &check : parsed->checks) {
            QString checkName = check.name;
            if (checkName.isEmpty()) {
                checkName = QStringLiteral("%1_check%2").arg(target->name).arg(unnamed.size() + 1);
                unnamed << checkName;
            }
            t.checks.append({.name = checkName, .columns = {}, .expression = check.expression});
        }
        if (!unnamed.isEmpty())
            t.options.insert(QStringLiteral("unnamedChecks"), unnamed);
        t.options.insert(QStringLiteral("definitionParsed"), true);
    }

    // seq, name, unique, origin (c / u / pk), partial
    auto indexes = query(m_conn, QStringLiteral("PRAGMA %1.index_list(%2)").arg(db, name));
    if (!indexes)
        return fail(indexes.error());
    auto sqlOf = query(m_conn,
                       QStringLiteral("SELECT name, sql FROM %1.sqlite_schema WHERE "
                                      "tbl_name = ? AND type IN ('index', 'trigger')")
                           .arg(db),
                       {Value::text(target->name)});
    if (!sqlOf)
        return fail(sqlOf.error());
    QHash<QString, QString> definitions;
    for (const catalog::Row &row : *sqlOf)
        definitions.insert(text(row.at(0)), text(row.at(1)));
    for (const catalog::Row &row : *indexes) {
        IndexDef i;
        i.name = text(row.at(1));
        i.unique = boolean(row.at(2));
        const QString origin = text(row.at(3));
        i.primary = origin == u"pk";
        i.definition = definitions.value(i.name);
        if (boolean(row.at(4)))
            i.predicate = i.definition.section(QStringLiteral(" WHERE "), 1); // partial index
        // seqno, cid, name, desc, coll, key
        auto keys
            = query(m_conn, QStringLiteral("PRAGMA %1.index_xinfo(%2)").arg(db, literal(i.name)));
        if (!keys)
            return fail(keys.error());
        for (const catalog::Row &k : *keys) {
            if (!boolean(k.at(5)))
                continue;
            i.columns.append(integer(k.at(1)) == -2 ? QStringLiteral("<expression>")
                                                    : text(k.at(2)));
        }
        if (origin == u"u")
            t.uniques.append({.name = i.name, .columns = i.columns, .expression = {}});
        t.indexes.append(i);
    }
    std::ranges::reverse(t.indexes); // index_list lists the newest first

    // id, seq, table, from, to, on_update, on_delete, match
    auto fks = query(m_conn, QStringLiteral("PRAGMA %1.foreign_key_list(%2)").arg(db, name));
    if (!fks)
        return fail(fks.error());
    QMap<qint64, ForeignKeyDef> byId;
    for (const catalog::Row &row : *fks) {
        ForeignKeyDef &fk = byId[integer(row.at(0))];
        fk.name = QStringLiteral("fk_%1_%2").arg(target->name).arg(integer(row.at(0)));
        fk.refTable = text(row.at(2));
        fk.columns.append(text(row.at(3)));
        fk.refColumns.append(text(row.at(4))); // empty: the referenced table's primary key
        fk.onUpdate = text(row.at(5));
        fk.onDelete = text(row.at(6));
    }
    for (ForeignKeyDef &fk : byId)
        t.foreignKeys.append(fk);

    auto triggers = query(m_conn,
                          QStringLiteral("SELECT name, sql FROM %1.sqlite_schema WHERE "
                                         "type = 'trigger' AND tbl_name = ? ORDER BY name")
                              .arg(db),
                          {Value::text(target->name)});
    if (!triggers)
        return fail(triggers.error());
    for (const catalog::Row &row : *triggers) {
        TriggerDef tr;
        tr.name = text(row.at(0));
        tr.definition = text(row.at(1));
        parseTrigger(tr.definition, tr);
        t.triggers.append(tr);
    }
    return t;
}

Result<ViewDef> SqliteCatalog::view(const ObjectPath &path)
{
    if (path.isRoot() || path.last().kind != kind::View)
        return fail(badPath(path));
    const QString database = path.find(kind::Database);
    const QString db = ident(database);
    const QString name = path.last().name;
    auto rows = query(
        m_conn,
        QStringLiteral("SELECT sql FROM %1.sqlite_schema WHERE type = 'view' AND name = ?").arg(db),
        {Value::text(name)});
    if (!rows)
        return fail(rows.error());
    if (rows->isEmpty())
        return fail(badPath(path));
    const QString create = text(rows->first().at(0));
    const std::optional<CreateViewInfo> parsed = parseCreateView(create);
    if (!parsed) {
        DbError e;
        e.message = QStringLiteral("The definition of view %1 could not be read.").arg(name);
        return fail(e);
    }
    ViewDef v;
    v.schema = database;
    v.name = name;
    v.columnNames = parsed->columnNames;
    v.query = parsed->query;
    auto triggers = query(m_conn,
                          QStringLiteral("SELECT sql FROM %1.sqlite_schema WHERE type = 'trigger' "
                                         "AND tbl_name = ? AND sql IS NOT NULL ORDER BY name")
                              .arg(db),
                          {Value::text(name)});
    if (!triggers)
        return fail(triggers.error());
    for (const catalog::Row &row : *triggers)
        v.triggers << text(row.at(0));
    Result<TableDef> columns = table(path);
    if (!columns)
        return fail(columns.error());
    v.columns = columns->columns;
    return v;
}

namespace {

// The names a statement mentions, lowercased: words and quoted identifiers (unquoted).
QSet<QString> mentionedNames(const QString &sql)
{
    static const SqliteDialect dialect;
    QSet<QString> out;
    for (const SqlToken &token : dialect.tokenize(sql)) {
        QString word = token.text(sql).toString();
        if (token.type == SqlToken::Type::QuotedIdentifier && word.size() >= 2) {
            const QChar close = word.back();
            word = word.mid(1, word.size() - 2);
            if (close != u']')
                word.replace(QString(2, close), QString(close));
        } else if (token.type != SqlToken::Type::Word) {
            continue;
        }
        out.insert(word.toLower());
    }
    return out;
}

} // namespace

// SQLite keeps no dependencies (decision 256): what a view uses are the tables and views of its
// database its SQL names; what uses an object, the views whose SQL names it.
Result<TriggerDef> SqliteCatalog::trigger(const ObjectPath &path)
{
    if (path.isRoot() || path.last().kind != kind::Trigger)
        return fail(badPath(path));
    const QString db = path.find(kind::Database);
    auto rows = query(m_conn,
                      QStringLiteral("SELECT tbl_name, sql FROM %1.sqlite_schema "
                                     "WHERE type = 'trigger' AND name = ?")
                          .arg(ident(db)),
                      {Value::text(path.last().name)});
    if (!rows)
        return fail(rows.error());
    if (rows->isEmpty())
        return fail(badPath(path));
    const QString table = text(rows->first().at(0));
    const QString create = text(rows->first().at(1));
    // Below a table, it must be that table's.
    if (const QString parent = path.find(kind::Table);
        !parent.isEmpty() && parent.compare(table, Qt::CaseInsensitive) != 0)
        return fail(badPath(path));
    const std::optional<CreateTriggerInfo> parsed = parseCreateTrigger(create);
    if (!parsed) {
        DbError e;
        e.message = QStringLiteral("The definition of trigger %1 could not be read.")
                        .arg(path.last().name);
        return fail(e);
    }
    TriggerDef out;
    out.schema = db;
    out.name = path.last().name;
    out.table = table;
    out.timing = parsed->timing;
    out.events = {parsed->event};
    out.updateColumns = parsed->updateColumns;
    out.when = parsed->when;
    out.body = parsed->body;
    out.definition = create;
    return out;
}

Result<QList<DependencyDef>> SqliteCatalog::dependencies(const ObjectPath &path)
{
    if (path.isRoot()
        || (path.last().kind != kind::View && path.last().kind != kind::Table
            && path.last().kind != kind::Trigger))
        return fail(badPath(path));
    const QString database = path.find(kind::Database);
    // A trigger uses its table and what its body names.
    QString target = path.last().name;
    QSet<QString> triggerUses;
    if (path.last().kind == kind::Trigger) {
        Result<TriggerDef> t = trigger(path);
        if (!t)
            return fail(t.error());
        target.clear();
        triggerUses = mentionedNames(t->body + u' ' + t->when);
        triggerUses.insert(t->table.toLower());
    }
    auto rows = query(m_conn,
                      QStringLiteral("SELECT name, type, sql FROM %1.sqlite_schema "
                                     "WHERE type IN ('table', 'view') AND name NOT LIKE "
                                     "'sqlite!_%' ESCAPE '!' ORDER BY name")
                          .arg(ident(database)));
    if (!rows)
        return fail(rows.error());
    const auto found = [&](const catalog::Row &r, bool usedBy) {
        const QLatin1StringView k = text(r.at(1)) == u"view" ? kind::View : kind::Table;
        const ObjectPath objectPath
            = ObjectPath{}
                  .child({.kind = kind::Database, .name = database, .oid = {}})
                  .child({.kind = kind::Group, .name = catalog::groupOf(k), .oid = {}})
                  .child({.kind = k, .name = text(r.at(0)), .oid = {}});
        return DependencyDef{.usedBy = usedBy, .object = {.path = objectPath, .icon = iconFor(k)}};
    };
    QSet<QString> uses = triggerUses;
    for (const catalog::Row &r : *rows) {
        if (text(r.at(0)).compare(target, Qt::CaseInsensitive) == 0 && text(r.at(1)) == u"view")
            uses = mentionedNames(text(r.at(2)));
    }
    QList<DependencyDef> out;
    QList<DependencyDef> usedBy;
    for (const catalog::Row &r : *rows) {
        const QString name = text(r.at(0));
        if (name.compare(target, Qt::CaseInsensitive) == 0)
            continue;
        if (uses.contains(name.toLower()))
            out << found(r, false);
        if (target.isEmpty())
            continue; // a trigger: nothing uses it
        if (text(r.at(1)) == u"view" && mentionedNames(text(r.at(2))).contains(target.toLower()))
            usedBy << found(r, true);
    }
    return out + usedBy;
}

Result<QString> SqliteCatalog::ddl(const ObjectPath &path)
{
    if (path.isRoot())
        return fail(badPath(path));
    const ObjectRef &last = path.last();
    const QString db = ident(path.find(kind::Database));
    static const QStringList kinds{kind::Table, kind::View, kind::Index, kind::Trigger};
    if (!kinds.contains(last.kind))
        return fail(badPath(path));
    auto rows
        = query(m_conn, QStringLiteral("SELECT sql FROM %1.sqlite_schema WHERE name = ?").arg(db),
                {Value::text(last.name)});
    if (!rows)
        return fail(rows.error());
    if (rows->isEmpty())
        return fail(badPath(path));
    QString out = text(rows->first().at(0)) + u';';
    if (last.kind == kind::Table) {
        auto related = query(m_conn,
                             QStringLiteral("SELECT sql FROM %1.sqlite_schema WHERE "
                                            "tbl_name = ? AND type IN ('index', 'trigger') "
                                            "AND sql IS NOT NULL ORDER BY type, name")
                                 .arg(db),
                             {Value::text(last.name)});
        if (!related)
            return fail(related.error());
        for (const catalog::Row &row : *related)
            out += QStringLiteral("\n\n") + text(row.at(0)) + u';';
    }
    return out + u'\n';
}

} // namespace owl::sqlite
