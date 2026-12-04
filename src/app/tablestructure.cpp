// SPDX-License-Identifier: GPL-3.0-or-later
#include "tablestructure.h"

#include "appcontext.h"
#include "owl/core/catalogcache.h"
#include "owl/core/connectionworker.h"
#include "owl/core/driver.h"
#include "session.h"
#include "sessionmanager.h"

#include <QPointer>
#include <QSet>

#include <algorithm>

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
    QSet<QString> referencing;
    for (const ForeignKeyDef &fk : def->foreignKeys) {
        for (const QString &c : fk.columns)
            referencing.insert(c);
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
        const QString key = was ? was->name : QString();
        out << QVariantMap{{u"name"_s, c.name},
                           {u"type"_s, c.type},
                           {u"nullable"_s, c.nullable},
                           {u"defaultExpr"_s, c.defaultExpr},
                           {u"autoIncrement"_s, c.autoIncrement},
                           {u"generatedExpr"_s, c.generatedExpr},
                           {u"collation"_s, c.collation},
                           {u"comment"_s, c.comment},
                           {u"enumValues"_s, c.enumValues},
                           {u"primaryKey"_s,
                            key.isEmpty() ? 0 : static_cast<int>(def->primaryKey.indexOf(key)) + 1},
                           {u"foreignKey"_s, !key.isEmpty() && referencing.contains(key)},
                           {u"origin"_s, row.origin},
                           {u"state"_s, state},
                           {u"changed"_s, changed}};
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
    return count;
}

void TableStructure::editsUpdated()
{
    m_plan.reset();
    const IDialect *dia = dialect();
    if (dia && m_def && changeCount() > 0 && lockReason().isEmpty())
        m_plan = dia->tableChanges(change());
    emit editsChanged();
}

QStringList TableStructure::statements() const
{
    QStringList out;
    const std::optional<Result<DdlPlan>> &plan = m_plan;
    if (plan && plan->has_value()) {
        for (const DdlStep &step : (*plan)->steps)
            out << step.sql;
    }
    return out;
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
    if (field == u"name"_s)
        c.name = value.toString().trimmed();
    else if (field == u"type"_s)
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
        if (was != def->columns.end())
            edit.column = *was;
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

// On the database's shared connection (decision 212). A transactional plan (PostgreSQL) runs
// between BEGIN and COMMIT, rolled back on the first error; otherwise each step commits itself
// (MySQL's single ALTER is atomic). Never inside a transaction left open on that connection: DDL
// would commit it (MySQL) or stay uncommitted with it (PostgreSQL).
void TableStructure::apply()
{
    Session *s = session();
    ConnectionWorker *worker = s ? s->workerFor(m_path.find(kind::Database)) : nullptr;
    const std::optional<TableDef> &def = m_def;
    const QStringList steps = statements();
    if (m_applying || !worker || !s->driver() || !def || steps.isEmpty() || !lockReason().isEmpty())
        return;
    const bool transactional = isTransactional();
    const QString begin = s->driver()->dialect().beginTransactionSql();
    const ExecOptions options = s->defaultExecOptions();
    ObjectPath newPath = m_path;
    if (m_name != def->name && !newPath.isRoot())
        newPath.parts.last().name = m_name;
    m_applying = true;
    m_applyError.clear();
    emit applyStateChanged();

    QPointer<TableStructure> self(this);
    worker->runTask([self, worker, steps, transactional, begin, options, newPath](IConnection *c) {
        QString error;
        const auto exec = [&](const QString &sql, StatementOrigin origin) -> bool {
            Result<std::unique_ptr<IResultCursor>> r
                = c->execute({.sql = sql, .params = {}, .origin = origin}, options);
            if (!r) {
                error = r.error().message;
                return false;
            }
            (*r)->close();
            return true;
        };
        if (!c) {
            error = tr("Not connected");
        } else if (c->txState() != TxState::Idle) {
            error = tr("A transaction is open on this database's connection (the data tab): "
                       "commit or roll it back first.");
        } else if (!transactional || exec(begin, StatementOrigin::Internal)) {
            bool ok = true;
            for (const QString &sql : steps) {
                ok = exec(sql, StatementOrigin::User);
                if (!ok)
                    break;
            }
            if (transactional) {
                if (ok) {
                    exec(u"COMMIT"_s, StatementOrigin::Internal);
                } else {
                    const QString failed = error;
                    exec(u"ROLLBACK"_s, StatementOrigin::Internal);
                    error = failed;
                }
            }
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
    if (newPath != m_path) {
        m_path = newPath;
        emit targetChanged();
    }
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
