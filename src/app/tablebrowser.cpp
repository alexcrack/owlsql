// SPDX-License-Identifier: GPL-3.0-or-later
#include "tablebrowser.h"

#include "appcontext.h"
#include "owl/core/catalogcache.h"
#include "owl/core/connectionworker.h"
#include "owl/core/dialect.h"
#include "resultmodel.h"
#include "session.h"
#include "sessionmanager.h"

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
    const auto apply = [this](const std::optional<TableDef> &def) {
        m_haveDef = true;
        m_primaryKey = def ? def->primaryKey : QStringList();
        if (def && m_total < 0 && def->options.contains(QStringLiteral("rows"))) {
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
    delete m_job;

    BrowseRequest request;
    request.object = m_path;
    for (const QString &column : std::as_const(m_primaryKey))
        request.orderBy.append({.column = column, .descending = false});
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
                if (resultIndex == 0)
                    m_model->reset(columns, m_primaryKey, offset + 1);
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

} // namespace owl::app
