// SPDX-License-Identifier: GPL-3.0-or-later
#include "mysqlcatalog.h"

#include "mysqldialect.h"
#include "owl/core/catalogsupport.h"

#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <tuple>
#include <utility>

namespace owl::mysql {

using namespace Qt::StringLiterals;

using catalog::integer;
using catalog::query;
using catalog::Row;
using catalog::text;

namespace {

const MySqlDialect &dialect()
{
    static const MySqlDialect d;
    return d;
}

QString ident(const QString &name)
{
    return dialect().quoteIdentifier(name);
}

QString qualified(const QString &db, const QString &name)
{
    return ident(db) + u'.' + ident(name);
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

bool isSystemDatabase(const QString &name)
{
    return name == u"information_schema" || name == u"mysql" || name == u"performance_schema"
        || name == u"sys";
}

} // namespace

QStringList enumMembers(QStringView columnType)
{
    QStringList out;
    const qsizetype open = columnType.indexOf(u'(');
    if (open < 0)
        return out;
    QString current;
    bool quoted = false;
    for (qsizetype i = open + 1; i < columnType.size(); ++i) {
        const QChar ch = columnType.at(i);
        if (!quoted) {
            if (ch == u'\'')
                quoted = true;
            else if (ch == u')')
                break;
            continue;
        }
        if (ch == u'\'' && i + 1 < columnType.size() && columnType.at(i + 1) == u'\'') {
            current += ch; // '' inside a member
            ++i;
        } else if (ch == u'\\' && i + 1 < columnType.size()) {
            current += columnType.at(++i);
        } else if (ch == u'\'') {
            out << std::exchange(current, {});
            quoted = false;
        } else {
            current += ch;
        }
    }
    return out;
}

namespace {

ValueKind kindForDataType(const QString &dataType, const QString &columnType)
{
    static const QHash<QString, ValueKind> kinds{
        {QStringLiteral("tinyint"), ValueKind::Int},
        {QStringLiteral("smallint"), ValueKind::Int},
        {QStringLiteral("mediumint"), ValueKind::Int},
        {QStringLiteral("int"), ValueKind::Int},
        {QStringLiteral("integer"), ValueKind::Int},
        {QStringLiteral("bigint"), ValueKind::Int},
        {QStringLiteral("year"), ValueKind::Int},
        {QStringLiteral("decimal"), ValueKind::Decimal},
        {QStringLiteral("numeric"), ValueKind::Decimal},
        {QStringLiteral("float"), ValueKind::Double},
        {QStringLiteral("double"), ValueKind::Double},
        {QStringLiteral("date"), ValueKind::Date},
        {QStringLiteral("datetime"), ValueKind::Timestamp},
        {QStringLiteral("timestamp"), ValueKind::Timestamp},
        {QStringLiteral("time"), ValueKind::Time},
        {QStringLiteral("json"), ValueKind::Json},
        {QStringLiteral("binary"), ValueKind::Bytes},
        {QStringLiteral("varbinary"), ValueKind::Bytes},
        {QStringLiteral("tinyblob"), ValueKind::Bytes},
        {QStringLiteral("blob"), ValueKind::Bytes},
        {QStringLiteral("mediumblob"), ValueKind::Bytes},
        {QStringLiteral("longblob"), ValueKind::Bytes},
        {QStringLiteral("bit"), ValueKind::Bytes},
    };
    const QString type = dataType.toLower();
    if (type == u"bigint" && columnType.contains(u"unsigned"))
        return ValueKind::UInt;
    if (const auto it = kinds.constFind(type); it != kinds.cend())
        return *it;
    if (type.contains(u"geometry") || type.contains(u"point") || type.contains(u"polygon")
        || type.contains(u"linestring"))
        return ValueKind::Bytes;
    return ValueKind::Text; // char, varchar, text family, enum, set, uuid, inet6…
}

bool isNumericType(const QString &dataType)
{
    static const QStringList numeric{
        QStringLiteral("tinyint"), QStringLiteral("smallint"), QStringLiteral("mediumint"),
        QStringLiteral("int"),     QStringLiteral("integer"),  QStringLiteral("bigint"),
        QStringLiteral("decimal"), QStringLiteral("numeric"),  QStringLiteral("float"),
        QStringLiteral("double"),  QStringLiteral("year"),     QStringLiteral("bit")};
    return numeric.contains(dataType.toLower());
}

// The table or view a path points at (or lies below).
struct Target
{
    QString database;
    QString name;
    QString kind;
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

// SHOW CREATE text as a complete statement.
Result<QString> terminated(Result<QString> ddl)
{
    if (!ddl)
        return ddl;
    return *ddl + QStringLiteral(";\n");
}

} // namespace

bool MySqlCatalog::isMariaDb() const
{
    return m_conn.serverInfo().product == u"MariaDB";
}

AccountFeatures MySqlCatalog::accountFeatures() const
{
    const int version = m_conn.serverInfo().versionNumber;
    if (isMariaDb())
        return {.hosts = true,
                .roles = true,
                .roleHosts = false,
                .defaultRoles = true,
                .singleDefaultRole = true,
                .comments = false,
                .pluginVia = true,
                .revokeAdmin = true,
                .passwordLifetime = version >= 100403,
                .grantOptionPrivilege = true};
    const bool roles = version >= 80000;
    return {.hosts = true,
            .roles = roles,
            .roleHosts = roles,
            .defaultRoles = roles,
            .singleDefaultRole = false,
            .comments = version >= 80021,
            .pluginVia = false,
            .revokeAdmin = false,
            .passwordLifetime = true,
            .grantOptionPrivilege = true};
}

namespace {

// MySQL 8 keeps roles as accounts: one made by CREATE ROLE is locked, its password expired and
// empty; one granted to another account is a role however it was made (decision 266).
const QString mysqlIsRole = u"((u.account_locked = 'Y' AND u.password_expired = 'Y' "
                            "AND u.authentication_string = '') OR EXISTS (SELECT 1 FROM "
                            "mysql.role_edges e WHERE e.FROM_USER = u.User "
                            "AND e.FROM_HOST = u.Host))"_s;

// The accounts the server makes for itself.
bool isSystemAccount(const QString &user)
{
    return user == u"mysql.sys" || user == u"mysql.session" || user == u"mysql.infoschema"
        || user == u"mariadb.sys";
}

// Privileges (decision 269). The order the tab shows them in: data, then structure, then the
// server's own; others (MySQL 8's dynamic privileges, MariaDB's own) by name; GRANT OPTION last.
const QStringList privilegeOrder{u"SELECT"_s,
                                 u"INSERT"_s,
                                 u"UPDATE"_s,
                                 u"DELETE"_s,
                                 u"DELETE HISTORY"_s,
                                 u"CREATE"_s,
                                 u"DROP"_s,
                                 u"ALTER"_s,
                                 u"INDEX"_s,
                                 u"REFERENCES"_s,
                                 u"CREATE TEMPORARY TABLES"_s,
                                 u"LOCK TABLES"_s,
                                 u"EXECUTE"_s,
                                 u"CREATE VIEW"_s,
                                 u"SHOW VIEW"_s,
                                 u"CREATE ROUTINE"_s,
                                 u"ALTER ROUTINE"_s,
                                 u"SHOW CREATE ROUTINE"_s,
                                 u"EVENT"_s,
                                 u"TRIGGER"_s,
                                 u"CREATE USER"_s,
                                 u"CREATE ROLE"_s,
                                 u"DROP ROLE"_s,
                                 u"PROCESS"_s,
                                 u"RELOAD"_s,
                                 u"SHUTDOWN"_s,
                                 u"SHOW DATABASES"_s,
                                 u"SUPER"_s,
                                 u"FILE"_s,
                                 u"REPLICATION SLAVE"_s,
                                 u"REPLICATION CLIENT"_s,
                                 u"CREATE TABLESPACE"_s};

// What each level takes, of those the server has (GRANT OPTION at every level).
const QStringList databasePrivileges{u"SELECT"_s,
                                     u"INSERT"_s,
                                     u"UPDATE"_s,
                                     u"DELETE"_s,
                                     u"DELETE HISTORY"_s,
                                     u"CREATE"_s,
                                     u"DROP"_s,
                                     u"ALTER"_s,
                                     u"INDEX"_s,
                                     u"REFERENCES"_s,
                                     u"CREATE TEMPORARY TABLES"_s,
                                     u"LOCK TABLES"_s,
                                     u"EXECUTE"_s,
                                     u"CREATE VIEW"_s,
                                     u"SHOW VIEW"_s,
                                     u"CREATE ROUTINE"_s,
                                     u"ALTER ROUTINE"_s,
                                     u"SHOW CREATE ROUTINE"_s,
                                     u"EVENT"_s,
                                     u"TRIGGER"_s,
                                     u"GRANT OPTION"_s};
const QStringList tablePrivileges{
    u"SELECT"_s,      u"INSERT"_s,    u"UPDATE"_s,  u"DELETE"_s,      u"DELETE HISTORY"_s,
    u"CREATE"_s,      u"DROP"_s,      u"ALTER"_s,   u"INDEX"_s,       u"REFERENCES"_s,
    u"CREATE VIEW"_s, u"SHOW VIEW"_s, u"TRIGGER"_s, u"GRANT OPTION"_s};
const QStringList routinePrivileges{u"EXECUTE"_s, u"ALTER ROUTINE"_s, u"SHOW CREATE ROUTINE"_s,
                                    u"GRANT OPTION"_s};

// A name as SHOW GRANTS prints it: `quoted` (`` inside) or bare; `at` moves past it.
QString grantName(QStringView text, qsizetype &at)
{
    QString out;
    if (at < text.size() && text.at(at) == u'`') {
        for (++at; at < text.size(); ++at) {
            if (text.at(at) == u'`') {
                if (at + 1 < text.size() && text.at(at + 1) == u'`') {
                    out += u'`';
                    ++at;
                    continue;
                }
                ++at;
                break;
            }
            out += text.at(at);
        }
        return out;
    }
    while (at < text.size() && text.at(at) != u'.' && text.at(at) != u',' && text.at(at) != u')'
           && !text.at(at).isSpace()) {
        out += text.at(at);
        ++at;
    }
    return out;
}

// Where `word` (" ON ", " TO ") first stands outside names, strings and parentheses; -1 if
// nowhere.
qsizetype outside(QStringView text, QStringView word, qsizetype from = 0)
{
    QChar quote;
    int depth = 0;
    for (qsizetype i = from; i < text.size(); ++i) {
        const QChar c = text.at(i);
        if (!quote.isNull()) {
            if (c == quote)
                quote = QChar();
            continue;
        }
        if (c == u'`' || c == u'\'' || c == u'"')
            quote = c;
        else if (c == u'(')
            ++depth;
        else if (c == u')')
            --depth;
        else if (depth == 0 && text.sliced(i).startsWith(word))
            return i;
    }
    return -1;
}

// One grant's privileges: "SELECT, UPDATE (`a`, `b`)" → [name, columns]. Names come upper case.
QList<std::pair<QString, QStringList>> grantItems(QStringView list)
{
    QList<std::pair<QString, QStringList>> out;
    qsizetype at = 0;
    while (at < list.size()) {
        while (at < list.size() && (list.at(at).isSpace() || list.at(at) == u','))
            ++at;
        QString name;
        while (at < list.size() && list.at(at) != u',' && list.at(at) != u'(')
            name += list.at(at++);
        QStringList columns;
        if (at < list.size() && list.at(at) == u'(') {
            ++at;
            while (at < list.size() && list.at(at) != u')') {
                while (at < list.size() && (list.at(at).isSpace() || list.at(at) == u','))
                    ++at;
                if (at < list.size() && list.at(at) != u')')
                    columns << grantName(list, at);
            }
            ++at;
        }
        name = name.simplified().toUpper();
        if (!name.isEmpty())
            out.append({name, columns});
    }
    return out;
}

QString accountOf(const Value &user, const Value &host)
{
    RoleDef def;
    def.name = text(user);
    def.host = text(host);
    return accountName(def);
}

} // namespace

Result<QList<ObjectNode>> MySqlCatalog::accounts(bool roles)
{
    const AccountFeatures f = accountFeatures();
    QString sql;
    if (isMariaDb())
        sql = u"SELECT u.User, u.Host, IFNULL(JSON_VALUE(g.Priv, '$.account_locked'), 0) "
              "FROM mysql.user u LEFT JOIN mysql.global_priv g "
              "ON g.User = u.User AND g.Host = u.Host WHERE u.is_role = '%1' "
              "ORDER BY u.User, u.Host"_s.arg(roles ? u"Y"_s : u"N"_s);
    else if (f.roles)
        sql = u"SELECT u.User, u.Host, u.account_locked = 'Y' FROM mysql.user u WHERE %1%2 "
              "ORDER BY u.User, u.Host"_s.arg(roles ? QString() : u"NOT "_s, mysqlIsRole);
    else if (roles)
        return QList<ObjectNode>{};
    else
        sql = u"SELECT u.User, u.Host, u.account_locked = 'Y' FROM mysql.user u "
              "ORDER BY u.User, u.Host"_s;
    auto rows = query(m_conn, sql);
    if (!rows)
        return fail(rows.error());
    QList<ObjectNode> out;
    for (const Row &r : *rows) {
        const QString account = roles && !f.roleHosts ? text(r.at(0)) : accountOf(r.at(0), r.at(1));
        ObjectNode n
            = node(roles ? kind::Role : kind::User, account, false, roles ? u"group" : u"");
        n.isSystem = isSystemAccount(text(r.at(0)));
        if (!roles && integer(r.at(2)) == 1)
            n.badges.insert(u"locked"_s, true);
        out.append(n);
    }
    return out;
}

Result<QMap<QString, QStringList>> MySqlCatalog::privilegeKinds()
{
    auto rows = query(m_conn, u"SHOW PRIVILEGES"_s);
    if (!rows)
        return fail(rows.error());
    QStringList all;
    for (const Row &r : *rows) {
        const QString name = text(r.at(0)).simplified().toUpper();
        if (name != u"USAGE" && name != u"PROXY" && !all.contains(name))
            all << name;
    }
    std::ranges::sort(all, [](const QString &a, const QString &b) {
        const auto rank = [](const QString &p) {
            if (p == u"GRANT OPTION")
                return privilegeOrder.size() + 1;
            const qsizetype at = privilegeOrder.indexOf(p);
            return at < 0 ? privilegeOrder.size() : at;
        };
        return rank(a) != rank(b) ? rank(a) < rank(b) : a < b;
    });
    const auto level = [&all](const QStringList &takes) {
        QStringList out;
        for (const QString &p : std::as_const(all)) {
            if (takes.contains(p))
                out << p;
        }
        return out;
    };
    QMap<QString, QStringList> out;
    out.insert(kind::Global, all);
    out.insert(kind::Database, level(databasePrivileges));
    out.insert(kind::Table, level(tablePrivileges));
    out.insert(kind::View, level(tablePrivileges));
    out.insert(kind::Function, level(routinePrivileges));
    out.insert(kind::Procedure, level(routinePrivileges));
    return out;
}

// The account's privileges, from SHOW GRANTS (decision 269): per object, ALL PRIVILEGES spread
// into its level's, WITH GRANT OPTION as GRANT OPTION; column privileges as lines; not roles
// granted, PROXY or partial revokes.
Result<void> MySqlCatalog::readPrivileges(RoleDef &def, bool hosted)
{
    Result<QMap<QString, QStringList>> kinds = privilegeKinds();
    if (!kinds)
        return fail(kinds.error());
    QString account = dialect().quoteLiteral(Value::text(def.name));
    if (hosted)
        account += u'@' + dialect().quoteLiteral(Value::text(def.host));
    auto lines = query(m_conn, u"SHOW GRANTS FOR "_s + account);
    if (!lines)
        return fail(lines.error());
    QList<PrivilegeGrant> grants;
    QMap<QString, QStringList> columns; // "db.t (c)" → privileges
    QSet<std::pair<QString, QString>> tables; // what to tell views from
    for (const Row &r : *lines) {
        const QString line = text(r.at(0));
        if (!line.startsWith(u"GRANT "))
            continue;
        const qsizetype on = outside(line, u" ON ");
        const qsizetype to = on < 0 ? -1 : outside(line, u" TO ", on + 4);
        if (on < 0 || to < 0)
            continue; // a role granted
        const QStringView list = QStringView(line).sliced(6, on - 6);
        QStringView target = QStringView(line).sliced(on + 4, to - on - 4).trimmed();
        PrivilegeObject object;
        if (target.startsWith(u"FUNCTION ")) {
            object.kind = kind::Function;
            target = target.sliced(9).trimmed();
        } else if (target.startsWith(u"PROCEDURE ")) {
            object.kind = kind::Procedure;
            target = target.sliced(10).trimmed();
        }
        if (target == u"*.*") {
            object.kind = kind::Global;
        } else {
            qsizetype at = 0;
            const QString first = grantName(target, at);
            if (at < target.size() && target.at(at) == u'.')
                ++at;
            if (at < target.size() && target.at(at) == u'*') {
                object.kind = kind::Database;
                object.name = first;
            } else {
                object.schema = first;
                object.name = grantName(target, at);
                if (object.kind.isEmpty()) {
                    object.kind = kind::Table;
                    tables.insert({object.schema, object.name});
                }
            }
        }
        const QStringList level = kinds->value(object.kind);
        QStringList privileges;
        for (const auto &[name, cols] : grantItems(list)) {
            if (name == u"PROXY")
                break;
            if (!cols.isEmpty()) {
                for (const QString &c : cols) {
                    QStringList &held = columns[u"%1.%2 (%3)"_s.arg(object.schema, object.name, c)];
                    if (!held.contains(name))
                        held << name;
                }
            } else if (name == u"ALL" || name == u"ALL PRIVILEGES") {
                for (const QString &p : level) {
                    if (p != u"GRANT OPTION")
                        privileges << p;
                }
            } else if (name != u"USAGE") {
                privileges << name;
            }
        }
        if (outside(line, u" WITH GRANT OPTION", to) >= 0)
            privileges << u"GRANT OPTION"_s;
        for (const QString &p : std::as_const(privileges)) {
            const PrivilegeGrant g{.object = object, .privilege = p, .grantOption = false};
            if (!grants.contains(g))
                grants << g;
        }
    }
    // Tables that are views, by their database.
    if (!tables.isEmpty()) {
        auto views
            = query(m_conn, u"SELECT TABLE_SCHEMA, TABLE_NAME FROM information_schema.VIEWS"_s);
        if (!views)
            return fail(views.error());
        for (const Row &v : *views) {
            const std::pair key{text(v.at(0)), text(v.at(1))};
            if (!tables.contains(key))
                continue;
            for (PrivilegeGrant &g : grants) {
                if (g.object.kind == kind::Table && g.object.schema == key.first
                    && g.object.name == key.second)
                    g.object.kind = kind::View;
            }
        }
    }
    // The objects server first, then databases, tables and views, routines, by name; each
    // one's privileges in the tab's order.
    const auto rank = [](const QString &k) {
        return QList<QString>{kind::Global, kind::Database, kind::Table,
                              kind::View,   kind::Function, kind::Procedure}
            .indexOf(k);
    };
    std::ranges::stable_sort(grants, [&](const PrivilegeGrant &a, const PrivilegeGrant &b) {
        const auto key = [&](const PrivilegeGrant &g) {
            const int kindRank = rank(g.object.kind) == 2 || rank(g.object.kind) == 3
                ? 2
                : static_cast<int>(rank(g.object.kind));
            const qsizetype at = kinds->value(g.object.kind).indexOf(g.privilege);
            return std::tuple(kindRank, g.object.schema, g.object.name, g.object.kind,
                              at < 0 ? qsizetype(1000) : at, g.privilege);
        };
        return key(a) < key(b);
    });
    def.privileges = grants;
    for (auto it = columns.cbegin(); it != columns.cend(); ++it)
        def.columnPrivileges << u"%1: %2"_s.arg(it.key(), it.value().join(u", "_s));
    return {};
}

Result<RoleDef> MySqlCatalog::role(const ObjectPath &path)
{
    if (path.isRoot() || (path.last().kind != kind::User && path.last().kind != kind::Role))
        return fail(badPath(path));
    const AccountFeatures f = accountFeatures();
    const bool user = path.last().kind == kind::User;
    const bool hosted = user || f.roleHosts;
    auto [name, host]
        = hosted ? splitAccountName(path.last().name) : std::pair{path.last().name, QString()};
    const QList<Value> params{Value::text(name), Value::text(host)};
    const bool mariadb = isMariaDb();
    const QString comment = f.comments
        ? u"JSON_UNQUOTE(JSON_EXTRACT(u.User_attributes, '$.metadata.comment'))"_s
        : u"NULL"_s;
    auto rows = query(
        m_conn,
        mariadb ? u"SELECT u.User, u.Host, u.plugin, "
                  "IFNULL(JSON_VALUE(g.Priv, '$.account_locked'), 0), u.password_expired = 'Y', "
                  "IFNULL(JSON_VALUE(g.Priv, '$.password_lifetime'), -1), u.max_questions, "
                  "u.max_updates, u.max_connections, u.max_user_connections, NULL, "
                  "u.default_role FROM mysql.user u LEFT JOIN mysql.global_priv g "
                  "ON g.User = u.User AND g.Host = u.Host WHERE u.User = ? AND u.Host = ?"_s
                : u"SELECT u.User, u.Host, u.plugin, u.account_locked = 'Y', "
                  "u.password_expired = 'Y', IFNULL(u.password_lifetime, -1), u.max_questions, "
                  "u.max_updates, u.max_connections, u.max_user_connections, %1, NULL "
                  "FROM mysql.user u WHERE u.User = ? AND u.Host = ?"_s.arg(comment),
        params);
    if (!rows)
        return fail(rows.error());
    if (rows->isEmpty())
        return fail(DbError::Category::Other,
                    u"%1 %2 doesn't exist."_s.arg(user ? u"User"_s : u"Role"_s, path.last().name));
    const Row &r = rows->first();
    RoleDef def;
    def.name = text(r.at(0));
    def.host = hosted ? text(r.at(1)) : QString();
    def.authPlugin = user ? text(r.at(2)) : QString();
    def.locked = integer(r.at(3)) == 1;
    def.passwordExpired = integer(r.at(4)) == 1;
    def.passwordLifetime = static_cast<int>(integer(r.at(5)));
    if (r.at(5).isNull())
        def.passwordLifetime = -1;
    def.maxQueries = static_cast<int>(integer(r.at(6)));
    def.maxUpdates = static_cast<int>(integer(r.at(7)));
    def.maxConnections = static_cast<int>(integer(r.at(8)));
    def.maxUserConnections = static_cast<int>(integer(r.at(9)));
    def.comment = text(r.at(10));
    if (!user) { // a role's login settings aren't its own to change
        def.locked = false;
        def.passwordExpired = false;
        def.passwordLifetime = -1;
    }
    if (Result<void> ok = readPrivileges(def, hosted); !ok)
        return fail(ok.error());
    if (!f.roles)
        return def;

    // The roles it has and the accounts having it; on MariaDB a role's member may be a role
    // (no host), and its default role is in mysql.user.
    QString memberOf;
    QString members;
    QString defaults;
    if (mariadb) {
        memberOf = u"SELECT Role, '', Admin_option = 'Y' FROM mysql.roles_mapping "
                   "WHERE User = ? AND Host = ? ORDER BY 1"_s;
        members = u"SELECT User, Host, Admin_option = 'Y' FROM mysql.roles_mapping "
                  "WHERE Role = ? AND ? = '' ORDER BY 1, 2"_s;
        if (const QString role = text(r.at(11)); !role.isEmpty())
            def.defaultRoles << role;
    } else {
        memberOf = u"SELECT FROM_USER, FROM_HOST, WITH_ADMIN_OPTION = 'Y' FROM mysql.role_edges "
                   "WHERE TO_USER = ? AND TO_HOST = ? ORDER BY 1, 2"_s;
        members = u"SELECT TO_USER, TO_HOST, WITH_ADMIN_OPTION = 'Y' FROM mysql.role_edges "
                  "WHERE FROM_USER = ? AND FROM_HOST = ? ORDER BY 1, 2"_s;
        defaults = u"SELECT DEFAULT_ROLE_USER, DEFAULT_ROLE_HOST FROM mysql.default_roles "
                   "WHERE USER = ? AND HOST = ? ORDER BY 1, 2"_s;
    }
    auto granted = query(m_conn, memberOf, params);
    if (!granted)
        return fail(granted.error());
    for (const Row &m : *granted)
        def.memberOf << RoleMembership{.role = accountOf(m.at(0), m.at(1)),
                                       .admin = integer(m.at(2)) == 1};
    if (!user) {
        auto having = query(m_conn, members, params);
        if (!having)
            return fail(having.error());
        for (const Row &m : *having)
            def.members << RoleMembership{.role = accountOf(m.at(0), m.at(1)),
                                          .admin = integer(m.at(2)) == 1};
    }
    if (!defaults.isEmpty()) {
        auto rows2 = query(m_conn, defaults, params);
        if (!rows2)
            return fail(rows2.error());
        for (const Row &d : *rows2)
            def.defaultRoles << accountOf(d.at(0), d.at(1));
    }
    return def;
}

// Tables and views of every database but the system ones (decision 221). Names are lowercased
// for the comparison: information_schema's collation depends on lower_case_table_names.
Result<QList<FoundObject>> MySqlCatalog::search(const QString &typed, int limit)
{
    const catalog::SearchPatterns patterns = catalog::searchPatterns(typed);
    auto rows = query(
        m_conn,
        QStringLiteral(
            "SELECT TABLE_SCHEMA, TABLE_NAME, TABLE_TYPE = 'VIEW' FROM information_schema.TABLES "
            "WHERE TABLE_TYPE IN ('BASE TABLE', 'SYSTEM VERSIONED', 'VIEW') "
            "AND TABLE_SCHEMA NOT IN ('information_schema', 'mysql', 'performance_schema', "
            "'sys') "
            "AND LOWER(TABLE_NAME) LIKE ? ESCAPE '!' "
            "ORDER BY LOWER(TABLE_NAME) LIKE ? ESCAPE '!' DESC, "
            "LOWER(TABLE_NAME) LIKE ? ESCAPE '!' DESC, CHAR_LENGTH(TABLE_NAME), TABLE_NAME, "
            "TABLE_SCHEMA "
            "LIMIT %1")
            .arg(qMax(0, limit)),
        {Value::text(patterns.subsequence), Value::text(patterns.prefix),
         Value::text(patterns.contains)});
    if (!rows)
        return fail(rows.error());
    QList<FoundObject> out;
    out.reserve(rows->size());
    for (const Row &r : *rows) {
        const QLatin1StringView k = integer(r.at(2)) == 1 ? kind::View : kind::Table;
        const ObjectPath path
            = ObjectPath{}
                  .child({.kind = kind::Database, .name = text(r.at(0)), .oid = {}})
                  .child({.kind = kind::Group, .name = catalog::groupOf(k), .oid = {}})
                  .child({.kind = k, .name = text(r.at(1)), .oid = {}});
        out.append({.path = path, .icon = iconFor(k)});
    }
    return out;
}

Result<QList<SearchTable>> MySqlCatalog::searchableColumns(const ObjectPath &container)
{
    // A database asked for by name is searched even if it is a system one.
    const QString database = container.find(kind::Database);
    auto rows = query(
        m_conn,
        QStringLiteral("SELECT t.TABLE_SCHEMA, t.TABLE_NAME, t.TABLE_TYPE = 'VIEW', c.COLUMN_NAME, "
                       "c.DATA_TYPE, c.COLUMN_TYPE "
                       "FROM information_schema.TABLES t "
                       "LEFT JOIN information_schema.COLUMNS c "
                       "ON c.TABLE_SCHEMA = t.TABLE_SCHEMA AND c.TABLE_NAME = t.TABLE_NAME "
                       "WHERE t.TABLE_TYPE IN ('BASE TABLE', 'SYSTEM VERSIONED', 'VIEW') "
                       "AND (t.TABLE_SCHEMA = ? OR (? = '' AND t.TABLE_SCHEMA NOT IN "
                       "('information_schema', 'mysql', 'performance_schema', 'sys'))) "
                       "ORDER BY t.TABLE_SCHEMA, t.TABLE_NAME, c.ORDINAL_POSITION"),
        {Value::text(database), Value::text(database)});
    if (!rows)
        return fail(rows.error());
    QList<SearchTable> out;
    for (const Row &r : *rows) {
        const QString schema = text(r.at(0));
        const QString name = text(r.at(1));
        if (out.isEmpty() || out.last().path.last().name != name
            || out.last().path.find(kind::Database) != schema) {
            const QLatin1StringView k = integer(r.at(2)) == 1 ? kind::View : kind::Table;
            const ObjectPath path
                = ObjectPath{}
                      .child({.kind = kind::Database, .name = schema, .oid = {}})
                      .child({.kind = kind::Group, .name = catalog::groupOf(k), .oid = {}})
                      .child({.kind = k, .name = name, .oid = {}});
            out.append({.path = path, .kind = k, .columns = {}});
        }
        if (r.at(3).isNull())
            continue;
        const QString columnType = text(r.at(5));
        const ValueKind valueKind = kindForDataType(text(r.at(4)), columnType);
        if (valueKind == ValueKind::Bytes)
            continue; // binary, BIT and spatial types
        out.last().columns.append(
            {.name = text(r.at(3)),
             .type = columnType,
             .kind = valueKind,
             .textLike = valueKind == ValueKind::Text || valueKind == ValueKind::Json});
    }
    catalog::sortSearchTables(out);
    return out;
}

Result<QList<ObjectNode>> MySqlCatalog::children(const ObjectPath &path)
{
    QList<ObjectNode> out;
    if (path.isRoot()) {
        auto rows = query(m_conn,
                          QStringLiteral("SELECT SCHEMA_NAME, DEFAULT_CHARACTER_SET_NAME, "
                                         "DEFAULT_COLLATION_NAME, SCHEMA_NAME = DATABASE() "
                                         "FROM information_schema.SCHEMATA ORDER BY SCHEMA_NAME"));
        if (!rows)
            return fail(rows.error());
        for (const Row &r : *rows) {
            ObjectNode n = node(kind::Database, text(r.at(0)), true);
            n.isSystem = isSystemDatabase(n.ref.name);
            n.badges.insert(QStringLiteral("charset"), text(r.at(1)));
            n.badges.insert(QStringLiteral("collation"), text(r.at(2)));
            if (integer(r.at(3)) == 1)
                n.badges.insert(QStringLiteral("current"), true);
            out.append(n);
        }
        // The server's accounts (decision 266): read when opened, as reading them needs SELECT
        // on the mysql schema.
        out << groupNode(group::Users);
        if (accountFeatures().roles)
            out << groupNode(group::Roles);
        return out;
    }
    if (path.depth() == 1 && path.last().kind == kind::Group
        && (path.last().name == group::Users || path.last().name == group::Roles))
        return accounts(path.last().name == group::Roles);

    const ObjectRef &last = path.last();
    const QString db = path.find(kind::Database);
    if (path.depth() == 1 && last.kind == kind::Database) {
        QList<ObjectNode> groups{groupNode(group::Tables), groupNode(group::Views)};
        if (isMariaDb()) // sequences: MariaDB 10.3+
            groups << groupNode(group::Sequences);
        groups << groupNode(group::Functions) << groupNode(group::Procedures)
               << groupNode(group::Triggers) << groupNode(group::Events);
        return groups;
    }

    const QList<Value> dbParam{Value::text(db)};
    if (path.depth() == 2 && last.kind == kind::Group) {
        if (last.name == group::Tables || last.name == group::Views) {
            const bool tables = last.name == group::Tables;
            auto rows
                = query(m_conn,
                        QStringLiteral("SELECT TABLE_NAME, TABLE_ROWS, ENGINE, TABLE_COMMENT "
                                       "FROM information_schema.TABLES WHERE TABLE_SCHEMA = ? "
                                       "AND TABLE_TYPE %1 ORDER BY TABLE_NAME")
                            .arg(tables ? QStringLiteral("IN ('BASE TABLE', 'SYSTEM VERSIONED')")
                                        : QStringLiteral("= 'VIEW'")),
                        dbParam);
            if (!rows)
                return fail(rows.error());
            for (const Row &r : *rows) {
                ObjectNode n = node(tables ? kind::Table : kind::View, text(r.at(0)), true);
                n.isSystem = isSystemDatabase(db);
                if (tables) {
                    if (!r.at(1).isNull())
                        n.badges.insert(QStringLiteral("rows"), integer(r.at(1)));
                    n.badges.insert(QStringLiteral("engine"), text(r.at(2)));
                    addComment(n, r.at(3));
                }
                out.append(n);
            }
            return out;
        }
        if (last.name == group::Functions || last.name == group::Procedures) {
            const bool functions = last.name == group::Functions;
            auto rows
                = query(m_conn,
                        QStringLiteral("SELECT ROUTINE_NAME, ROUTINE_COMMENT "
                                       "FROM information_schema.ROUTINES WHERE ROUTINE_SCHEMA = ? "
                                       "AND ROUTINE_TYPE = ? ORDER BY ROUTINE_NAME"),
                        {Value::text(db),
                         Value::text(functions ? QStringLiteral("FUNCTION")
                                               : QStringLiteral("PROCEDURE"))});
            if (!rows)
                return fail(rows.error());
            for (const Row &r : *rows) {
                ObjectNode n
                    = node(functions ? kind::Function : kind::Procedure, text(r.at(0)), false);
                addComment(n, r.at(1));
                out.append(n);
            }
            return out;
        }
        if (last.name == group::Triggers) {
            auto rows
                = query(m_conn,
                        QStringLiteral("SELECT TRIGGER_NAME, EVENT_OBJECT_TABLE, ACTION_TIMING, "
                                       "EVENT_MANIPULATION FROM information_schema.TRIGGERS "
                                       "WHERE TRIGGER_SCHEMA = ? ORDER BY TRIGGER_NAME"),
                        dbParam);
            if (!rows)
                return fail(rows.error());
            for (const Row &r : *rows) {
                ObjectNode n = node(kind::Trigger, text(r.at(0)), false);
                n.badges.insert(QStringLiteral("table"), text(r.at(1)));
                n.badges.insert(QStringLiteral("timing"), text(r.at(2)));
                n.badges.insert(QStringLiteral("event"), text(r.at(3)));
                out.append(n);
            }
            return out;
        }
        if (last.name == group::Sequences) {
            auto rows = query(m_conn,
                              QStringLiteral("SELECT TABLE_NAME, TABLE_COMMENT "
                                             "FROM information_schema.TABLES "
                                             "WHERE TABLE_SCHEMA = ? AND TABLE_TYPE = 'SEQUENCE' "
                                             "ORDER BY TABLE_NAME"),
                              dbParam);
            if (!rows)
                return fail(rows.error());
            for (const Row &r : *rows) {
                ObjectNode n = node(kind::Sequence, text(r.at(0)), false);
                addComment(n, r.at(1));
                out.append(n);
            }
            return out;
        }
        if (last.name == group::Events) {
            auto rows
                = query(m_conn,
                        QStringLiteral("SELECT EVENT_NAME, STATUS, EVENT_COMMENT "
                                       "FROM information_schema.EVENTS WHERE EVENT_SCHEMA = ? "
                                       "ORDER BY EVENT_NAME"),
                        dbParam);
            if (!rows)
                return fail(rows.error());
            for (const Row &r : *rows) {
                ObjectNode n = node(kind::Event, text(r.at(0)), false);
                n.badges.insert(QStringLiteral("status"), text(r.at(1)));
                addComment(n, r.at(2));
                out.append(n);
            }
            return out;
        }
        return fail(badPath(path));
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
            if (!c.comment.isEmpty())
                n.badges.insert(QStringLiteral("comment"), c.comment);
            out.append(n);
        }
    } else if (last.name == group::Indexes) {
        for (const IndexDef &i : def->indexes) {
            ObjectNode n = node(kind::Index, i.name, false);
            n.badges.insert(QStringLiteral("columns"), i.columns.join(u", "));
            n.badges.insert(QStringLiteral("unique"), i.unique);
            n.badges.insert(QStringLiteral("primary"), i.primary);
            out.append(n);
        }
    } else if (last.name == group::Constraints) {
        if (!def->primaryKey.isEmpty()) {
            ObjectNode n = node(kind::Constraint, QStringLiteral("PRIMARY"), false, u"primary");
            n.displayName = QStringLiteral("PRIMARY KEY (%1)").arg(def->primaryKey.join(u", "));
            out.append(n);
        }
        for (const ConstraintDef &u : def->uniques)
            out.append(node(kind::Constraint, u.name, false, u"unique"));
        for (const ForeignKeyDef &fk : def->foreignKeys)
            out.append(node(kind::Constraint, fk.name, false, u"foreign"));
        for (const ConstraintDef &c : def->checks)
            out.append(node(kind::Constraint, c.name, false, u"check"));
    } else if (last.name == group::Triggers) {
        for (const TriggerDef &t : def->triggers) {
            ObjectNode n = node(kind::Trigger, t.name, false);
            n.badges.insert(QStringLiteral("timing"), t.timing);
            out.append(n);
        }
    }
    return out;
}

// MySQL has no user-defined types: its own, with a length where the type needs one.
Result<EditChoices> MySqlCatalog::editChoices(const ObjectPath &path)
{
    static const QStringList types{
        u"tinyint"_s,
        u"smallint"_s,
        u"mediumint"_s,
        u"int"_s,
        u"bigint"_s,
        u"int unsigned"_s,
        u"bigint unsigned"_s,
        u"decimal(10,2)"_s,
        u"float"_s,
        u"double"_s,
        u"bit(1)"_s,
        u"tinyint(1)"_s,
        u"char(1)"_s,
        u"varchar(255)"_s,
        u"tinytext"_s,
        u"text"_s,
        u"mediumtext"_s,
        u"longtext"_s,
        u"binary(16)"_s,
        u"varbinary(255)"_s,
        u"tinyblob"_s,
        u"blob"_s,
        u"mediumblob"_s,
        u"longblob"_s,
        u"enum('a','b')"_s,
        u"set('a','b')"_s,
        u"date"_s,
        u"time"_s,
        u"datetime"_s,
        u"timestamp"_s,
        u"year"_s,
        u"json"_s,
        u"geometry"_s,
        u"point"_s,
        u"linestring"_s,
        u"polygon"_s,
        u"multipoint"_s,
        u"multilinestring"_s,
        u"multipolygon"_s,
        u"geometrycollection"_s,
    };
    if (path.depth() >= 1 && path.parts.first().kind == kind::Group
        && (path.parts.first().name == group::Users || path.parts.first().name == group::Roles)) {
        // Accounts (decision 266): the roles and users to grant, the plugins to log in with.
        EditChoices choices;
        choices.accounts = accountFeatures();
        auto plugins = query(m_conn,
                             u"SELECT PLUGIN_NAME FROM information_schema.PLUGINS "
                             "WHERE PLUGIN_TYPE = 'AUTHENTICATION' "
                             "AND PLUGIN_STATUS = 'ACTIVE' "
                             "AND PLUGIN_NAME <> 'mysql_old_password' ORDER BY 1"_s);
        if (!plugins)
            return fail(plugins.error());
        for (const Row &r : *plugins)
            choices.authPlugins << text(r.at(0));
        // Privileges (decision 269): each level's, and the objects: the server, the databases
        // (not information_schema and performance_schema), their tables, views and routines
        // (not the system databases').
        Result<QMap<QString, QStringList>> kinds = privilegeKinds();
        if (!kinds)
            return fail(kinds.error());
        choices.privileges = *kinds;
        choices.privilegeObjects << PrivilegeObject{
            .kind = kind::Global, .schema = {}, .name = {}, .arguments = {}};
        auto objects = query(
            m_conn,
            u"SELECT 0, 'database', '', SCHEMA_NAME FROM information_schema.SCHEMATA "
            "WHERE SCHEMA_NAME NOT IN ('information_schema', 'performance_schema') "
            "UNION ALL SELECT 1, IF(TABLE_TYPE = 'VIEW', 'view', 'table'), TABLE_SCHEMA, "
            "TABLE_NAME FROM information_schema.TABLES "
            "WHERE TABLE_SCHEMA NOT IN ('information_schema', 'mysql', 'performance_schema', "
            "'sys') "
            "UNION ALL SELECT 2, LOWER(ROUTINE_TYPE), ROUTINE_SCHEMA, ROUTINE_NAME "
            "FROM information_schema.ROUTINES "
            "WHERE ROUTINE_SCHEMA NOT IN ('information_schema', 'mysql', 'performance_schema', "
            "'sys') ORDER BY 1, 3, 4, 2"_s);
        if (!objects)
            return fail(objects.error());
        for (const Row &r : *objects)
            choices.privilegeObjects << PrivilegeObject{.kind = text(r.at(1)),
                                                        .schema = text(r.at(2)),
                                                        .name = text(r.at(3)),
                                                        .arguments = {}};
        for (const bool roles : {true, false}) {
            Result<QList<ObjectNode>> nodes = accounts(roles);
            if (!nodes)
                return fail(nodes.error());
            for (const ObjectNode &n : *nodes) {
                if (!n.isSystem)
                    (roles ? choices.roles : choices.users) << n.ref.name;
            }
        }
        return choices;
    }
    // A trigger's table to pick: the database's base tables (MySQL has no triggers on views).
    QStringList tables;
    const QString db = path.find(kind::Database);
    if (!db.isEmpty()) {
        auto rows = query(m_conn,
                          QStringLiteral("SELECT TABLE_NAME FROM information_schema.TABLES "
                                         "WHERE TABLE_SCHEMA = ? AND TABLE_TYPE = 'BASE TABLE' "
                                         "ORDER BY TABLE_NAME"),
                          {Value::text(db)});
        if (!rows)
            return fail(rows.error());
        for (const Row &r : *rows)
            tables << text(r.at(0));
    }
    return EditChoices{.types = types,
                       .indexMethods = {u"BTREE"_s, u"HASH"_s, u"FULLTEXT"_s, u"SPATIAL"_s},
                       .languages = {u"SQL"_s},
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

Result<QList<DependencyDef>> MySqlCatalog::dependencies(const ObjectPath &path)
{
    if (!path.isRoot() && (path.last().kind == kind::User || path.last().kind == kind::Role)) {
        // The views, routines, triggers and events running as the account (their DEFINER):
        // they fail once it is dropped (decision 266).
        if (path.last().kind == kind::Role && !accountFeatures().roleHosts)
            return QList<DependencyDef>{};
        const Value definer = Value::text(path.last().name);
        auto rows = query(
            m_conn,
            u"SELECT TABLE_SCHEMA, 'view', TABLE_NAME FROM information_schema.VIEWS "
            "WHERE DEFINER = ? UNION ALL SELECT ROUTINE_SCHEMA, LOWER(ROUTINE_TYPE), ROUTINE_NAME "
            "FROM information_schema.ROUTINES WHERE DEFINER = ? UNION ALL "
            "SELECT TRIGGER_SCHEMA, 'trigger', TRIGGER_NAME FROM information_schema.TRIGGERS "
            "WHERE DEFINER = ? UNION ALL SELECT EVENT_SCHEMA, 'event', EVENT_NAME "
            "FROM information_schema.EVENTS WHERE DEFINER = ? ORDER BY 1, 2, 3"_s,
            {definer, definer, definer, definer});
        if (!rows)
            return fail(rows.error());
        QList<DependencyDef> out;
        for (const Row &r : *rows) {
            static const QHash<QString, std::pair<QLatin1StringView, QLatin1StringView>> kinds{
                {u"view"_s, {kind::View, group::Views}},
                {u"function"_s, {kind::Function, group::Functions}},
                {u"procedure"_s, {kind::Procedure, group::Procedures}},
                {u"trigger"_s, {kind::Trigger, group::Triggers}},
                {u"event"_s, {kind::Event, group::Events}}};
            const auto [kindName, groupName] = kinds.value(text(r.at(1)));
            const ObjectPath found
                = ObjectPath{}
                      .child({.kind = kind::Database, .name = text(r.at(0)), .oid = {}})
                      .child({.kind = kind::Group, .name = groupName, .oid = {}})
                      .child({.kind = kindName, .name = text(r.at(2)), .oid = {}});
            out.append({.usedBy = true, .object = {.path = found, .icon = iconFor(kindName)}});
        }
        return out;
    }
    if (!path.isRoot() && path.last().kind == kind::Function) {
        // The views calling a stored function (VIEW_ROUTINE_USAGE, MySQL 8.0.13+); what a
        // routine's body uses isn't recorded.
        auto rows = query(m_conn,
                          u"SELECT TABLE_SCHEMA, TABLE_NAME FROM "
                          "information_schema.VIEW_ROUTINE_USAGE "
                          "WHERE SPECIFIC_SCHEMA = ? AND SPECIFIC_NAME = ? ORDER BY 1, 2"_s,
                          {Value::text(path.find(kind::Database)), Value::text(path.last().name)});
        if (!rows) {
            if (rows.error().message.contains(u"VIEW_ROUTINE_USAGE"_s, Qt::CaseInsensitive))
                return fail(DbError::Category::Unsupported,
                            u"This server doesn't report which views call a function (MySQL "
                            "8.0.13 and later do)."_s);
            return fail(rows.error());
        }
        QList<DependencyDef> out;
        for (const Row &r : *rows) {
            const ObjectPath found
                = ObjectPath{}
                      .child({.kind = kind::Database, .name = text(r.at(0)), .oid = {}})
                      .child({.kind = kind::Group, .name = group::Views, .oid = {}})
                      .child({.kind = kind::View, .name = text(r.at(1)), .oid = {}});
            out.append({.usedBy = true, .object = {.path = found, .icon = iconFor(kind::View)}});
        }
        return out;
    }
    if (!path.isRoot() && path.last().kind == kind::Procedure)
        return QList<DependencyDef>{}; // nothing records what calls or is called by one
    if (!path.isRoot() && path.last().kind == kind::Event)
        return QList<DependencyDef>{}; // nor what an event's body uses
    if (!path.isRoot() && path.last().kind == kind::Sequence)
        return QList<DependencyDef>{}; // nor which defaults or bodies call NEXTVAL()
    if (!path.isRoot() && path.last().kind == kind::Trigger) {
        // A trigger uses its table; what its body uses isn't recorded.
        Result<TriggerDef> t = trigger(path);
        if (!t)
            return fail(t.error());
        const ObjectPath table = ObjectPath{}
                                     .child({.kind = kind::Database, .name = t->schema, .oid = {}})
                                     .child({.kind = kind::Group, .name = group::Tables, .oid = {}})
                                     .child({.kind = kind::Table, .name = t->table, .oid = {}});
        return QList<DependencyDef>{
            {.usedBy = false, .object = {.path = table, .icon = iconFor(kind::Table)}}};
    }
    const std::optional<Target> target = targetOf(path);
    if (!target || (target->kind != kind::View && target->kind != kind::Table))
        return fail(badPath(path));
    // VIEW_TABLE_USAGE is MySQL 8.0.13+; MySQL 5.7 and MariaDB don't have it.
    auto rows = query(m_conn,
                      u"SELECT 0, u.TABLE_SCHEMA, u.TABLE_NAME, t.TABLE_TYPE = 'VIEW' "
                      "FROM information_schema.VIEW_TABLE_USAGE u "
                      "LEFT JOIN information_schema.TABLES t "
                      "ON t.TABLE_SCHEMA = u.TABLE_SCHEMA AND t.TABLE_NAME = u.TABLE_NAME "
                      "WHERE u.VIEW_SCHEMA = ? AND u.VIEW_NAME = ? "
                      "UNION SELECT 1, u.VIEW_SCHEMA, u.VIEW_NAME, 1 "
                      "FROM information_schema.VIEW_TABLE_USAGE u "
                      "WHERE u.TABLE_SCHEMA = ? AND u.TABLE_NAME = ? "
                      "ORDER BY 1, 2, 3"_s,
                      {Value::text(target->database), Value::text(target->name),
                       Value::text(target->database), Value::text(target->name)});
    if (!rows) {
        if (rows.error().message.contains(u"VIEW_TABLE_USAGE"_s, Qt::CaseInsensitive))
            return fail(DbError::Category::Unsupported,
                        u"This server doesn't report what views use (MySQL 8.0.13 and later "
                        "do)."_s);
        return fail(rows.error());
    }
    QList<DependencyDef> out;
    for (const Row &r : *rows) {
        const QLatin1StringView k = integer(r.at(3)) == 1 ? kind::View : kind::Table;
        const ObjectPath found
            = ObjectPath{}
                  .child({.kind = kind::Database, .name = text(r.at(1)), .oid = {}})
                  .child({.kind = kind::Group, .name = catalog::groupOf(k), .oid = {}})
                  .child({.kind = k, .name = text(r.at(2)), .oid = {}});
        out.append(
            {.usedBy = integer(r.at(0)) == 1, .object = {.path = found, .icon = iconFor(k)}});
    }
    return out;
}

Result<ViewDef> MySqlCatalog::view(const ObjectPath &path)
{
    const std::optional<Target> target = targetOf(path);
    if (!target || target->kind != kind::View || path.last().kind != kind::View)
        return fail(badPath(path));
    auto rows = query(m_conn,
                      u"SELECT VIEW_DEFINITION, CHECK_OPTION, DEFINER, SECURITY_TYPE "
                      "FROM information_schema.VIEWS WHERE TABLE_SCHEMA = ? AND TABLE_NAME = ?"_s,
                      {Value::text(target->database), Value::text(target->name)});
    if (!rows)
        return fail(rows.error());
    if (rows->isEmpty())
        return fail(badPath(path));
    const Row &r = rows->first();
    ViewDef v;
    v.schema = target->database;
    v.name = target->name;
    v.query = text(r.at(0)).trimmed();
    if (const QString check = text(r.at(1)).toUpper(); check != u"NONE")
        v.checkOption = check;
    v.definer = text(r.at(2));
    v.sqlSecurity = text(r.at(3)).toUpper();
    // MySQL's information_schema has no algorithm; SHOW CREATE VIEW starts with it.
    Result<QString> create = showCreate(u"VIEW"_s, qualified(v.schema, v.name), 1);
    if (!create)
        return fail(create.error());
    static const QRegularExpression algorithm(u"\\bALGORITHM\\s*=\\s*(\\w+)"_s,
                                              QRegularExpression::CaseInsensitiveOption);
    if (const QRegularExpressionMatch m = algorithm.match(*create); m.hasMatch())
        v.algorithm = m.captured(1).toUpper();
    Result<TableDef> columns = table(path);
    if (!columns)
        return fail(columns.error());
    v.columns = columns->columns;
    return v;
}

// A function or procedure (decision 257) from information_schema.ROUTINES and PARAMETERS.
Result<TriggerDef> MySqlCatalog::trigger(const ObjectPath &path)
{
    if (path.isRoot() || path.last().kind != kind::Trigger)
        return fail(badPath(path));
    const QString database = path.find(kind::Database);
    auto rows = query(m_conn,
                      u"SELECT TRIGGER_NAME, EVENT_OBJECT_TABLE, ACTION_TIMING, "
                      "EVENT_MANIPULATION, ACTION_STATEMENT, ACTION_ORDER, DEFINER "
                      "FROM information_schema.TRIGGERS "
                      "WHERE TRIGGER_SCHEMA = ? AND TRIGGER_NAME = ?"_s,
                      {Value::text(database), Value::text(path.last().name)});
    if (!rows)
        return fail(rows.error());
    if (rows->isEmpty())
        return fail(badPath(path));
    const Row &r = rows->first();
    TriggerDef out;
    out.schema = database;
    out.name = text(r.at(0));
    out.table = text(r.at(1));
    // Below a table, it must be that table's.
    if (const QString parent = path.find(kind::Table);
        !parent.isEmpty() && parent.compare(out.table, Qt::CaseInsensitive) != 0)
        return fail(badPath(path));
    out.timing = text(r.at(2)).toUpper();
    out.events = {text(r.at(3)).toUpper()};
    out.body = text(r.at(4));
    out.definer = text(r.at(6));
    // Not the first of its table, timing and event: it FOLLOWS the one before it, so creating
    // it again keeps its place.
    if (const qint64 order = integer(r.at(5)); order > 1) {
        auto previous
            = query(m_conn,
                    u"SELECT TRIGGER_NAME FROM information_schema.TRIGGERS "
                    "WHERE TRIGGER_SCHEMA = ? AND EVENT_OBJECT_TABLE = ? "
                    "AND ACTION_TIMING = ? AND EVENT_MANIPULATION = ? "
                    "AND ACTION_ORDER = ?"_s,
                    {Value::text(database), Value::text(out.table), Value::text(out.timing),
                     Value::text(out.events.first()), Value::fromInt(order - 1)});
        if (!previous)
            return fail(previous.error());
        if (!previous->isEmpty()) {
            out.order = u"FOLLOWS"_s;
            out.orderTrigger = text(previous->first().at(0));
        }
    }
    return out;
}

Result<EventDef> MySqlCatalog::event(const ObjectPath &path)
{
    if (path.isRoot() || path.last().kind != kind::Event)
        return fail(badPath(path));
    const QString database = path.find(kind::Database);
    auto rows = query(m_conn,
                      u"SELECT EVENT_NAME, DEFINER, EVENT_DEFINITION, EVENT_TYPE, "
                      "DATE_FORMAT(EXECUTE_AT, '%Y-%m-%d %H:%i:%s'), INTERVAL_VALUE, "
                      "INTERVAL_FIELD, DATE_FORMAT(STARTS, '%Y-%m-%d %H:%i:%s'), "
                      "DATE_FORMAT(ENDS, '%Y-%m-%d %H:%i:%s'), STATUS, ON_COMPLETION, "
                      "EVENT_COMMENT FROM information_schema.EVENTS "
                      "WHERE EVENT_SCHEMA = ? AND EVENT_NAME = ?"_s,
                      {Value::text(database), Value::text(path.last().name)});
    if (!rows)
        return fail(rows.error());
    if (rows->isEmpty())
        return fail(badPath(path));
    const Row &r = rows->first();
    EventDef out;
    out.schema = database;
    out.name = text(r.at(0));
    out.definer = text(r.at(1));
    out.body = text(r.at(2));
    if (text(r.at(3)).toUpper() == u"ONE TIME") {
        out.at = text(r.at(4));
    } else {
        out.interval = text(r.at(5));
        out.unit = text(r.at(6)).toUpper();
        out.starts = text(r.at(7));
        out.ends = text(r.at(8));
    }
    const QString status = text(r.at(9)).toUpper();
    out.status = status == u"ENABLED" || status == u"DISABLED" ? status : u"REPLICA"_s;
    out.preserve = text(r.at(10)).toUpper() == u"PRESERVE";
    out.comment = text(r.at(11));
    return out;
}

Result<SequenceDef> MySqlCatalog::sequence(const ObjectPath &path)
{
    if (path.isRoot() || path.last().kind != kind::Sequence)
        return fail(badPath(path));
    const QString database = path.find(kind::Database);
    auto table = query(m_conn,
                       u"SELECT TABLE_COMMENT FROM information_schema.TABLES "
                       "WHERE TABLE_SCHEMA = ? AND TABLE_NAME = ? AND TABLE_TYPE = 'SEQUENCE'"_s,
                       {Value::text(database), Value::text(path.last().name)});
    if (!table)
        return fail(table.error());
    if (table->isEmpty())
        return fail(badPath(path));
    // A sequence reads as a table of one row: its definition and the next value not cached.
    auto rows = query(
        m_conn,
        u"SELECT next_not_cached_value, minimum_value, maximum_value, start_value, "
        "increment, cache_size, cycle_option FROM %1"_s.arg(qualified(database, path.last().name)));
    if (!rows)
        return fail(rows.error());
    if (rows->isEmpty())
        return fail(badPath(path));
    const Row &r = rows->first();
    SequenceDef out;
    out.schema = database;
    out.name = path.last().name;
    out.nextNotCached = text(r.at(0));
    out.minimum = text(r.at(1));
    out.maximum = text(r.at(2));
    out.start = text(r.at(3));
    out.increment = text(r.at(4));
    out.cache = text(r.at(5));
    out.cycle = integer(r.at(6)) != 0;
    out.comment = text(table->first().at(0));
    return out;
}

Result<RoutineDef> MySqlCatalog::routine(const ObjectPath &path)
{
    if (path.isRoot()
        || (path.last().kind != kind::Function && path.last().kind != kind::Procedure))
        return fail(badPath(path));
    const QString database = path.find(kind::Database);
    const bool function = path.last().kind == kind::Function;
    const QList<Value> params{Value::text(database), Value::text(path.last().name),
                              Value::text(function ? u"FUNCTION"_s : u"PROCEDURE"_s)};
    auto rows = query(m_conn,
                      u"SELECT ROUTINE_NAME, ROUTINE_DEFINITION, DTD_IDENTIFIER, "
                      "IS_DETERMINISTIC, SQL_DATA_ACCESS, SECURITY_TYPE, DEFINER, "
                      "ROUTINE_COMMENT FROM information_schema.ROUTINES "
                      "WHERE ROUTINE_SCHEMA = ? AND ROUTINE_NAME = ? AND ROUTINE_TYPE = ?"_s,
                      params);
    if (!rows)
        return fail(rows.error());
    if (rows->isEmpty())
        return fail(badPath(path));
    const Row &r = rows->first();
    if (r.at(1).isNull())
        return fail(DbError::Category::Permission,
                    u"The server doesn't show this routine's body to you: only its definer, "
                    "or a user with SHOW_ROUTINE (MySQL) or SELECT on mysql.proc (MariaDB), "
                    "can read it."_s);
    RoutineDef out;
    out.schema = database;
    out.name = text(r.at(0));
    out.kind = function ? QString(kind::Function) : QString(kind::Procedure);
    out.language = u"SQL"_s;
    out.body = text(r.at(1));
    if (function)
        out.returnType = text(r.at(2));
    out.deterministic = text(r.at(3)).toUpper() == u"YES";
    out.dataAccess = text(r.at(4)).toUpper();
    out.sqlSecurity = text(r.at(5)).toUpper();
    out.definer = text(r.at(6));
    out.comment = text(r.at(7));
    auto arguments = query(m_conn,
                           u"SELECT PARAMETER_MODE, PARAMETER_NAME, DTD_IDENTIFIER "
                           "FROM information_schema.PARAMETERS WHERE SPECIFIC_SCHEMA = ? "
                           "AND SPECIFIC_NAME = ? AND ROUTINE_TYPE = ? AND ORDINAL_POSITION > 0 "
                           "ORDER BY ORDINAL_POSITION"_s,
                           params);
    if (!arguments)
        return fail(arguments.error());
    for (const Row &a : *arguments) {
        RoutineArgument argument;
        if (!a.at(0).isNull())
            argument.mode = text(a.at(0)).toUpper();
        argument.name = text(a.at(1));
        argument.type = text(a.at(2));
        out.arguments << argument;
    }
    return out;
}

Result<TableDef> MySqlCatalog::table(const ObjectPath &path)
{
    const std::optional<Target> target = targetOf(path);
    if (!target)
        return fail(badPath(path));
    Result<QList<TableDef>> tables = tablesIn(target->database, target->name);
    if (!tables)
        return fail(tables.error());
    if (tables->isEmpty()) {
        DbError e;
        e.message = QStringLiteral("No such table or view: %1").arg(target->name);
        return fail(e);
    }
    return tables->first();
}

Result<QList<TableDef>> MySqlCatalog::tables(const ObjectPath &container)
{
    const QString database = container.find(kind::Database);
    if (database.isEmpty() || container.last().kind != kind::Database)
        return fail(badPath(container));
    Result<QList<TableDef>> all = tablesIn(database, {});
    if (!all)
        return fail(all.error());
    // In children()'s order: tables, then views, each by name.
    QHash<QString, qsizetype> byName;
    for (qsizetype i = 0; i < all->size(); ++i)
        byName.insert(all->at(i).name, i);
    QList<TableDef> out;
    Result<QList<ObjectNode>> groups = children(container);
    if (!groups)
        return fail(groups.error());
    for (const ObjectNode &g : *groups) {
        if (g.ref.kind != kind::Group
            || (g.ref.name != group::Tables && g.ref.name != group::Views))
            continue;
        Result<QList<ObjectNode>> nodes = children(container.child(g.ref));
        if (!nodes)
            return fail(nodes.error());
        for (const ObjectNode &n : *nodes) {
            if (const auto it = byName.constFind(n.ref.name);
                !n.isSystem && it != byName.constEnd())
                out.append(all->at(*it));
        }
    }
    return out;
}

// The tables and views of `database` (`only`: just that one), read together: six catalog queries
// however many there are. In no particular order.
Result<QList<TableDef>> MySqlCatalog::tablesIn(const QString &database, const QString &only)
{
    QList<Value> params{Value::text(database)};
    if (!only.isEmpty())
        params << Value::text(only);
    // The condition on each query's schema and table columns.
    const auto where = [&](QLatin1StringView schemaColumn, QLatin1StringView tableColumn) {
        return only.isEmpty() ? QStringLiteral("%1 = ?").arg(schemaColumn)
                              : QStringLiteral("%1 = ? AND %2 = ?").arg(schemaColumn, tableColumn);
    };

    auto head = query(m_conn,
                      QStringLiteral("SELECT TABLE_TYPE, ENGINE, TABLE_ROWS, TABLE_COLLATION, "
                                     "TABLE_COMMENT, AUTO_INCREMENT, TABLE_NAME "
                                     "FROM information_schema.TABLES WHERE %1")
                          .arg(where("TABLE_SCHEMA"_L1, "TABLE_NAME"_L1)),
                      params);
    if (!head)
        return fail(head.error());
    QList<TableDef> out;
    QHash<QString, qsizetype> index; // table name -> position in `out`
    for (const Row &h : *head) {
        TableDef t;
        t.schema = database;
        t.name = text(h.at(6));
        t.kind = text(h.at(0)) == u"VIEW" ? QString(kind::View) : QString(kind::Table);
        if (t.kind == kind::Table) {
            t.comment = text(h.at(4));
            t.options.insert(QStringLiteral("engine"), text(h.at(1)));
            t.options.insert(QStringLiteral("collation"), text(h.at(3)));
            if (!h.at(2).isNull())
                t.options.insert(QStringLiteral("rows"), integer(h.at(2)));
            if (!h.at(5).isNull())
                t.options.insert(QStringLiteral("autoIncrement"), integer(h.at(5)));
        }
        index.insert(t.name, out.size());
        out.append(t);
    }
    // Each row's table, by the name in column `at`; views get columns only.
    const auto tableOf = [&](const Row &r, qsizetype at, bool viewsToo) -> TableDef * {
        const auto it = index.constFind(text(r.at(at)));
        if (it == index.constEnd() || (!viewsToo && out.at(*it).kind == kind::View))
            return nullptr;
        return &out[*it];
    };

    const bool mariadb = isMariaDb();
    auto cols = query(m_conn,
                      QStringLiteral("SELECT COLUMN_NAME, COLUMN_TYPE, DATA_TYPE, IS_NULLABLE, "
                                     "COLUMN_DEFAULT, EXTRA, COLLATION_NAME, COLUMN_COMMENT, "
                                     "GENERATION_EXPRESSION, TABLE_NAME "
                                     "FROM information_schema.COLUMNS WHERE %1 "
                                     "ORDER BY TABLE_NAME, ORDINAL_POSITION")
                          .arg(where("TABLE_SCHEMA"_L1, "TABLE_NAME"_L1)),
                      params);
    if (!cols)
        return fail(cols.error());
    for (const Row &r : *cols) {
        TableDef *t = tableOf(r, 9, true);
        if (!t)
            continue;
        ColumnDef c;
        c.name = text(r.at(0));
        c.type = text(r.at(1));
        const QString dataType = text(r.at(2));
        c.kind = kindForDataType(dataType, c.type);
        c.nullable = text(r.at(3)) == u"YES";
        const QString extra = text(r.at(5));
        c.autoIncrement = extra.contains(u"auto_increment", Qt::CaseInsensitive);
        // "on update CURRENT_TIMESTAMP(3)" (MySQL), "on update current_timestamp()" (MariaDB)
        if (const qsizetype at = extra.indexOf(u"on update ", 0, Qt::CaseInsensitive); at >= 0)
            c.onUpdate = extra.mid(at + 10).section(u' ', 0, 0);
        c.collation = text(r.at(6));
        c.comment = text(r.at(7));
        if (dataType.compare(u"enum", Qt::CaseInsensitive) == 0
            || dataType.compare(u"set", Qt::CaseInsensitive) == 0) {
            c.enumValues = enumMembers(c.type);
            c.isSet = dataType.compare(u"set", Qt::CaseInsensitive) == 0;
        }
        const bool generated = extra.contains(u"GENERATED", Qt::CaseInsensitive) // MySQL
            || extra.contains(u"VIRTUAL", Qt::CaseInsensitive) // MariaDB
            || extra.contains(u"PERSISTENT", Qt::CaseInsensitive) || extra.contains(u"STORED");
        if (generated && !extra.contains(u"DEFAULT_GENERATED")) {
            c.generatedExpr = text(r.at(8));
            c.generatedStored = extra.contains(u"STORED", Qt::CaseInsensitive)
                || extra.contains(u"PERSISTENT", Qt::CaseInsensitive);
        } else if (!r.at(4).isNull()) {
            // MariaDB reports SQL expressions ('abc', NULL, current_timestamp()); MySQL reports
            // the plain value, or an expression when EXTRA says DEFAULT_GENERATED.
            const QString def = text(r.at(4));
            if (mariadb)
                c.defaultExpr = def == u"NULL" ? QString() : def;
            else if (def.startsWith(u"CURRENT_TIMESTAMP", Qt::CaseInsensitive)
                     || (isNumericType(dataType) && !extra.contains(u"DEFAULT_GENERATED")))
                c.defaultExpr = def;
            else if (extra.contains(u"DEFAULT_GENERATED"))
                c.defaultExpr = u'(' + def + u')'; // DEFAULT (uuid()): restatable as it is
            else
                c.defaultExpr = dialect().quoteLiteral(Value::text(def));
        }
        t->columns.append(c);
    }

    auto stats
        = query(m_conn,
                QStringLiteral("SELECT INDEX_NAME, NON_UNIQUE, COLUMN_NAME, INDEX_TYPE, SUB_PART, "
                               "TABLE_NAME FROM information_schema.STATISTICS WHERE %1 "
                               "ORDER BY TABLE_NAME, INDEX_NAME = 'PRIMARY' DESC, INDEX_NAME, "
                               "SEQ_IN_INDEX")
                    .arg(where("TABLE_SCHEMA"_L1, "TABLE_NAME"_L1)),
                params);
    if (!stats)
        return fail(stats.error());
    for (const Row &r : *stats) {
        TableDef *t = tableOf(r, 5, false);
        if (!t)
            continue;
        const QString name = text(r.at(0));
        if (t->indexes.isEmpty() || t->indexes.last().name != name) {
            IndexDef i;
            i.name = name;
            i.unique = integer(r.at(1)) == 0;
            i.primary = name == u"PRIMARY";
            i.method = text(r.at(3));
            t->indexes.append(i);
        }
        QString column = r.at(2).isNull() ? QStringLiteral("<expression>") : text(r.at(2));
        if (!r.at(4).isNull())
            column += QStringLiteral("(%1)").arg(integer(r.at(4))); // prefix length
        t->indexes.last().columns.append(column);
    }
    for (TableDef &t : out) {
        for (const IndexDef &i : std::as_const(t.indexes)) {
            if (i.primary) {
                t.primaryKeyName = i.name;
                t.primaryKey = i.columns;
            } else if (i.unique) {
                t.uniques.append({.name = i.name, .columns = i.columns, .expression = {}});
            }
        }
    }

    auto fks = query(
        m_conn,
        QStringLiteral("SELECT k.CONSTRAINT_NAME, k.COLUMN_NAME, k.REFERENCED_TABLE_SCHEMA, "
                       "k.REFERENCED_TABLE_NAME, k.REFERENCED_COLUMN_NAME, r.UPDATE_RULE, "
                       "r.DELETE_RULE, k.TABLE_NAME FROM information_schema.KEY_COLUMN_USAGE k "
                       "JOIN information_schema.REFERENTIAL_CONSTRAINTS r "
                       "ON r.CONSTRAINT_SCHEMA = k.CONSTRAINT_SCHEMA "
                       "AND r.CONSTRAINT_NAME = k.CONSTRAINT_NAME "
                       "AND r.TABLE_NAME = k.TABLE_NAME "
                       "WHERE %1 AND k.REFERENCED_TABLE_NAME IS NOT NULL "
                       "ORDER BY k.TABLE_NAME, k.CONSTRAINT_NAME, k.ORDINAL_POSITION")
            .arg(where("k.TABLE_SCHEMA"_L1, "k.TABLE_NAME"_L1)),
        params);
    if (!fks)
        return fail(fks.error());
    for (const Row &r : *fks) {
        TableDef *t = tableOf(r, 7, false);
        if (!t)
            continue;
        const QString name = text(r.at(0));
        if (t->foreignKeys.isEmpty() || t->foreignKeys.last().name != name) {
            t->foreignKeys.append({.name = name,
                                   .columns = {},
                                   .refSchema = text(r.at(2)),
                                   .refTable = text(r.at(3)),
                                   .refColumns = {},
                                   .onUpdate = text(r.at(5)),
                                   .onDelete = text(r.at(6))});
        }
        t->foreignKeys.last().columns.append(text(r.at(1)));
        t->foreignKeys.last().refColumns.append(text(r.at(4)));
    }

    // CHECK constraints: MySQL 8.0.16+, MariaDB (whose check names are unique per table only).
    const ServerInfo info = m_conn.serverInfo();
    if (mariadb || info.versionNumber >= 80016) {
        auto checks = query(
            m_conn,
            QStringLiteral("SELECT tc.CONSTRAINT_NAME, cc.CHECK_CLAUSE, tc.TABLE_NAME "
                           "FROM information_schema.TABLE_CONSTRAINTS tc "
                           "JOIN information_schema.CHECK_CONSTRAINTS cc "
                           "ON cc.CONSTRAINT_SCHEMA = tc.CONSTRAINT_SCHEMA "
                           "AND cc.CONSTRAINT_NAME = tc.CONSTRAINT_NAME %1"
                           "WHERE %2 AND tc.CONSTRAINT_TYPE = 'CHECK' "
                           "ORDER BY tc.TABLE_NAME, tc.CONSTRAINT_NAME")
                .arg(mariadb ? QStringLiteral("AND cc.TABLE_NAME = tc.TABLE_NAME ") : QString(),
                     where("tc.TABLE_SCHEMA"_L1, "tc.TABLE_NAME"_L1)),
            params);
        if (!checks)
            return fail(checks.error());
        for (const Row &r : *checks) {
            if (TableDef *t = tableOf(r, 2, false))
                t->checks.append(
                    {.name = text(r.at(0)), .columns = {}, .expression = text(r.at(1))});
        }
    }

    auto triggers = query(m_conn,
                          QStringLiteral("SELECT TRIGGER_NAME, ACTION_TIMING, EVENT_MANIPULATION, "
                                         "ACTION_STATEMENT, EVENT_OBJECT_TABLE "
                                         "FROM information_schema.TRIGGERS WHERE %1 "
                                         "ORDER BY EVENT_OBJECT_TABLE, TRIGGER_NAME")
                              .arg(where("EVENT_OBJECT_SCHEMA"_L1, "EVENT_OBJECT_TABLE"_L1)),
                          params);
    if (!triggers)
        return fail(triggers.error());
    for (const Row &r : *triggers) {
        TableDef *t = tableOf(r, 4, false);
        if (!t)
            continue;
        TriggerDef tr;
        tr.name = text(r.at(0));
        tr.timing = text(r.at(1));
        tr.events = {text(r.at(2))};
        tr.definition = QStringLiteral("CREATE TRIGGER %1 %2 %3 ON %4 FOR EACH ROW %5")
                            .arg(ident(tr.name), tr.timing, tr.events.first(),
                                 qualified(t->schema, t->name), text(r.at(3)));
        t->triggers.append(tr);
    }
    return out;
}

Result<QString> MySqlCatalog::showCreate(const QString &what, const QString &name, int column)
{
    auto rows = query(m_conn, QStringLiteral("SHOW CREATE %1 %2").arg(what, name));
    if (!rows)
        return fail(rows.error());
    if (rows->isEmpty() || rows->first().size() <= column)
        return fail(DbError::Category::Other, QStringLiteral("No definition for %1").arg(name));
    return text(rows->first().at(column));
}

Result<QString> MySqlCatalog::ddl(const ObjectPath &path)
{
    if (path.isRoot())
        return fail(badPath(path));
    const ObjectRef &last = path.last();
    if (last.kind == kind::User || last.kind == kind::Role) {
        // As the dialect would create it (no password: SHOW CREATE USER would show its hash).
        Result<RoleDef> def = role(path);
        if (!def)
            return fail(def.error());
        Result<DdlPlan> plan = dialect().roleChanges({.before = {},
                                                      .after = *def,
                                                      .user = last.kind == kind::User,
                                                      .features = accountFeatures()});
        if (!plan)
            return fail(plan.error());
        QStringList statements;
        for (const DdlStep &step : plan->steps)
            statements << step.shown();
        return statements.join(u";\n"_s) + u";\n"_s;
    }
    const QString db = path.find(kind::Database);
    const QString name = qualified(db, last.name);

    if (last.kind == kind::Database)
        return terminated(showCreate(QStringLiteral("DATABASE"), ident(last.name), 1));
    if (last.kind == kind::View)
        return terminated(showCreate(QStringLiteral("VIEW"), name, 1));
    if (last.kind == kind::Function || last.kind == kind::Procedure) {
        const QString what = last.kind == kind::Function ? QStringLiteral("FUNCTION")
                                                         : QStringLiteral("PROCEDURE");
        return terminated(showCreate(what, name, 2));
    }
    if (last.kind == kind::Event)
        return terminated(showCreate(QStringLiteral("EVENT"), name, 3));
    if (last.kind == kind::Sequence)
        return terminated(showCreate(QStringLiteral("SEQUENCE"), name, 1));
    if (last.kind == kind::Trigger && !targetOf(path))
        return terminated(showCreate(QStringLiteral("TRIGGER"), name, 2));

    if (last.kind == kind::Table) {
        Result<QString> create = showCreate(QStringLiteral("TABLE"), name, 1);
        if (!create)
            return create;
        QString out = *create + QStringLiteral(";\n");
        Result<TableDef> def = table(path);
        if (!def)
            return fail(def.error());
        for (const TriggerDef &tr : def->triggers) {
            Result<QString> trigger
                = showCreate(QStringLiteral("TRIGGER"), qualified(db, tr.name), 2);
            if (trigger)
                out += u'\n' + *trigger + QStringLiteral(";\n");
        }
        return out;
    }

    // Objects inside a table: built from its definition.
    const std::optional<Target> target = targetOf(path);
    if (!target)
        return fail(badPath(path));
    Result<TableDef> def = table(path);
    if (!def)
        return fail(def.error());
    const QString tableName = qualified(def->schema, def->name);
    // Index columns may carry a prefix length: "name(10)" → `name`(10).
    const auto columns = [](const QStringList &list) {
        static const QRegularExpression prefixed(QStringLiteral("^(.*)\\((\\d+)\\)$"));
        QStringList out;
        for (const QString &c : list) {
            if (c.startsWith(u'<')) {
                out << c;
            } else if (const QRegularExpressionMatch m = prefixed.match(c); m.hasMatch()) {
                out << ident(m.captured(1)) + u'(' + m.captured(2) + u')';
            } else {
                out << ident(c);
            }
        }
        return out.join(u", ");
    };
    if (last.kind == kind::Trigger) {
        return terminated(
            showCreate(QStringLiteral("TRIGGER"), qualified(def->schema, last.name), 2));
    }
    if (last.kind == kind::Index) {
        for (const IndexDef &i : def->indexes) {
            if (i.name != last.name)
                continue;
            if (i.primary)
                return QStringLiteral("ALTER TABLE %1 ADD PRIMARY KEY (%2);\n")
                    .arg(tableName, columns(i.columns));
            return QStringLiteral("CREATE %1INDEX %2 ON %3 (%4);\n")
                .arg(i.unique ? QStringLiteral("UNIQUE ") : QString(), ident(i.name), tableName,
                     columns(i.columns));
        }
    }
    if (last.kind == kind::Constraint) {
        if (last.name == u"PRIMARY")
            return QStringLiteral("ALTER TABLE %1 ADD PRIMARY KEY (%2);\n")
                .arg(tableName, columns(def->primaryKey));
        for (const ForeignKeyDef &fk : def->foreignKeys) {
            if (fk.name == last.name)
                return QStringLiteral("ALTER TABLE %1 ADD CONSTRAINT %2 FOREIGN KEY (%3) "
                                      "REFERENCES %4 (%5) ON UPDATE %6 ON DELETE %7;\n")
                    .arg(tableName, ident(fk.name), columns(fk.columns),
                         qualified(fk.refSchema, fk.refTable), columns(fk.refColumns), fk.onUpdate,
                         fk.onDelete);
        }
        for (const ConstraintDef &c : def->checks) {
            if (c.name == last.name)
                return QStringLiteral("ALTER TABLE %1 ADD CONSTRAINT %2 CHECK (%3);\n")
                    .arg(tableName, ident(c.name), c.expression);
        }
        for (const ConstraintDef &u : def->uniques) {
            if (u.name == last.name)
                return QStringLiteral("ALTER TABLE %1 ADD CONSTRAINT %2 UNIQUE (%3);\n")
                    .arg(tableName, ident(u.name), columns(u.columns));
        }
    }
    return fail(badPath(path));
}

} // namespace owl::mysql
