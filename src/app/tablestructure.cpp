// SPDX-License-Identifier: GPL-3.0-or-later
#include "tablestructure.h"

#include "appcontext.h"
#include "owl/core/catalogcache.h"
#include "owl/core/connectionworker.h"
#include "owl/core/driver.h"
#include "resultmodel.h"
#include "session.h"
#include "sessionmanager.h"

#include <QPointer>
#include <QSet>

#include <algorithm>

using namespace Qt::StringLiterals;

namespace owl::app {

namespace {

// The value kind a type name suggests: "varchar(20)" → Text; Unknown for names it doesn't know
// (domains, enums, custom types).
ValueKind kindOfTypeName(const QString &typeName)
{
    QString type = typeName.trimmed().toLower();
    if (type.endsWith(u"[]") || type.startsWith(u'_'))
        return ValueKind::Array;
    if (type.startsWith(u"enum") || type.startsWith(u"set"))
        return ValueKind::Text;
    type = type.left(type.indexOf(u'('));
    const auto has = [&type](std::initializer_list<QStringView> words) {
        return std::ranges::any_of(words, [&type](QStringView w) { return type.contains(w); });
    };
    if (has({u"json"}))
        return ValueKind::Json;
    if (has({u"uuid"}))
        return ValueKind::Uuid;
    if (has({u"bool"}))
        return ValueKind::Bool;
    if (has({u"interval", u"date", u"time", u"year"}))
        return ValueKind::Timestamp;
    if (has({u"blob", u"bytea", u"binary"}))
        return ValueKind::Bytes;
    if (has({u"int", u"serial", u"bit"}))
        return ValueKind::Int;
    if (has({u"numeric", u"decimal", u"real", u"double", u"float", u"money", u"number"}))
        return ValueKind::Decimal;
    if (has({u"char", u"text", u"clob", u"string", u"name"}))
        return ValueKind::Text;
    return ValueKind::Unknown;
}

// The grid's color family of a column (ResultModel::familyOf): by its type's name, which follows
// the editor and is what SQLite declares (its catalog kinds follow the storage affinity: DATE is
// NUMERIC); for a name that says nothing, the catalog's kind while the type is unchanged.
QString familyOf(const ColumnDef &c, const ColumnDef *was)
{
    ColumnInfo info;
    info.nativeType = c.type;
    info.kind = kindOfTypeName(c.type);
    if (info.kind == ValueKind::Unknown && was && was->type == c.type)
        info.kind = c.kind;
    return ResultModel::familyOf(info);
}

} // namespace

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
    emit editsChanged(); // lockReason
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
                           if (path != m_path) {
                               if (m_choicesAsked.contains(path))
                                   emit choicesChanged();
                               return;
                           }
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
              m_choicesAsked.removeIf([&path](const ObjectPath &p) { return p.startsWith(path); });
              if (m_path.startsWith(path))
                  start();
              else
                  loadChoices();
              emit choicesChanged();
          });
}

bool TableStructure::isCreating() const
{
    return !m_path.isRoot() && m_path.last().kind == kind::Table && m_path.last().name.isEmpty();
}

