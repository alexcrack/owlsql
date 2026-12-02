// SPDX-License-Identifier: GPL-3.0-or-later
#include "queryrunner.h"

#include "appcontext.h"
#include "resultmodel.h"
#include "session.h"
#include "sessionmanager.h"

using namespace Qt::StringLiterals;

namespace owl::app {

QueryRunner::QueryRunner(QObject *parent)
    : QueryRunner(AppContext::current()->sessionManager(), parent)
{ }

QueryRunner::QueryRunner(SessionManager *sessions, QObject *parent)
    : QObject(parent)
    , m_sessions(sessions)
    , m_model(std::make_unique<ResultModel>())
{ }

QueryRunner::~QueryRunner()
{
    delete m_job; // cancels a running statement
}

void QueryRunner::setSessionId(const QString &id)
{
    if (id == m_sessionId)
        return;
    cancel();
    m_sessionId = id;
    emit sessionIdChanged();
}

void QueryRunner::setTabId(const QString &id)
{
    if (id == m_tabId)
        return;
    m_tabId = id;
    emit tabIdChanged();
}

void QueryRunner::setDatabase(const QString &database)
{
    if (database == m_database)
        return;
    m_database = database;
    emit databaseChanged();
}

void QueryRunner::setStopOnError(bool stop)
{
    if (stop == m_stopOnError)
        return;
    m_stopOnError = stop;
    emit stopOnErrorChanged();
}

Session *QueryRunner::session() const
{
    return m_sessions && !m_sessionId.isEmpty() ? m_sessions->session(m_sessionId) : nullptr;
}

bool QueryRunner::hasMore() const
{
    return !m_running && m_job && m_job->state() == QueryJob::State::Paused;
}

QVariantList QueryRunner::results() const
{
    QVariantList out;
    for (const Entry &e : m_entries)
        out << QVariantMap{{u"sql"_s, e.sql},
                           {u"start"_s, e.start},
                           {u"state"_s, e.state},
                           {u"rows"_s, e.rows},
                           {u"affected"_s, e.affected},
                           {u"hasRows"_s, e.hasRows},
                           {u"ms"_s, e.ms},
                           {u"error"_s, e.error},
                           {u"errorPosition"_s, e.errorPosition}};
    return out;
}

void QueryRunner::setRunning(bool running)
{
    if (running == m_running)
        return;
    m_running = running;
    emit runningChanged();
}

void QueryRunner::run(const QVariantList &statements)
{
    if (m_running || statements.isEmpty())
        return;
    delete m_job; // a paused result's cursor
    m_entries.clear();
    for (const QVariant &v : statements) {
        const QVariantMap m = v.toMap();
        Entry e;
        e.sql = m.value(u"sql"_s).toString();
        e.start = m.value(u"start"_s).toInt();
        if (!e.sql.trimmed().isEmpty())
            m_entries << e;
    }
    if (m_entries.isEmpty())
        return;
    m_next = 0;
    m_shown = -1;
    m_model->clear();
    setRunning(true);
    emit resultsChanged();
    runNext();
}

void QueryRunner::runNext()
{
    if (m_next >= m_entries.size()) {
        setRunning(false);
        emit resultsChanged();
        emit finished();
        return;
    }
    const int index = m_next++;
    Entry &entry = m_entries[index];
    Session *s = session();
    ConnectionWorker *worker = s ? s->workerForTab(m_tabId, m_database) : nullptr;
    if (!worker) {
        entry.state = u"failed"_s;
        entry.error = tr("Not connected");
        stop(u"skipped"_s);
        return;
    }
    entry.state = u"running"_s;
    emit resultsChanged();

    QueryJob *job = worker->execute(
        {.sql = entry.sql, .params = {}, .origin = StatementOrigin::User}, s->defaultExecOptions());
    m_job = job;
    const bool last = index == m_entries.size() - 1;
    connect(job, &QueryJob::columnsReady, this,
            [this, index](const QList<ColumnInfo> &columns, int resultIndex) {
                if (resultIndex != 0 || columns.isEmpty())
                    return;
                m_entries[index].hasRows = true;
                m_shown = index;
                m_model->reset(columns, {}, 1);
            });
    connect(job, &QueryJob::rowsReady, this, [this, index](const RowBatch &batch) {
        if (m_shown == index)
            m_model->append(batch);
        m_entries[index].rows += batch.rowCount();
    });
    connect(job, &QueryJob::resultFinished, this, [this, index](int resultIndex, qint64 affected) {
        if (resultIndex == 0 && affected >= 0)
            m_entries[index].affected = affected;
    });
    connect(job, &QueryJob::stateChanged, this, [this, job, index, last] {
        Entry &e = m_entries[index];
        switch (job->state()) {
        case QueryJob::State::Paused:
            e.ms = job->elapsedMs();
            e.state = u"done"_s;
            if (!m_running) { // paused again after fetchMore()
                emit resultsChanged();
            } else if (last) { // keep the cursor open for fetchMore()
                setRunning(false);
                emit resultsChanged();
                emit finished();
            } else {
                runNext(); // the next statement closes this cursor
            }
            break;
        case QueryJob::State::Finished:
            e.ms = job->elapsedMs();
            e.state = u"done"_s;
            job->deleteLater();
            if (m_running)
                runNext();
            else
                emit resultsChanged(); // fetched the rest after a pause
            break;
        case QueryJob::State::Failed: {
            const DbError error = job->error();
            e.ms = job->elapsedMs();
            e.state = u"failed"_s;
            e.error = error.toString();
            e.errorPosition = error.position >= 0 ? e.start + error.position : -1;
            job->deleteLater();
            if (m_stopOnError)
                stop(u"skipped"_s);
            else
                runNext();
            break;
        }
        case QueryJob::State::Cancelled:
            e.ms = job->elapsedMs();
            e.state = u"cancelled"_s;
            job->deleteLater();
            stop(u"skipped"_s);
            break;
        default:
            break;
        }
    });
}

void QueryRunner::stop(const QString &remainingState)
{
    for (qsizetype i = m_next; i < m_entries.size(); ++i)
        m_entries[i].state = remainingState;
    m_next = static_cast<int>(m_entries.size());
    setRunning(false);
    emit resultsChanged();
    emit finished();
}

void QueryRunner::cancel()
{
    if (m_job && m_running)
        m_job->cancel();
}

void QueryRunner::fetchMore()
{
    if (!hasMore())
        return;
    m_job->fetchMore(
        qMax<qsizetype>(1000, session() ? session()->defaultExecOptions().fetchChunk : 1000));
    emit resultsChanged(); // hasMore: not while fetching
}

void QueryRunner::release()
{
    delete m_job;
    if (Session *s = session())
        s->releaseTab(m_tabId);
}

} // namespace owl::app
