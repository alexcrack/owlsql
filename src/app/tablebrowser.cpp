// SPDX-License-Identifier: GPL-3.0-or-later
#include "tablebrowser.h"

#include "appcontext.h"
#include "owl/core/catalogcache.h"
#include "owl/core/connectionworker.h"
#include "owl/core/dialect.h"
#include "resultmodel.h"
#include "session.h"
#include "sessionmanager.h"

#include <QClipboard>
#include <QGuiApplication>
#include <QSet>

#include <algorithm>
#include <array>
#include <limits>
#include <memory>

using namespace Qt::StringLiterals;

namespace owl::app {

TableBrowser::TableBrowser(QObject *parent)
    : TableBrowser(AppContext::current()->sessionManager(), parent)
{ }

TableBrowser::TableBrowser(SessionManager *sessions, QObject *parent)
    : QObject(parent)
    , m_sessions(sessions)
    , m_model(std::make_unique<ResultModel>())
{
    if (m_sessions)
        connect(m_sessions, &SessionManager::sessionStateChanged, this,
                &TableBrowser::sessionStateChanged);
}

TableBrowser::~TableBrowser()
{
    QObject::disconnect(m_catalogConnection);
    QObject::disconnect(m_catalogFailConnection);
    delete m_job; // cancels a running page
    delete m_countJob;
}

void TableBrowser::setSessionId(const QString &id)
{
    if (id == m_sessionId)
        return;
    m_sessionId = id;
    m_haveDef = false;
    m_offset = 0;
    m_total = -1;
    emit targetChanged();
    if (m_complete)
        start();
}

void TableBrowser::setPath(const QVariantList &path)
{
    const ObjectPath p = ObjectPath::fromVariant(path);
    if (p == m_path)
        return;
    m_path = p;
    m_haveDef = false;
    m_offset = 0;
    m_total = -1;
    emit targetChanged();
    if (m_complete)
        start();
}

void TableBrowser::setPageSize(int size)
{
    size = qBound(1, size, 1000000);
    if (size == m_pageSize)
        return;
    m_pageSize = size;
    m_offset = 0;
    emit pageChanged();
    if (m_complete && m_haveDef)
        fetchPage();
}

void TableBrowser::componentComplete()
{
    m_complete = true;
    start();
}

Session *TableBrowser::session() const
{
    return m_sessions && !m_sessionId.isEmpty() ? m_sessions->session(m_sessionId) : nullptr;
}

bool TableBrowser::isConnected() const
{
    const Session *s = session();
    return s && s->state() == Session::State::Connected;
}

void TableBrowser::setError(const QString &message)
{
    if (message == m_error)
        return;
    m_error = message;
    emit stateChanged();
}

void TableBrowser::setLoading(bool loading)
{
    if (loading == m_loading)
        return;
    m_loading = loading;
    emit stateChanged();
}

void TableBrowser::sessionStateChanged(const QString &sessionId)
{
    if (sessionId != m_sessionId)
        return;
    emit stateChanged(); // connected
    const Session *s = session();
    if (s && s->state() == Session::State::Connected) {
        if (!m_error.isEmpty() || (!m_loading && m_model->columnCount() == 0))
            start(); // (re)connected: show the data
    } else if (!s || s->state() == Session::State::Disconnected
               || s->state() == Session::State::Failed) {
        delete m_job;
        delete m_countJob;
        QObject::disconnect(m_catalogConnection);
        QObject::disconnect(m_catalogFailConnection);
        setLoading(false);
        setError(tr("Not connected"));
        emit stateChanged();
    }
}

void TableBrowser::start()
{
    if (m_sessionId.isEmpty() || m_path.isRoot())
        return;
    if (deferForChanges([this] { start(); }))
        return;
    delete m_job;
    delete m_countJob;
    QObject::disconnect(m_catalogConnection);
    QObject::disconnect(m_catalogFailConnection);
    Session *s = session();
    if (!s || s->state() != Session::State::Connected) {
        setLoading(false);
        setError(tr("Not connected"));
        return;
    }
    setError({});
    withTableDef();
}

void TableBrowser::reload()
{
    m_total = m_totalExact ? m_total : -1;
    m_haveDef = false; // the estimate and key may have changed
    start();
}

// The primary key orders the pages (stable paging) and the catalog knows the row estimate.
void TableBrowser::withTableDef()
{
    Session *s = session();
    const QString database = m_path.find(kind::Database);
    CatalogCache *cache = s ? s->catalogFor(database) : nullptr;
    const auto apply = [this, s](const std::optional<TableDef> &def) {
        m_haveDef = true;
        m_primaryKey = def ? def->primaryKey : QStringList();
        // The row key for editing (decision 101): the primary key, else a unique key whose
        // columns are all NOT NULL; never ctid / rowid / all columns.
        m_rowKey = m_primaryKey;
        m_editColumns.clear();
        m_foreignKeys = def ? def->foreignKeys : QList<ForeignKeyDef>();
        if (def) {
            const auto usable = [&def](const QStringList &columns) {
                return !columns.isEmpty() && std::ranges::all_of(columns, [&](const QString &c) {
                    const ColumnDef *col = def->column(c);
                    return col && !col->nullable;
                });
            };
            for (const ConstraintDef &u : def->uniques) {
                if (m_rowKey.isEmpty() && usable(u.columns))
                    m_rowKey = u.columns;
            }
            for (const IndexDef &i : def->indexes) {
                if (m_rowKey.isEmpty() && i.unique && i.predicate.isEmpty() && usable(i.columns))
                    m_rowKey = i.columns;
            }
            for (const ColumnDef &c : def->columns) {
                m_editColumns.insert(c.name,
                                     {.readOnly = !c.generatedExpr.isEmpty(),
                                      .noCopy = c.autoIncrement,
                                      .notNull = !c.nullable,
                                      .choices = c.enumValues,
                                      .multiple = c.isSet});
            }
            for (const ForeignKeyDef &fk : def->foreignKeys) {
                if (fk.columns.size() == 1 && fk.refColumns.size() == 1
                    && m_editColumns.contains(fk.columns.first()))
                    m_editColumns[fk.columns.first()].lookup = true;
            }
        }
        QString reason;
        if (!def)
            reason = tr("The table's definition could not be read, so its rows can't be edited.");
        else if (def->kind != kind::Table)
            reason = tr("Views can't be edited.");
        else if (m_rowKey.isEmpty())
            reason = tr("No primary or unique key — rows can't be identified safely.");
        else if (s && s->defaultExecOptions().readOnly)
            reason = tr("The session is read-only.");
        if (reason != m_readOnlyReason) {
            m_readOnlyReason = reason;
            emit editingChanged();
        }
        if (def && m_total < 0 && m_where.isEmpty()
            && def->options.contains(QStringLiteral("rows"))) {
            m_total = def->options.value(QStringLiteral("rows")).toLongLong();
            m_totalExact = false;
        }
    };
    if (m_haveDef || !cache) {
        if (!m_haveDef)
            apply(std::nullopt);
        fetchPage();
        return;
    }
    if (const std::optional<TableDef> def = cache->table(m_path)) {
        apply(def);
        fetchPage();
        return;
    }
    setLoading(true);
    const auto done = [this, cache, apply](const ObjectPath &path, bool ok) {
        if (path != m_path)
            return;
        QObject::disconnect(m_catalogConnection);
        QObject::disconnect(m_catalogFailConnection);
        apply(ok ? cache->table(path) : std::nullopt); // without it: unordered pages
        fetchPage();
    };
    m_catalogConnection = connect(cache, &CatalogCache::loaded, this,
                                  [done](CatalogCache::What what, const ObjectPath &path) {
                                      if (what == CatalogCache::What::Table)
                                          done(path, true);
                                  });
    m_catalogFailConnection
        = connect(cache, &CatalogCache::loadFailed, this,
                  [done](CatalogCache::What what, const ObjectPath &path, const DbError &) {
                      if (what == CatalogCache::What::Table)
                          done(path, false);
                  });
    cache->loadTable(m_path);
}

void TableBrowser::fetchPage()
{
    Session *s = session();
    ConnectionWorker *worker = s ? s->workerFor(m_path.find(kind::Database)) : nullptr;
    if (!worker) {
        setLoading(false);
        setError(tr("Not connected"));
        return;
    }
    if (deferForChanges([this] { fetchPage(); }))
        return;
    delete m_job;
    m_shown = {.offset = m_offset, .where = m_where, .sort = m_sort, .pageSize = m_pageSize};

    BrowseRequest request;
    request.object = m_path;
    request.where = m_where;
    request.orderBy = m_sort;
    // The key breaks ties, so rows never move between pages.
    for (const QString &column : std::as_const(m_primaryKey)) {
        if (std::ranges::none_of(m_sort, [&](const SortKey &k) { return k.column == column; }))
            request.orderBy.append({.column = column, .descending = false});
    }
    request.limit = m_pageSize + 1; // one more tells whether a next page exists
    request.offset = m_offset;
    m_sql = s->driver()->dialect().browseQuery(request);

    ExecOptions options = s->defaultExecOptions();
    options.fetchChunk = m_pageSize + 2; // the whole page in one go, never paused
    QueryJob *job
        = worker->execute({.sql = m_sql, .params = {}, .origin = StatementOrigin::Browse}, options);
    m_job = job;
    setError({});
    setLoading(true);

    const qint64 offset = m_offset;
    connect(job, &QueryJob::columnsReady, this,
            [this, offset](const QList<ColumnInfo> &columns, int resultIndex) {
                if (resultIndex == 0) {
                    m_model->reset(columns, m_primaryKey, offset + 1);
                    setupEditing();
                }
            });
    connect(job, &QueryJob::rowsReady, this,
            [this](const RowBatch &batch) { m_model->append(batch); });
    connect(job, &QueryJob::finished, this, [this, job, offset] {
        const int rows = m_model->rowCount();
        m_hasMore = rows > m_pageSize;
        m_model->truncateRows(m_pageSize);
        const qint64 seen = offset + m_model->rowCount();
        if (!m_hasMore) {
            m_total = seen; // the last page tells the exact count
            m_totalExact = true;
        } else if (m_total >= 0 && m_total <= seen) {
            m_total = -1; // the estimate was too low
            m_totalExact = false;
        }
        m_elapsedMs = job->elapsedMs();
        setLoading(false);
        emit pageChanged();
        emit stateChanged();
        job->deleteLater();
    });
    connect(job, &QueryJob::failed, this, [this, job](const DbError &error) {
        m_elapsedMs = job->elapsedMs();
        setLoading(false);
        setError(error.message);
        job->deleteLater();
    });
    connect(job, &QueryJob::stateChanged, this, [this, job] {
        if (job->state() == QueryJob::State::Cancelled) {
            setLoading(false);
            setError(tr("Cancelled"));
            job->deleteLater();
        }
    });
    emit stateChanged();
}

void TableBrowser::nextPage()
{
    if (!m_hasMore || m_loading)
        return;
    m_offset += m_pageSize;
    emit pageChanged();
    fetchPage();
}

void TableBrowser::previousPage()
{
    if (m_offset == 0 || m_loading)
        return;
    m_offset = qMax<qint64>(0, m_offset - m_pageSize);
    emit pageChanged();
    fetchPage();
}

void TableBrowser::firstPage()
{
    if (m_offset == 0 || m_loading)
        return;
    m_offset = 0;
    emit pageChanged();
    fetchPage();
}

void TableBrowser::lastPage()
{
    if (!m_totalExact || m_total <= 0 || m_loading)
        return;
    const qint64 last = ((m_total - 1) / m_pageSize) * m_pageSize;
    if (last == m_offset)
        return;
    m_offset = last;
    emit pageChanged();
    fetchPage();
}

void TableBrowser::countRows()
{
    Session *s = session();
    ConnectionWorker *worker = s ? s->workerFor(m_path.find(kind::Database)) : nullptr;
    if (!worker || m_countJob)
        return;
    BrowseRequest request;
    request.object = m_path;
    request.where = m_where;
    const QString sql = s->driver()->dialect().countQuery(request);
    QueryJob *job = worker->execute({.sql = sql, .params = {}, .origin = StatementOrigin::Browse},
                                    s->defaultExecOptions());
    m_countJob = job;
    auto count = std::make_shared<qint64>(-1);
    connect(job, &QueryJob::rowsReady, this, [count](const RowBatch &batch) {
        if (batch.rowCount() > 0 && *count < 0) {
            const Value &v = batch.at(0, 0);
            *count = v.kind() == ValueKind::UInt ? static_cast<qint64>(v.toUInt())
                : v.kind() == ValueKind::Int     ? v.toInt()
                                                 : plainText(v).toLongLong();
        }
    });
    connect(job, &QueryJob::finished, this, [this, job, count] {
        if (*count >= 0) {
            m_total = *count;
            m_totalExact = true;
            emit pageChanged();
        }
        job->deleteLater();
        emit stateChanged();
    });
    connect(job, &QueryJob::failed, this, [this, job](const DbError &error) {
        setError(error.message);
        job->deleteLater();
        emit stateChanged();
    });
    emit stateChanged();
}

void TableBrowser::cancel()
{
    if (m_job)
        m_job->cancel();
    if (m_countJob)
        m_countJob->cancel();
}

const IDialect *TableBrowser::dialect() const
{
    const Session *s = session();
    return s && s->driver() ? &s->driver()->dialect() : nullptr;
}

void TableBrowser::setupEditing()
{
    if (!m_readOnlyReason.isEmpty() || m_rowKey.isEmpty())
        return;
    const QList<ColumnInfo> &columns = m_model->columnInfos();
    const auto indexOf = [&columns](const QString &name) {
        for (int i = 0; i < columns.size(); ++i) {
            if (columns.at(i).name == name)
                return i;
        }
        return -1;
    };
    QList<int> key;
    for (const QString &name : std::as_const(m_rowKey)) {
        const int i = indexOf(name);
        if (i < 0)
            return; // SELECT * always has it; a renamed column would not
        key << i;
    }
    QHash<int, ResultModel::EditColumn> edit;
    for (auto it = m_editColumns.cbegin(); it != m_editColumns.cend(); ++it) {
        if (const int i = indexOf(it.key()); i >= 0)
            edit.insert(i, it.value());
    }
    for (const int i : std::as_const(key))
        edit[i].noCopy = true;
    m_model->setEditing(key, edit);
}

QStringList TableBrowser::foreignKeyColumns() const
{
    QStringList out;
    for (const ForeignKeyDef &fk : m_foreignKeys) {
        for (const QString &c : fk.columns) {
            if (!out.contains(c))
                out << c;
        }
    }
    return out;
}

const ForeignKeyDef *TableBrowser::foreignKeyOf(const QString &column) const
{
    // A column in several keys: the first one, as the catalog lists them.
    const auto it = std::ranges::find_if(
        m_foreignKeys, [&column](const ForeignKeyDef &fk) { return fk.columns.contains(column); });
    return it != m_foreignKeys.cend() ? &*it : nullptr;
}

// The parent table's path: this table's, with the referenced schema (PostgreSQL) or database
// (MySQL) and table. SQLite keys name no schema: the same one.
ObjectPath TableBrowser::targetOf(const ForeignKeyDef &fk) const
{
    ObjectPath target = m_path;
    const QLatin1StringView level
        = m_path.find(kind::Schema).isEmpty() ? kind::Database : kind::Schema;
    for (ObjectRef &part : target.parts) {
        if (!fk.refSchema.isEmpty() && part.kind == level && part.name != fk.refSchema) {
            part.name = fk.refSchema;
            part.oid.clear(); // another object: resolvePath() finds its own
        }
    }
    if (!target.isRoot()) {
        target.parts.last().name = fk.refTable;
        target.parts.last().kind = kind::Table;
        target.parts.last().oid.clear();
    }
    return target;
}

void TableBrowser::resolvePath(ObjectPath path, const std::function<void(const ObjectPath &)> &done)
{
    // The first part an engine identifies by oid (PostgreSQL) that has none yet.
    qsizetype level = -1;
    for (qsizetype i = 0; i < path.depth() && i < m_path.depth(); ++i) {
        if (!m_path.parts.at(i).oid.isEmpty() && path.parts.at(i).oid.isEmpty()) {
            level = i;
            break;
        }
    }
    Session *s = session();
    CatalogCache *cache = s ? s->catalogFor(path.find(kind::Database)) : nullptr;
    if (level < 0 || !cache) {
        done(path);
        return;
    }
    const ObjectPath parent{path.parts.first(level)};
    if (const std::optional<QList<ObjectNode>> children = cache->children(parent)) {
        const ObjectRef wanted = path.parts.at(level);
        const auto it = std::ranges::find_if(*children, [&wanted](const ObjectNode &n) {
            return n.ref.kind == wanted.kind && n.ref.name == wanted.name;
        });
        if (it == children->cend() || it->ref.oid.isEmpty()) {
            done(path); // not there: the names are all there is
            return;
        }
        path.parts[level] = it->ref;
        resolvePath(path, done);
        return;
    }
    // Listed first, then resolved from the list.
    auto connections = std::make_shared<std::array<QMetaObject::Connection, 2>>();
    QPointer<TableBrowser> self(this);
    const auto next = [self, connections, path, parent, done](const ObjectPath &listed, bool ok) {
        if (listed != parent)
            return;
        QObject::disconnect(connections->at(0));
        QObject::disconnect(connections->at(1));
        if (!self)
            return;
        if (ok)
            self->resolvePath(path, done);
        else
            done(path);
    };
    connections->at(0) = connect(cache, &CatalogCache::loaded, this,
                                 [next](CatalogCache::What what, const ObjectPath &listed) {
                                     if (what == CatalogCache::What::Children)
                                         next(listed, true);
                                 });
    connections->at(1)
        = connect(cache, &CatalogCache::loadFailed, this,
                  [next](CatalogCache::What what, const ObjectPath &listed, const DbError &) {
                      if (what == CatalogCache::What::Children)
                          next(listed, false);
                  });
    cache->loadChildren(parent);
}

bool TableBrowser::followReference(int row, int column)
{
    const QVariantMap ref = referenceOf(row, column);
    if (ref.isEmpty())
        return false;
    QPointer<TableBrowser> self(this);
    resolvePath(ObjectPath::fromVariant(ref.value(u"path"_s)), [self, ref](const ObjectPath &path) {
        if (self)
            emit self->referenceResolved(path.toVariant(), ref.value(u"title"_s).toString(),
                                         ref.value(u"filter"_s).toString());
    });
    return true;
}

QVariantMap TableBrowser::referenceOf(int row, int column) const
{
    const IDialect *dia = dialect();
    const ForeignKeyDef *fk = foreignKeyOf(m_model->columnName(column));
    if (!dia || !fk || row < 0 || row >= m_model->rowCount())
        return {};
    QStringList where;
    for (qsizetype i = 0; i < fk->columns.size() && i < fk->refColumns.size(); ++i) {
        const Value v = m_model->valueOf(row, fk->columns.at(i));
        if (v.isNull() || v.isTruncated())
            return {};
        where << dia->quoteIdentifier(fk->refColumns.at(i)) + u" = "_s + dia->quoteLiteral(v);
    }
    return {{u"path"_s, targetOf(*fk).toVariant()},
            {u"title"_s, fk->refTable},
            {u"filter"_s, where.join(u" AND "_s)}};
}

QString TableBrowser::displayColumnOf(const TableDef &table, const QStringList &key)
{
    const auto isText = [&key](const ColumnDef &c) {
        return c.kind == ValueKind::Text && !key.contains(c.name);
    };
    // A text column unique on its own names the row.
    for (const ColumnDef &c : table.columns) {
        if (!isText(c))
            continue;
        const auto alone = [&c](const QStringList &columns) {
            return columns.size() == 1 && columns.first() == c.name;
        };
        if (std::ranges::any_of(table.uniques,
                                [&](const ConstraintDef &u) { return alone(u.columns); })
            || std::ranges::any_of(table.indexes, [&](const IndexDef &i) {
                   return i.unique && i.predicate.isEmpty() && alone(i.columns);
               }))
            return c.name;
    }
    static const QStringList names{u"name"_s,     u"title"_s, u"label"_s,      u"full_name"_s,
                                   u"username"_s, u"login"_s, u"email"_s,      u"code"_s,
                                   u"slug"_s,     u"sku"_s,   u"description"_s};
    for (const QString &n : names) {
        for (const ColumnDef &c : table.columns) {
            if (isText(c) && c.name.compare(n, Qt::CaseInsensitive) == 0)
                return c.name;
        }
    }
    for (const ColumnDef &c : table.columns) {
        if (isText(c))
            return c.name;
    }
    return {};
}

bool TableBrowser::lookup(int column, const QString &search, int offset)
{
    Session *s = session();
    const ForeignKeyDef *fk = foreignKeyOf(m_model->columnName(column));
    if (!s || !dialect() || !fk || fk->columns.size() != 1 || fk->refColumns.size() != 1
        || !s->workerFor(targetOf(*fk).find(kind::Database)))
        return false;
    QPointer<TableBrowser> self(this);
    const QString keyName = fk->refColumns.first();
    resolvePath(targetOf(*fk), [self, keyName, column, search, offset](const ObjectPath &target) {
        if (self)
            self->runLookup(target, keyName, column, search, offset);
    });
    return true;
}

void TableBrowser::runLookup(const ObjectPath &target, const QString &keyName, int column,
                             const QString &search, int offset)
{
    Session *s = session();
    const IDialect *dia = dialect();
    ConnectionWorker *worker = s ? s->workerFor(target.find(kind::Database)) : nullptr;
    CatalogCache *cache = s ? s->catalogFor(target.find(kind::Database)) : nullptr;
    if (!worker || !dia) {
        emit lookupFailed(column, tr("Not connected"));
        return;
    }
    // The parent's definition picks the display column; fetched once, then asked again.
    std::optional<TableDef> def = cache ? cache->table(target) : std::nullopt;
    if (!def && cache && !m_lookupConnection && target != m_lookupWithoutDef) {
        QPointer<TableBrowser> self(this);
        // Loaded or not, ask again: without the definition the picker shows keys only.
        const auto again
            = [self, target, keyName, column, search, offset](const ObjectPath &path, bool ok) {
                  if (!self || path != target)
                      return;
                  QObject::disconnect(self->m_lookupConnection);
                  QObject::disconnect(self->m_lookupFailConnection);
                  self->m_lookupConnection = {};
                  if (!ok)
                      self->m_lookupWithoutDef = target;
                  self->runLookup(target, keyName, column, search, offset);
              };
        m_lookupConnection = connect(cache, &CatalogCache::loaded, this,
                                     [again](CatalogCache::What what, const ObjectPath &path) {
                                         if (what == CatalogCache::What::Table)
                                             again(path, true);
                                     });
        m_lookupFailConnection
            = connect(cache, &CatalogCache::loadFailed, this,
                      [again](CatalogCache::What what, const ObjectPath &path, const DbError &) {
                          if (what == CatalogCache::What::Table)
                              again(path, false);
                      });
        cache->loadTable(target);
        return;
    }
    const QString display = def ? displayColumnOf(*def, {keyName}) : QString();
    const ColumnDef *keyDef = def ? def->column(keyName) : nullptr;
    const bool numericKey = keyDef
        && (keyDef->kind == ValueKind::Int || keyDef->kind == ValueKind::UInt
            || keyDef->kind == ValueKind::Decimal || keyDef->kind == ValueKind::Double);
    const QString key = dia->quoteIdentifier(keyName);
    QStringList match;
    const QString q = search.trimmed();
    if (!q.isEmpty()) {
        // ! escapes the LIKE wildcards in what was typed: a search, not a pattern.
        QString escaped = q.toLower();
        escaped.replace(u'!', u"!!"_s).replace(u'%', u"!%"_s).replace(u'_', u"!_"_s);
        if (!display.isEmpty())
            match << u"LOWER(%1) LIKE %2 ESCAPE '!'"_s.arg(
                dia->quoteIdentifier(display),
                dia->quoteLiteral(Value::text(u'%' + escaped + u'%')));
        bool isNumber = false;
        (void)q.toLongLong(&isNumber);
        if (numericKey && isNumber)
            match << key + u" = "_s + q;
        else if (!numericKey)
            match << u"LOWER(%1) LIKE %2 ESCAPE '!'"_s.arg(
                key, dia->quoteLiteral(Value::text(escaped + u'%')));
        if (match.isEmpty())
            match << u"1 = 0"_s;
    }
    const QString sql
        = u"SELECT %1%2 FROM %3%4 ORDER BY %1 LIMIT %5 OFFSET %6"_s
              .arg(key,
                   display.isEmpty() ? QString() : QString(u", "_s + dia->quoteIdentifier(display)),
                   dia->qualifiedName(target),
                   match.isEmpty() ? QString() : QString(u" WHERE "_s + match.join(u" OR "_s)))
              .arg(LookupPageSize + 1)
              .arg(qMax(0, offset));
    const ExecOptions options = s->defaultExecOptions();
    QPointer<TableBrowser> self(this);
    worker->runTask([self, worker, sql, options, column, offset, display](IConnection *c) {
        QVariantList rows;
        QString error = tr("Not connected");
        bool ok = false;
        if (c) {
            Result<std::unique_ptr<IResultCursor>> r = c->execute(
                {.sql = sql, .params = {}, .origin = StatementOrigin::Browse}, options);
            if (!r) {
                error = r.error().message;
            } else if (Result<RowBatch> batch = (*r)->fetch(LookupPageSize + 1); !batch) {
                error = batch.error().message;
                (*r)->close();
            } else {
                for (qsizetype i = 0; i < batch->rowCount(); ++i) {
                    const Value k = batch->at(i, 0);
                    const Value l = batch->columnCount > 1 ? batch->at(i, 1) : Value::null();
                    rows << QVariantMap{{u"key"_s, k.isNull() ? QString() : plainText(k)},
                                        {u"label"_s, l.isNull() ? QString() : plainText(l)}};
                }
                ok = true;
                (*r)->close();
            }
        }
        QMetaObject::invokeMethod(
            worker,
            [self, ok, rows, error, column, offset, display]() mutable {
                if (!self)
                    return;
                if (!ok) {
                    emit self->lookupFailed(column, error);
                    return;
                }
                const bool more = rows.size() > LookupPageSize;
                if (more)
                    rows.removeLast();
                emit self->lookupLoaded(column, offset, rows, more, display);
            },
            Qt::QueuedConnection);
    });
    return;
}

bool TableBrowser::deferForChanges(std::function<void()> action)
{
    if (m_model->changeCount() == 0)
        return false;
    m_deferred = std::move(action);
    emit changesPending();
    return true;
}

void TableBrowser::runDeferred()
{
    if (auto action = std::exchange(m_deferred, {}))
        action();
}

void TableBrowser::cancelPending()
{
    if (!m_deferred)
        return;
    m_deferred = {};
    // Back to the query of the page on screen.
    m_offset = m_shown.offset;
    m_where = m_shown.where;
    m_sort = m_shown.sort;
    m_pageSize = m_shown.pageSize > 0 ? m_shown.pageSize : m_pageSize;
    emit queryChanged();
    emit pageChanged();
}

void TableBrowser::discardChanges()
{
    m_model->discardChanges();
    if (!m_applyError.isEmpty()) {
        m_applyError.clear();
        emit applyStateChanged();
    }
    runDeferred();
}

QStringList TableBrowser::changeSql() const
{
    const IDialect *dia = dialect();
    QStringList out;
    if (!dia)
        return out;
    for (const RowChange &change : m_model->changes(m_path))
        out << dia->rowChangeSql(change);
    return out;
}

void TableBrowser::apply()
{
    Session *s = session();
    ConnectionWorker *worker = s ? s->workerFor(m_path.find(kind::Database)) : nullptr;
    if (m_applying || !worker || !s->driver() || m_model->changeCount() == 0)
        return;
    const IDialect &dia = s->driver()->dialect();
    QList<int> rows;
    const QList<RowChange> changes = m_model->changes(m_path, &rows);
    QStringList statements;
    QList<bool> mustMatch; // an UPDATE / DELETE that finds no row: changed by someone else
    for (const RowChange &change : changes) {
        statements << dia.rowChangeSql(change);
        mustMatch << (change.kind != RowChange::Kind::Insert);
    }
    for (const int row : std::as_const(m_applyRows))
        m_model->setRowError(row, {});
    m_applyRows = rows;
    m_applying = true;
    m_applyError.clear();
    emit applyStateChanged();

    // The answer goes through the worker, which lives on this thread; the QPointer drops it if
    // the browser is gone by then (as CatalogCache does).
    QPointer<TableBrowser> self(this);
    const QString begin = dia.beginTransactionSql();
    const ExecOptions options = s->defaultExecOptions();
    worker->runTask([self, worker, statements, mustMatch, begin, options](IConnection *c) {
        int failed = -1;
        QString error;
        const auto run = [&](const QString &sql, StatementOrigin origin,
                             qint64 *affected) -> std::optional<DbError> {
            Result<std::unique_ptr<IResultCursor>> r
                = c->execute({.sql = sql, .params = {}, .origin = origin}, options);
            if (!r)
                return r.error();
            if (affected)
                *affected = (*r)->affectedRows();
            (*r)->close();
            return std::nullopt;
        };
        if (!c) {
            error = tr("Not connected");
        } else {
            // Inside a transaction the user opened, nothing is committed for them.
            const bool own = c->txState() == TxState::Idle;
            if (own) {
                if (const auto e = run(begin, StatementOrigin::Internal, nullptr))
                    error = e->message;
            }
            for (int i = 0; error.isEmpty() && i < statements.size(); ++i) {
                qint64 affected = -1;
                if (const auto e = run(statements.at(i), StatementOrigin::User, &affected)) {
                    failed = i;
                    error = e->message;
                } else if (mustMatch.at(i) && affected == 0) {
                    failed = i;
                    error = tr("No row matched: it was changed or deleted since it was loaded.");
                }
            }
            if (own) {
                if (!error.isEmpty())
                    run(QStringLiteral("ROLLBACK"), StatementOrigin::Internal, nullptr);
                else if (const auto e
                         = run(QStringLiteral("COMMIT"), StatementOrigin::Internal, nullptr))
                    error = e->message;
            }
        }
        QMetaObject::invokeMethod(
            worker,
            [self, failed, error] {
                if (self)
                    self->applyFinished(failed, error);
            },
            Qt::QueuedConnection);
    });
}

bool TableBrowser::loadFullValue(int row, int column)
{
    Session *s = session();
    ConnectionWorker *worker = s ? s->workerFor(m_path.find(kind::Database)) : nullptr;
    const QList<RowChange::Column> key = m_model->keyOf(row);
    const QString name = m_model->columnName(column);
    if (!worker || !s->driver() || key.isEmpty() || name.isEmpty())
        return false;
    const IDialect &dia = s->driver()->dialect();
    QStringList where;
    for (const auto &[keyColumn, value] : key) {
        const QString quoted = dia.quoteIdentifier(keyColumn);
        where << (value.isNull() ? quoted + u" IS NULL"_s
                                 : QString(quoted + u" = "_s + dia.quoteLiteral(value)));
    }
    const QString sql = u"SELECT %1 FROM %2 WHERE %3"_s.arg(
        dia.quoteIdentifier(name), dia.qualifiedName(m_path), where.join(u" AND "_s));
    ExecOptions options = s->defaultExecOptions();
    options.previewLimitBytes = std::numeric_limits<int>::max(); // the whole value
    QPointer<TableBrowser> self(this);
    worker->runTask([self, worker, sql, options, row, column, key](IConnection *c) {
        std::optional<Value> value;
        QString error = tr("Not connected");
        if (c) {
            Result<std::unique_ptr<IResultCursor>> r = c->execute(
                {.sql = sql, .params = {}, .origin = StatementOrigin::Browse}, options);
            if (!r) {
                error = r.error().message;
            } else {
                Result<RowBatch> batch = (*r)->fetch(1);
                if (!batch)
                    error = batch.error().message;
                else if (batch->rowCount() == 0)
                    error = tr("The row is gone: it was changed or deleted since it was loaded.");
                else
                    value = batch->at(0, 0);
                (*r)->close();
            }
        }
        QMetaObject::invokeMethod(
            worker,
            [self, row, column, key, value, error] {
                if (!self)
                    return;
                // The page may have changed meanwhile: only the same row takes the value.
                if (!value || self->m_model->keyOf(row) != key) {
                    emit self->fullValueFailed(row, column,
                                               value ? tr("The page changed meanwhile.") : error);
                    return;
                }
                self->m_model->setFullValue(row, column, *value);
                emit self->fullValueLoaded(row, column);
            },
            Qt::QueuedConnection);
    });
    return true;
}

void TableBrowser::applyFinished(int failedStatement, const QString &error)
{
    m_applying = false;
    if (!error.isEmpty()) {
        m_applyError = error;
        if (failedStatement >= 0 && failedStatement < m_applyRows.size())
            m_model->setRowError(m_applyRows.at(failedStatement), error);
        emit applyStateChanged();
        cancelPending(); // stay on the page with the changes
        return;
    }
    const int count = static_cast<int>(m_applyRows.size());
    m_applyRows.clear();
    m_model->discardChanges();
    emit applyStateChanged();
    emit applied(count);
    if (m_deferred)
        runDeferred();
    else
        fetchPage(); // the rows as the server has them now (defaults, triggers, new rows)
}

void TableBrowser::restart()
{
    m_offset = 0;
    m_total = -1;
    m_totalExact = false;
    emit pageChanged();
    if (m_complete && !m_sessionId.isEmpty() && !m_path.isRoot())
        start();
}

void TableBrowser::setWhere(const QString &where)
{
    const QString w = where.trimmed();
    if (w == m_where)
        return;
    m_where = w;
    emit queryChanged();
    restart();
}

QVariantList TableBrowser::sort() const
{
    QVariantList out;
    for (const SortKey &k : m_sort)
        out << QVariantMap{{u"column"_s, k.column}, {u"descending"_s, k.descending}};
    return out;
}

void TableBrowser::setSort(const QVariantList &sort)
{
    QList<SortKey> keys;
    for (const QVariant &v : sort) {
        const QVariantMap m = v.toMap();
        const QString column = m.value(u"column"_s).toString();
        if (!column.isEmpty()
            && std::ranges::none_of(keys, [&](const SortKey &k) { return k.column == column; }))
            keys.append({.column = column, .descending = m.value(u"descending"_s).toBool()});
    }
    const auto same = [](const SortKey &a, const SortKey &b) {
        return a.column == b.column && a.descending == b.descending;
    };
    if (std::ranges::equal(keys, m_sort, same))
        return;
    m_sort = keys;
    emit queryChanged();
    m_offset = 0; // the total stays: sorting doesn't change it
    emit pageChanged();
    if (m_complete && m_haveDef)
        fetchPage();
    else if (m_complete)
        start();
}

void TableBrowser::toggleSort(const QString &column, bool add)
{
    QVariantList keys = add ? sort() : QVariantList();
    const auto it
        = std::ranges::find_if(m_sort, [&](const SortKey &k) { return k.column == column; });
    const int state = it == m_sort.cend() ? 0 : (it->descending ? 2 : 1); // off, asc, desc
    const int next = (state + 1) % 3;
    if (add) {
        for (qsizetype i = 0; i < keys.size(); ++i) {
            if (keys.at(i).toMap().value(u"column"_s) != column)
                continue;
            if (next == 0)
                keys.removeAt(i);
            else
                keys[i] = QVariantMap{{u"column"_s, column}, {u"descending"_s, next == 2}};
            setSort(keys);
            return;
        }
    }
    if (next != 0)
        keys << QVariantMap{{u"column"_s, column}, {u"descending"_s, next == 2}};
    setSort(keys);
}

QString TableBrowser::category(const QString &column) const
{
    for (const ColumnInfo &c : m_model->columnInfos()) {
        if (c.name == column)
            return ResultModel::categoryOf(c.kind);
    }
    return u"text"_s;
}

QVariantList TableBrowser::operatorsFor(const QString &column) const
{
    const auto op = [](const QString &id, const QString &label, int operands) {
        return QVariantMap{{u"id"_s, id}, {u"label"_s, label}, {u"operands"_s, operands}};
    };
    const QString type = category(column);
    QVariantList out;
    if (type == u"boolean") {
        out << op(u"isTrue"_s, tr("is true"), 0) << op(u"isFalse"_s, tr("is false"), 0);
    } else if (type == u"number" || type == u"date") {
        out << op(u"eq"_s, u"="_s, 1) << op(u"ne"_s, u"≠"_s, 1) << op(u"lt"_s, u"<"_s, 1)
            << op(u"le"_s, u"≤"_s, 1) << op(u"gt"_s, u">"_s, 1) << op(u"ge"_s, u"≥"_s, 1)
            << op(u"between"_s, tr("between"), 2) << op(u"in"_s, tr("in list"), -1);
    } else if (type == u"text") {
        out << op(u"eq"_s, u"="_s, 1) << op(u"ne"_s, u"≠"_s, 1)
            << op(u"contains"_s, tr("contains"), 1) << op(u"startsWith"_s, tr("starts with"), 1)
            << op(u"endsWith"_s, tr("ends with"), 1) << op(u"in"_s, tr("in list"), -1);
    }
    out << op(u"isNull"_s, tr("is NULL"), 0) << op(u"notNull"_s, tr("is not NULL"), 0);
    return out;
}

QString TableBrowser::condition(const QString &column, const QString &op, const QString &value,
                                const QString &value2) const
{
    const IDialect *dia = dialect();
    if (!dia || column.isEmpty())
        return {};
    const bool number = category(column) == u"number";
    // Numbers stay bare when they parse; anything else is a quoted string literal.
    const auto literal = [&](const QString &text) {
        const QString t = text.trimmed();
        bool ok = false;
        t.toDouble(&ok);
        return number && ok ? t : dia->quoteLiteral(Value::text(t));
    };
    const QString name = dia->quoteIdentifier(column);
    if (op == u"isNull")
        return name + u" IS NULL"_s;
    if (op == u"notNull")
        return name + u" IS NOT NULL"_s;
    if (op == u"isTrue")
        return name + u" = "_s + dia->quoteLiteral(Value::fromBool(true));
    if (op == u"isFalse")
        return name + u" = "_s + dia->quoteLiteral(Value::fromBool(false));
    if (value.trimmed().isEmpty() && op != u"eq" && op != u"ne")
        return {};
    static const QHash<QString, QString> compare{{u"eq"_s, u" = "_s}, {u"ne"_s, u" <> "_s},
                                                 {u"lt"_s, u" < "_s}, {u"le"_s, u" <= "_s},
                                                 {u"gt"_s, u" > "_s}, {u"ge"_s, u" >= "_s}};
    if (compare.contains(op))
        return name + compare.value(op) + literal(value);
    if (op == u"contains" || op == u"startsWith" || op == u"endsWith") {
        const QString pattern = (op == u"startsWith" ? QString() : u"%"_s) + value
            + (op == u"endsWith" ? QString() : u"%"_s);
        return name + u" LIKE "_s + dia->quoteLiteral(Value::text(pattern));
    }
    if (op == u"between") {
        if (value2.trimmed().isEmpty())
            return {};
        return name + u" BETWEEN "_s + literal(value) + u" AND "_s + literal(value2);
    }
    if (op == u"in") {
        QStringList items;
        for (const QString &item : value.split(u',')) {
            if (!item.trimmed().isEmpty())
                items << literal(item);
        }
        return items.isEmpty() ? QString() : name + u" IN ("_s + items.join(u", ") + u')';
    }
    return {};
}

QString TableBrowser::cellCondition(int row, int column, const QString &op) const
{
    const IDialect *dia = dialect();
    if (!dia || row < 0 || row >= m_model->rowCount() || column < 0
        || column >= m_model->columnCount())
        return {};
    const Value &v = m_model->value(row, column);
    const QString name = dia->quoteIdentifier(m_model->columnName(column));
    if (op == u"isNull")
        return name + u" IS NULL"_s;
    if (op == u"notNull")
        return name + u" IS NOT NULL"_s;
    if (op != u"eq" && op != u"ne")
        return {};
    if (v.isNull())
        return name + (op == u"eq" ? u" IS NULL"_s : u" IS NOT NULL"_s);
    if (v.isTruncated())
        return {};
    return name + (op == u"eq" ? u" = "_s : u" <> "_s) + dia->quoteLiteral(v);
}

void TableBrowser::addCondition(const QString &condition)
{
    const QString c = condition.trimmed();
    if (c.isEmpty())
        return;
    if (m_where.isEmpty()) {
        setWhere(c);
        return;
    }
    const bool hasOr = m_where.contains(u" or "_s, Qt::CaseInsensitive);
    setWhere((hasOr ? u'(' + m_where + u')' : m_where) + u" AND "_s + c);
}

QString TableBrowser::formatAs(const QModelIndexList &indexes, const QString &format) const
{
    const IDialect *dia = dialect();
    return m_model->formatAs(indexes, format, dia, dia ? dia->qualifiedName(m_path) : QString());
}

bool TableBrowser::copyAs(const QModelIndexList &indexes, const QString &format) const
{
    const QString text = formatAs(indexes, format);
    if (text.isEmpty())
        return false;
    if (QClipboard *clipboard = QGuiApplication::clipboard())
        clipboard->setText(text);
    return true;
}

} // namespace owl::app