void TableStructure::start()
{
    Session *s = session();
    if (m_path.isRoot() || !s || s->state() != Session::State::Connected) {
        setLoading(false);
        return;
    }
    if (isCreating()) {
        // A new table (decision 216): nothing to load, an empty definition to edit; staged edits
        // survive a reconnect.
        setLoading(false);
        setError({});
        if (!m_def) {
            TableDef def;
            def.kind = kind::Table;
            def.schema = m_path.find(kind::Schema);
            if (def.schema.isEmpty())
                def.schema = m_path.find(kind::Database);
            m_def = std::move(def);
            emit definitionChanged();
            resetEdits();
            editsUpdated();
        }
        watch(); // for the choices
        loadChoices();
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
    loadChoices();
}

void TableStructure::reload()
{
    discard();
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
    const bool pending = changeCount() > 0; // against the definition they were made on
    m_def = std::move(def);
    emit definitionChanged();
    if (!pending) {
        resetEdits();
    } else {
        // Changed elsewhere while edits are staged: they stay; a column that is gone is new now.
        QSet<QString> names;
        const std::optional<TableDef> &now = m_def;
        if (now) {
            for (const ColumnDef &c : now->columns)
                names.insert(c.name);
        }
        for (EditRow &row : m_rows) {
            if (!row.origin.isEmpty() && !names.contains(row.origin)) {
                row.origin.clear();
                row.removed = false;
            }
        }
        // Keys and constraints that are gone are new too.
        QSet<QString> items;
        if (now) {
            if (!now->primaryKey.isEmpty())
                items << (now->primaryKeyName.isEmpty() ? u"PRIMARY"_s : now->primaryKeyName);
            for (const ConstraintDef &u : now->uniques)
                items << u.name;
            for (const IndexDef &i : now->indexes)
                items << i.name;
            for (const ForeignKeyDef &fk : now->foreignKeys)
                items << fk.name;
            for (const ConstraintDef &c : now->checks)
                items << c.name;
        }
        for (QList<ItemRow> *rows : {&m_keys, &m_foreignKeys, &m_checks}) {
            for (ItemRow &item : *rows) {
                if (!item.origin.isEmpty() && !items.contains(item.origin)) {
                    item.origin.clear();
                    item.original.clear();
                    item.removed = false;
                }
            }
        }
    }
    editsUpdated();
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
    // Key marks follow the edited keys (by the columns' current names).
    QSet<QString> referencing;
    for (const ItemRow &fk : m_foreignKeys) {
        if (!fk.removed && goesWith(fk).isEmpty()) {
            for (const QString &c : fk.values.value(u"columns"_s).toStringList())
                referencing.insert(c);
        }
    }
    QStringList primaryKey;
    for (const ItemRow &key : m_keys) {
        if (key.values.value(u"kind"_s) == u"primary"_s && !key.removed && goesWith(key).isEmpty())
            primaryKey = key.values.value(u"columns"_s).toStringList();
    }
    QHash<QString, const ColumnDef *> original;
    for (const ColumnDef &c : def->columns)
        original.insert(c.name, &c);
    QVariantList out;
    out.reserve(m_rows.size());
    for (const EditRow &row : m_rows) {
        const ColumnDef &c = row.column;
        const ColumnDef *was = original.value(row.origin);
        QStringList changed;
        if (was) {
            if (c.name != was->name)
                changed << u"name"_s;
            if (c.type != was->type)
                changed << u"type"_s;
            if (c.nullable != was->nullable)
                changed << u"nullable"_s;
            if (c.defaultExpr != was->defaultExpr)
                changed << u"defaultExpr"_s;
            if (c.comment != was->comment)
                changed << u"comment"_s;
            if (c.autoIncrement != was->autoIncrement)
                changed << u"autoIncrement"_s;
        }
        const QString state = !was ? u"new"_s
            : row.removed          ? u"removed"_s
            : !changed.isEmpty()   ? u"edited"_s
                                   : QString();
        out << QVariantMap{
            {u"name"_s, c.name},
            {u"type"_s, c.type},
            {u"nullable"_s, c.nullable},
            {u"defaultExpr"_s, c.defaultExpr},
            {u"autoIncrement"_s, c.autoIncrement},
            {u"generatedExpr"_s, c.generatedExpr},
            {u"collation"_s, c.collation},
            {u"comment"_s, c.comment},
            {u"enumValues"_s, c.enumValues},
            {u"family"_s, familyOf(c, was)},
            {u"primaryKey"_s, row.removed ? 0 : static_cast<int>(primaryKey.indexOf(c.name)) + 1},
            {u"foreignKey"_s, !row.removed && referencing.contains(c.name)},
            {u"origin"_s, row.origin},
            {u"state"_s, state},
            {u"changed"_s, changed}};
    }
    return out;
}

QVariantList TableStructure::indexes() const
{
    return itemList(m_keys);
}

QVariantList TableStructure::foreignKeys() const
{
    return itemList(m_foreignKeys);
}

QVariantList TableStructure::checks() const
{
    return itemList(m_checks);
}

// Rows with their state: "new", "removed" (or taken along by a removed column), "edited".
QVariantList TableStructure::itemList(const QList<ItemRow> &rows) const
{
    QVariantList out;
    out.reserve(rows.size());
    for (const ItemRow &row : rows) {
        QVariantMap item = row.values;
        QStringList changed;
        if (!row.original.isEmpty()) {
            for (auto it = row.values.cbegin(); it != row.values.cend(); ++it) {
                if (row.original.value(it.key()) != it.value())
                    changed << it.key();
            }
        }
        const QString with = goesWith(row);
        item[u"origin"_s] = row.origin;
        item[u"changed"_s] = changed;
        item[u"goesWith"_s] = with;
        item[u"state"_s] = row.original.isEmpty() && with.isEmpty() ? u"new"_s
            : row.removed || !with.isEmpty()                        ? u"removed"_s
            : !changed.isEmpty()                                    ? u"edited"_s
                                                                    : QString();
        out << item;
    }
    return out;
}

QString TableStructure::goesWith(const ItemRow &row) const
{
    const QStringList columns = row.values.value(u"columns"_s).toStringList();
    for (const EditRow &column : m_rows) {
        if (column.removed && columns.contains(column.column.name))
            return column.column.name;
    }
    return {};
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

// Editing ---------------------------------------------------------------------------------

const IDialect *TableStructure::dialect() const
{
    const Session *s = session();
    return s && s->driver() ? &s->driver()->dialect() : nullptr;
}

QString TableStructure::lockReason() const
{
    const std::optional<TableDef> &def = m_def;
    if (!def)
        return tr("The structure is not loaded.");
    if (def->kind != u"table"_s)
        return tr("Only tables can be edited here; change a view's definition in a query tab.");
    const Session *s = session();
    if (!s || s->state() != Session::State::Connected)
        return tr("Not connected.");
    if (s->info().options.readOnly)
        return tr("The session is read-only.");
    const IDialect *dia = dialect();
    if (!dia || !dia->tableEditFeatures().columns)
        return tr("Editing the structure is not available for this engine yet.");
    return {};
}

bool TableStructure::canReorder() const
{
    const IDialect *dia = dialect();
    return dia && dia->tableEditFeatures().reorder;
}

QVariantMap TableStructure::editFeatures() const
{
    const IDialect *dia = dialect();
    const TableEditFeatures f = dia ? dia->tableEditFeatures() : TableEditFeatures{};
    return {{u"columns"_s, f.columns}, {u"reorder"_s, f.reorder},
            {u"keys"_s, f.keys},       {u"foreignKeys"_s, f.foreignKeys},
            {u"checks"_s, f.checks},   {u"comments"_s, f.comments}};
}

QString TableStructure::sectionLock(const QString &section) const
{
    if (const QString reason = lockReason(); !reason.isEmpty())
        return reason;
    const IDialect *dia = dialect();
    const TableEditFeatures f = dia ? dia->tableEditFeatures() : TableEditFeatures{};
    const bool can = section == u"indexes"_s ? f.keys
        : section == u"foreignKeys"_s        ? f.foreignKeys
        : section == u"checks"_s             ? f.checks
                                             : f.columns;
    return can ? QString() : tr("This engine can't edit these here yet.");
}

QList<TableStructure::ItemRow> *TableStructure::itemRows(const QString &section)
{
    return section == u"indexes"_s    ? &m_keys
        : section == u"foreignKeys"_s ? &m_foreignKeys
        : section == u"checks"_s      ? &m_checks
                                      : nullptr;
}

const QList<TableStructure::ItemRow> *TableStructure::itemRows(const QString &section) const
{
    return const_cast<TableStructure *>(this)->itemRows(section);
}

namespace {

// "a, lower(b, c), 'x,y'" → ["a", "lower(b, c)", "'x,y'"]: commas inside parentheses and
// quotes don't split.
QStringList splitList(const QString &text)
{
    QStringList out;
    QString current;
    int depth = 0;
    QChar quote;
    for (const QChar ch : text) {
        if (!quote.isNull()) {
            if (ch == quote)
                quote = QChar();
        } else if (ch == u'\'' || ch == u'"' || ch == u'`') {
            quote = ch;
        } else if (ch == u'(') {
            ++depth;
        } else if (ch == u')') {
            depth = qMax(0, depth - 1);
        } else if (ch == u',' && depth == 0) {
            out << current.trimmed();
            current.clear();
            continue;
        }
        current += ch;
    }
    if (!current.trimmed().isEmpty() || !out.isEmpty())
        out << current.trimmed();
    out.removeAll(QString());
    return out;
}

QStringList listValue(const QVariant &value)
{
    if (value.typeId() == QMetaType::QStringList || value.typeId() == QMetaType::QVariantList)
        return value.toStringList();
    return splitList(value.toString());
}

} // namespace

bool TableStructure::setItemValue(const QString &section, int row, const QString &field,
                                  const QVariant &value)
{
    QList<ItemRow> *rows = itemRows(section);
    if (!rows || row < 0 || row >= rows->size() || !sectionLock(section).isEmpty())
        return false;
    ItemRow &item = (*rows)[row];
    if (item.removed || item.values.value(u"locked"_s).toBool())
        return false;
    const QString kind = item.values.value(u"kind"_s).toString();
    static const QStringList keyFields{u"name"_s, u"columns"_s, u"unique"_s, u"method"_s,
                                       u"predicate"_s};
    static const QStringList fkFields{u"name"_s,       u"columns"_s,  u"reference"_s,
                                      u"refColumns"_s, u"onUpdate"_s, u"onDelete"_s};
    static const QStringList checkFields{u"name"_s, u"expression"_s};
    const QStringList &fields = section == u"indexes"_s ? keyFields
        : section == u"foreignKeys"_s                   ? fkFields
                                                        : checkFields;
    if (!fields.contains(field))
        return false;
    // Only plain indexes take unique / method / WHERE; MySQL's primary key is always PRIMARY.
    if ((field == u"unique"_s || field == u"method"_s || field == u"predicate"_s)
        && kind != u"index"_s)
        return false;
    if (field == u"name"_s && kind == u"primary"_s && driverId() == u"mysql"_s)
        return false;
    if (field == u"columns"_s || field == u"refColumns"_s) {
        item.values[field] = listValue(value);
    } else if (field == u"unique"_s) {
        item.values[field] = value.toBool();
    } else if (field == u"reference"_s) {
        // "schema.table" or "table" (in this table's schema).
        const QStringList parts = value.toString().trimmed().split(u'.');
        const bool qualified = parts.size() >= 2;
        item.values[u"refSchema"_s]
            = qualified ? parts.first().trimmed() : (m_def ? m_def->schema : QString());
        item.values[u"refTable"_s]
            = qualified ? parts.mid(1).join(u'.').trimmed() : parts.value(0).trimmed();
    } else if (field == u"onUpdate"_s || field == u"onDelete"_s) {
        item.values[field] = value.toString().trimmed().toUpper();
    } else if (field == u"expression"_s) {
        item.values[field] = value.toString();
    } else {
        item.values[field] = value.toString().trimmed();
    }
    editsUpdated();
    return true;
}

QString TableStructure::newItemName(const QString &suffix) const
{
    QSet<QString> names;
    for (const QList<ItemRow> *rows : {&m_keys, &m_foreignKeys, &m_checks}) {
        for (const ItemRow &row : *rows)
            names.insert(row.values.value(u"name"_s).toString().toLower());
    }
    const QString base = m_name.isEmpty() ? u"table"_s : m_name;
    for (int i = 1;; ++i) {
        const QString name = u"%1_%2%3"_s.arg(base, suffix).arg(i);
        if (!names.contains(name.toLower()))
            return name;
    }
}

int TableStructure::addItem(const QString &section, const QString &kind)
{
    QList<ItemRow> *rows = itemRows(section);
    const std::optional<TableDef> &def = m_def;
    if (!rows || !def || !sectionLock(section).isEmpty())
        return -1;
    const QString schema = def->schema;
    ItemRow row;
    if (section == u"indexes"_s) {
        const QString k = kind.isEmpty() ? u"index"_s : kind;
        if (k != u"primary"_s && k != u"unique"_s && k != u"index"_s)
            return -1;
        QString name;
        if (k == u"primary"_s) {
            // One primary key: a removed one can be replaced.
            for (const ItemRow &r : std::as_const(*rows)) {
                if (r.values.value(u"kind"_s) == u"primary"_s && !r.removed
                    && goesWith(r).isEmpty())
                    return -1;
            }
            name = driverId() == u"mysql"_s ? u"PRIMARY"_s
                                            : (m_name.isEmpty() ? u"table"_s : m_name) + u"_pkey"_s;
        } else {
            name = newItemName(k == u"unique"_s ? u"key"_s : u"idx"_s);
        }
        row.values = {{u"kind"_s, k},       {u"name"_s, name},        {u"columns"_s, QStringList()},
                      {u"unique"_s, false}, {u"method"_s, QString()}, {u"predicate"_s, QString()},
                      {u"locked"_s, false}};
        // Primary first, then unique keys, then indexes.
        qsizetype at = 0;
        if (k != u"primary"_s) {
            at = rows->size();
            if (k == u"unique"_s) {
                at = 0;
                while (at < rows->size() && rows->at(at).values.value(u"kind"_s) != u"index"_s)
                    ++at;
            }
        }
        rows->insert(at, row);
        editsUpdated();
        return static_cast<int>(at);
    }
    if (section == u"foreignKeys"_s) {
        row.values = {{u"name"_s, newItemName(u"fkey"_s)},
                      {u"columns"_s, QStringList()},
                      {u"refSchema"_s, schema},
                      {u"refTable"_s, QString()},
                      {u"refColumns"_s, QStringList()},
                      {u"onUpdate"_s, u"NO ACTION"_s},
                      {u"onDelete"_s, u"NO ACTION"_s}};
    } else {
        row.values = {{u"name"_s, newItemName(u"check"_s)}, {u"expression"_s, QString()}};
    }
    rows->append(row);
    editsUpdated();
    return static_cast<int>(rows->size() - 1);
}

void TableStructure::removeItem(const QString &section, int row)
{
    QList<ItemRow> *rows = itemRows(section);
    if (!rows || row < 0 || row >= rows->size())
        return;
    if (rows->at(row).original.isEmpty())
        rows->removeAt(row);
    else
        (*rows)[row].removed = !rows->at(row).removed;
    editsUpdated();
}

void TableStructure::revertItem(const QString &section, int row)
{
    QList<ItemRow> *rows = itemRows(section);
    if (!rows || row < 0 || row >= rows->size())
        return;
    if (rows->at(row).original.isEmpty()) {
        rows->removeAt(row);
    } else {
        ItemRow &item = (*rows)[row];
        item.values = item.original;
        item.removed = false;
    }
    editsUpdated();
}

void TableStructure::resetEdits()
{
    m_rows.clear();
    m_name.clear();
    m_comment.clear();
    const std::optional<TableDef> &def = m_def;
    if (def) {
        for (const ColumnDef &c : def->columns)
            m_rows.append({.column = c, .origin = c.name, .removed = false});
        m_name = def->name;
        m_comment = def->comment;
    }
    m_keys.clear();
    m_foreignKeys.clear();
    m_checks.clear();
    if (!def)
        return;
    const auto existing = [](const QVariantMap &values) {
        return ItemRow{.values = values,
                       .original = values,
                       .origin = values.value(u"name"_s).toString(),
                       .removed = false};
    };
    const auto key = [](const QString &kind, const QString &name, const QStringList &columns,
                        bool unique, const QString &method, const QString &predicate) {
        return QVariantMap{{u"kind"_s, kind},
                           {u"name"_s, name},
                           {u"columns"_s, columns},
                           {u"unique"_s, unique},
                           {u"method"_s, method},
                           {u"predicate"_s, predicate},
                           {u"locked"_s, columns.contains(u"<expression>"_s)}};
    };
    if (!def->primaryKey.isEmpty()) {
        ItemRow primary
            = existing(key(u"primary"_s, def->primaryKeyName, def->primaryKey, true, {}, {}));
        primary.origin = def->primaryKeyName.isEmpty() ? u"PRIMARY"_s : def->primaryKeyName;
        m_keys << primary;
    }
    for (const ConstraintDef &u : def->uniques)
        m_keys << existing(key(u"unique"_s, u.name, u.columns, true, {}, {}));
    for (const IndexDef &i : def->indexes) {
        if (!def->isConstraintIndex(i))
            m_keys << existing(key(u"index"_s, i.name, i.columns, i.unique, i.method, i.predicate));
    }
    for (const ForeignKeyDef &fk : def->foreignKeys) {
        m_foreignKeys << existing({{u"name"_s, fk.name},
                                   {u"columns"_s, fk.columns},
                                   {u"refSchema"_s, fk.refSchema},
                                   {u"refTable"_s, fk.refTable},
                                   {u"refColumns"_s, fk.refColumns},
                                   {u"onUpdate"_s, fk.onUpdate},
                                   {u"onDelete"_s, fk.onDelete}});
    }
    for (const ConstraintDef &c : def->checks)
        m_checks << existing({{u"name"_s, c.name}, {u"expression"_s, c.expression}});
}

TableChange TableStructure::change() const
{
    TableChange out;
    const std::optional<TableDef> &def = m_def;
    if (!def)
        return out;
    out.before = *def;
    out.after = *def;
    out.after.name = m_name;
    out.after.comment = m_comment;
    out.after.columns.clear();
    for (const EditRow &row : m_rows) {
        if (row.removed)
            continue;
        out.after.columns.append(row.column);
        out.origins.append(row.origin);
    }
    const auto kept = [this](const ItemRow &row) {
        return !row.removed && goesWith(row).isEmpty();
    };
    const auto text = [](const ItemRow &row, const QString &field) {
        return row.values.value(field).toString();
    };
    const auto list = [](const ItemRow &row, const QString &field) {
        return row.values.value(field).toStringList();
    };
    out.after.primaryKey.clear();
    out.after.primaryKeyName.clear();
    out.after.uniques.clear();
    out.after.indexes.clear();
    out.after.foreignKeys.clear();
    out.after.checks.clear();
    for (const ItemRow &row : m_keys) {
        if (!kept(row))
            continue;
        const QString kind = text(row, u"kind"_s);
        if (kind == u"primary"_s) {
            out.after.primaryKey = list(row, u"columns"_s);
            out.after.primaryKeyName = text(row, u"name"_s);
        } else if (kind == u"unique"_s) {
            out.after.uniques << ConstraintDef{
                .name = text(row, u"name"_s), .columns = list(row, u"columns"_s), .expression = {}};
            out.uniqueOrigins << row.origin;
        } else {
            out.after.indexes << IndexDef{.name = text(row, u"name"_s),
                                          .columns = list(row, u"columns"_s),
                                          .unique = row.values.value(u"unique"_s).toBool(),
                                          .primary = false,
                                          .method = text(row, u"method"_s),
                                          .predicate = text(row, u"predicate"_s),
                                          .definition = {}};
            out.indexOrigins << row.origin;
        }
    }
    for (const ItemRow &row : m_foreignKeys) {
        if (!kept(row))
            continue;
        out.after.foreignKeys << ForeignKeyDef{.name = text(row, u"name"_s),
                                               .columns = list(row, u"columns"_s),
                                               .refSchema = text(row, u"refSchema"_s),
                                               .refTable = text(row, u"refTable"_s),
                                               .refColumns = list(row, u"refColumns"_s),
                                               .onUpdate = text(row, u"onUpdate"_s),
                                               .onDelete = text(row, u"onDelete"_s)};
        out.foreignKeyOrigins << row.origin;
    }
    for (const ItemRow &row : m_checks) {
        if (!kept(row))
            continue;
        out.after.checks << ConstraintDef{
            .name = text(row, u"name"_s), .columns = {}, .expression = text(row, u"expression"_s)};
        out.checkOrigins << row.origin;
    }
    return out;
}

int TableStructure::changeCount() const
{
    const std::optional<TableDef> &def = m_def;
    if (!def)
        return 0;
    int count = 0;
    QStringList kept; // existing columns, in their new order
    for (const EditRow &row : m_rows) {
        if (row.origin.isEmpty() || row.removed) {
            ++count;
            continue;
        }
        kept << row.origin;
        const auto was = std::ranges::find(def->columns, row.origin, &ColumnDef::name);
        if (was != def->columns.end() && !(*was == row.column))
            ++count;
    }
    QStringList order;
    for (const ColumnDef &c : def->columns) {
        if (kept.contains(c.name))
            order << c.name;
    }
    if (order != kept)
        ++count;
    if (m_name != def->name)
        ++count;
    if (m_comment != def->comment)
        ++count;
    for (const QList<ItemRow> *rows : {&m_keys, &m_foreignKeys, &m_checks}) {
        for (const ItemRow &row : *rows) {
            if (row.original.isEmpty() || row.removed || row.values != row.original
                || !goesWith(row).isEmpty())
                ++count;
        }
    }
    return count;
}

void TableStructure::editsUpdated()
{
    m_plan.reset();
    const IDialect *dia = dialect();
    if (dia && m_def && changeCount() > 0 && lockReason().isEmpty())
        m_plan = dia->tableChanges(change());
    emit editsChanged();
    loadChoices(); // a foreign key may reference another table now
    emit choicesChanged(); // this table's columns
}

CatalogCache *TableStructure::cache() const
{
    Session *s = session();
    return s && s->state() == Session::State::Connected ? s->catalogFor(m_path.find(kind::Database))
                                                        : nullptr;
}

ObjectPath TableStructure::choicesPath() const
{
    ObjectPath out;
    for (const ObjectRef &part : m_path.parts) {
        out.parts << part;
        if (part.kind == kind::Schema)
            return out;
    }
    out.parts = m_path.parts.first(std::min<qsizetype>(1, m_path.parts.size()));
    return out;
}

ObjectPath TableStructure::tablesPath() const
{
    ObjectPath parent = m_path.parent();
    if (parent.isRoot() || parent.last().kind != kind::Group)
        return {};
    return parent;
}

std::optional<ObjectPath> TableStructure::tablePath(const QString &schema,
                                                    const QString &name) const
{
    ObjectPath group = tablesPath();
    if (group.isRoot() || name.isEmpty() || !m_def)
        return std::nullopt;
    const bool here = schema.isEmpty() || schema == m_def->schema;
    if (!here) {
        // Another schema of this database (PostgreSQL); MySQL's and SQLite's schemas are
        // databases, with catalogs of their own.
        const auto it = std::ranges::find_if(
            group.parts, [](const ObjectRef &part) { return part.kind == kind::Schema; });
        if (it == group.parts.end())
            return std::nullopt;
        *it = ObjectRef{.kind = kind::Schema, .name = schema, .oid = {}};
    }
    // The tree's own path when the table is listed (it may carry an oid).
    if (const CatalogCache *c = here ? cache() : nullptr) {
        if (const std::optional<QList<ObjectNode>> nodes = c->children(group)) {
            for (const ObjectNode &node : *nodes) {
                if (node.ref.kind == kind::Table && node.ref.name == name)
                    return group.child(node.ref);
            }
        }
    }
    return group.child(ObjectRef{.kind = kind::Table, .name = name, .oid = {}});
}

void TableStructure::loadChoices()
{
    CatalogCache *c = cache();
    if (!c || !m_def)
        return;
    const auto ask = [this](const ObjectPath &path) {
        if (path.isRoot() || m_choicesAsked.contains(path))
            return false;
        m_choicesAsked.insert(path);
        return true;
    };
    if (const ObjectPath path = choicesPath(); ask(path) && !c->editChoices(path))
        c->loadEditChoices(path);
    if (const ObjectPath path = tablesPath(); ask(path) && !c->children(path))
        c->loadChildren(path);
    for (const ItemRow &fk : std::as_const(m_foreignKeys)) {
        const std::optional<ObjectPath> path = tablePath(fk.values.value(u"refSchema"_s).toString(),
                                                         fk.values.value(u"refTable"_s).toString());
        if (path && *path != m_path && ask(*path) && !c->table(*path))
            c->loadTable(*path);
    }
}

QStringList TableStructure::typeChoices() const
{
    const CatalogCache *c = cache();
    const std::optional<EditChoices> choices = c ? c->editChoices(choicesPath()) : std::nullopt;
    return choices ? choices->types : QStringList{};
}

QStringList TableStructure::indexMethods() const
{
    const CatalogCache *c = cache();
    const std::optional<EditChoices> choices = c ? c->editChoices(choicesPath()) : std::nullopt;
    return choices ? choices->indexMethods : QStringList{};
}

QStringList TableStructure::tableChoices() const
{
    QStringList out;
    const CatalogCache *c = cache();
    const ObjectPath group = tablesPath();
    if (const std::optional<QList<ObjectNode>> nodes
        = c && !group.isRoot() ? c->children(group) : std::nullopt) {
        for (const ObjectNode &node : *nodes) {
            if (node.ref.kind == kind::Table)
                out << node.ref.name;
        }
    }
    if (!m_name.isEmpty() && !out.contains(m_name))
        out << m_name; // a new table references itself
    out.sort(Qt::CaseInsensitive);
    return out;
}

QVariantMap TableStructure::tableColumns() const
{
    QVariantMap out;
    if (!m_def)
        return out;
    QStringList own;
    for (const EditRow &row : m_rows) {
        if (!row.removed)
            own << row.column.name;
    }
    out.insert(m_def->schema + u'.' + m_name, own);
    const CatalogCache *c = cache();
    if (!c)
        return out;
    for (const ItemRow &fk : m_foreignKeys) {
        const QString schema = fk.values.value(u"refSchema"_s).toString();
        const QString table = fk.values.value(u"refTable"_s).toString();
        const QString key = (schema.isEmpty() ? m_def->schema : schema) + u'.' + table;
        if (out.contains(key))
            continue;
        const std::optional<ObjectPath> path = tablePath(schema, table);
        if (const std::optional<TableDef> def = path ? c->table(*path) : std::nullopt) {
            QStringList names;
            for (const ColumnDef &column : def->columns)
                names << column.name;
            out.insert(key, names);
        }
    }
    return out;
}

QStringList TableStructure::statements() const
{
    QStringList out;
    const std::optional<Result<DdlPlan>> &plan = m_plan;
    if (plan && plan->has_value()) {
        for (const DdlSetting &setting : (*plan)->settings)
            out << setting.set;
        for (const DdlStep &step : (*plan)->steps)
            out << step.sql;
    }
    return out;
}

bool TableStructure::changesSettings() const
{
    const std::optional<Result<DdlPlan>> &plan = m_plan;
    return plan && plan->has_value() && !(*plan)->settings.isEmpty();
}

QString TableStructure::previewError() const
{
    const std::optional<Result<DdlPlan>> &plan = m_plan;
    return plan && !plan->has_value() ? plan->error().message : QString();
}

QStringList TableStructure::destructive() const
{
    QStringList out;
    const std::optional<Result<DdlPlan>> &plan = m_plan;
    if (plan && plan->has_value()) {
        for (const DdlStep &step : (*plan)->steps) {
            if (step.destructive)
                out << step.note;
        }
    }
    return out;
}

bool TableStructure::isTransactional() const
{
    const std::optional<Result<DdlPlan>> &plan = m_plan;
    return plan && plan->has_value() && (*plan)->transactional;
}

void TableStructure::setTableName(const QString &name)
{
    if (name == m_name || !m_def)
        return;
    // New keys and constraints named after the table (newItemName) follow its new name.
    const QString from = (m_name.isEmpty() ? u"table"_s : m_name) + u'_';
    const QString to = (name.isEmpty() ? u"table"_s : name) + u'_';
    for (QList<ItemRow> *rows : {&m_keys, &m_foreignKeys, &m_checks}) {
        for (ItemRow &row : *rows) {
            const QString item = row.values.value(u"name"_s).toString();
            if (row.origin.isEmpty() && item.startsWith(from))
                row.values.insert(u"name"_s, QString(to + item.mid(from.size())));
        }
    }
    m_name = name;
    editsUpdated();
}

void TableStructure::setTableComment(const QString &comment)
{
    if (comment == m_comment || !m_def)
        return;
    m_comment = comment;
    editsUpdated();
}

bool TableStructure::setColumnValue(int row, const QString &field, const QVariant &value)
{
    if (row < 0 || row >= m_rows.size())
        return false;
    EditRow &edit = m_rows[row];
    ColumnDef &c = edit.column;
    const bool existing = !edit.origin.isEmpty();
    if (edit.removed)
        return false;
    // A generated column keeps its expression; only its name and comment change here.
    if (!c.generatedExpr.isEmpty() && field != u"name"_s && field != u"comment"_s)
        return false;
    if (field == u"name"_s) {
        const QString old = c.name;
        c.name = value.toString().trimmed();
        renameReferences(old, c.name);
    } else if (field == u"type"_s)
        c.type = value.toString().trimmed();
    else if (field == u"nullable"_s)
        c.nullable = value.toBool();
    else if (field == u"defaultExpr"_s)
        c.defaultExpr = value.toString().trimmed();
    else if (field == u"comment"_s)
        c.comment = value.toString();
    else if (field == u"autoIncrement"_s && !existing)
        c.autoIncrement = value.toBool();
    else
        return false;
    editsUpdated();
    return true;
}

int TableStructure::addColumn(int afterRow)
{
    if (!m_def)
        return -1;
    QSet<QString> names;
    for (const EditRow &row : std::as_const(m_rows))
        names.insert(row.column.name.toLower());
    QString name;
    do {
        name = u"column_%1"_s.arg(++m_newColumns);
    } while (names.contains(name));
    ColumnDef c;
    c.name = name;
    c.type = driverId() == u"mysql"_s ? u"varchar(255)"_s : u"text"_s;
    c.nullable = true;
    qsizetype at = m_rows.size();
    if (canReorder() && afterRow >= 0 && afterRow < m_rows.size())
        at = afterRow + 1;
    m_rows.insert(at, {.column = c, .origin = {}, .removed = false});
    editsUpdated();
    return static_cast<int>(at);
}

// Keys and foreign keys follow a column's new name, as loaded too: the server renames the
// column in them (they don't count as edited for it).
void TableStructure::renameReferences(const QString &from, const QString &to)
{
    if (from == to)
        return;
    const auto renamed = [&](QStringList columns) {
        for (QString &c : columns) {
            if (c == from)
                c = to;
        }
        return columns;
    };
    for (QList<ItemRow> *rows : {&m_keys, &m_foreignKeys}) {
        for (ItemRow &item : *rows) {
            item.values[u"columns"_s] = renamed(item.values.value(u"columns"_s).toStringList());
            if (!item.original.isEmpty())
                item.original[u"columns"_s]
                    = renamed(item.original.value(u"columns"_s).toStringList());
        }
    }
}

void TableStructure::removeColumn(int row)
{
    if (row < 0 || row >= m_rows.size())
        return;
    if (m_rows.at(row).origin.isEmpty())
        m_rows.removeAt(row);
    else
        m_rows[row].removed = !m_rows.at(row).removed;
    editsUpdated();
}

void TableStructure::revertColumn(int row)
{
    const std::optional<TableDef> &def = m_def;
    if (row < 0 || row >= m_rows.size() || !def)
        return;
    EditRow &edit = m_rows[row];
    if (edit.origin.isEmpty()) {
        m_rows.removeAt(row);
    } else {
        const auto was = std::ranges::find(def->columns, edit.origin, &ColumnDef::name);
        if (was != def->columns.end()) {
            renameReferences(edit.column.name, was->name);
            edit.column = *was;
        }
        edit.removed = false;
    }
    editsUpdated();
}

// Engines that can't reorder keep existing columns where they are: only new ones (at the end)
// move, among themselves.
bool TableStructure::canMove(int row, int delta) const
{
    const qsizetype to = qsizetype{row} + delta;
    if (row < 0 || row >= m_rows.size() || to < 0 || to >= m_rows.size() || delta == 0)
        return false;
    if (canReorder())
        return true;
    return m_rows.at(row).origin.isEmpty() && m_rows.at(to).origin.isEmpty();
}

bool TableStructure::moveColumn(int row, int delta)
{
    if (!canMove(row, delta))
        return false;
    m_rows.move(row, row + delta);
    editsUpdated();
    return true;
}

void TableStructure::discard()
{
    resetEdits();
    m_applyError.clear();
    emit applyStateChanged();
    editsUpdated();
}

// On the database's shared connection (decision 212). A transactional plan (PostgreSQL, SQLite)
// runs between BEGIN and COMMIT, rolled back on the first error; otherwise each step commits
// itself (MySQL's single ALTER is atomic). Never inside a transaction left open on that
// connection: DDL would commit it (MySQL) or stay uncommitted with it (PostgreSQL). The plan's
// settings (SQLite's foreign_keys, decision 215) are read, set before BEGIN and restored after,
// whatever happened; a step that must return no rows fails the change when it returns one.
void TableStructure::apply()
{
    Session *s = session();
    ConnectionWorker *worker = s ? s->workerFor(m_path.find(kind::Database)) : nullptr;
    const std::optional<TableDef> &def = m_def;
    const std::optional<Result<DdlPlan>> &planned = m_plan;
    if (m_applying || !worker || !s->driver() || !def || !planned || !planned->has_value()
        || (*planned)->steps.isEmpty() || !lockReason().isEmpty())
        return;
    const DdlPlan plan = **planned;
    const QString begin = s->driver()->dialect().beginTransactionSql();
    const ExecOptions options = s->defaultExecOptions();
    ObjectPath newPath = m_path;
    if (m_name != def->name && !newPath.isRoot()) {
        newPath.parts.last().name = m_name;
        newPath.parts.last().oid.clear(); // a new table's tab key (decision 216)
    }
    m_applying = true;
    m_applyError.clear();
    emit applyStateChanged();

    QPointer<TableStructure> self(this);
    worker->runTask([self, worker, plan, begin, options, newPath](IConnection *c) {
        QString error;
        // Runs `sql`; `firstValue` gets the first row's first value, `hasRows` whether there was
        // one.
        const auto exec = [&](const QString &sql, StatementOrigin origin,
                              QString *firstValue = nullptr, bool *hasRows = nullptr) -> bool {
            Result<std::unique_ptr<IResultCursor>> r
                = c->execute({.sql = sql, .params = {}, .origin = origin}, options);
            if (!r) {
                error = r.error().message;
                return false;
            }
            if (firstValue || hasRows) {
                Result<RowBatch> batch = (*r)->fetch(1);
                if (!batch) {
                    error = batch.error().message;
                    (*r)->close();
                    return false;
                }
                const bool any = batch->rowCount() > 0 && batch->columnCount > 0;
                if (hasRows)
                    *hasRows = any;
                if (firstValue && any) {
                    const Value &v = batch->at(0, 0);
                    *firstValue
                        = v.kind() == ValueKind::Int ? QString::number(v.toInt()) : v.toText();
                }
            }
            (*r)->close();
            return true;
        };
        if (!c) {
            error = tr("Not connected");
        } else if (c->txState() != TxState::Idle) {
            error = tr("A transaction is open on this database's connection (the data tab): "
                       "commit or roll it back first.");
        } else {
            QStringList restores;
            bool ok = true;
            for (const DdlSetting &setting : plan.settings) {
                QString value;
                ok = exec(setting.read, StatementOrigin::Internal, &value);
                if (ok && value.isEmpty()) {
                    error = tr("“%1” returned nothing.").arg(setting.read);
                    ok = false;
                }
                if (!ok || !exec(setting.set, StatementOrigin::User)) {
                    ok = false;
                    break;
                }
                restores.prepend(setting.restore.arg(value));
            }
            if (ok && (!plan.transactional || exec(begin, StatementOrigin::Internal))) {
                for (const DdlStep &step : plan.steps) {
                    bool rows = false;
                    ok = exec(step.sql, StatementOrigin::User, nullptr,
                              step.failIfRows ? &rows : nullptr);
                    if (ok && rows) {
                        error = step.note;
                        ok = false;
                    }
                    if (!ok)
                        break;
                }
                if (plan.transactional) {
                    if (ok) {
                        ok = exec(u"COMMIT"_s, StatementOrigin::Internal);
                    } else {
                        const QString failed = error;
                        exec(u"ROLLBACK"_s, StatementOrigin::Internal);
                        error = failed;
                    }
                }
            }
            const QString failed = error;
            for (const QString &restore : restores)
                exec(restore, StatementOrigin::Internal);
            error = failed;
        }
        QMetaObject::invokeMethod(
            worker,
            [self, error, newPath] {
                if (self)
                    self->applyFinished(error, newPath);
            },
            Qt::QueuedConnection);
    });
}

void TableStructure::applyFinished(const QString &error, const ObjectPath &newPath)
{
    m_applying = false;
    if (!error.isEmpty()) {
        m_applyError = error;
        emit applyStateChanged();
        return;
    }
    m_applyError.clear();
    emit applyStateChanged();
    const ObjectPath parent = m_path.parent();
    const bool created = isCreating();
    if (newPath != m_path) {
        m_path = newPath;
        emit targetChanged();
    }
    if (created)
        watch(); // from now on it is a table like any other
    // What was applied stands until the reload brings the server's own definition.
    m_def = change().after;
    resetEdits();
    editsUpdated();
    // The parent covers both names: the tree lists the table again, and this tab reloads.
    Session *s = session();
    CatalogCache *cache = s ? s->catalogFor(m_path.find(kind::Database)) : nullptr;
    if (cache && !parent.isRoot())
        cache->invalidate(parent);
    else
        start();
    emit applied(m_path.toVariant());
}

} // namespace owl::app
