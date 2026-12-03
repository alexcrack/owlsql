// SPDX-License-Identifier: GPL-3.0-or-later
#include "queryrunner.h"

#include "appcontext.h"
#include "owl/core/dialect.h"
#include "session.h"
#include "sessionmanager.h"

#include <QClipboard>
#include <QGuiApplication>

using namespace Qt::StringLiterals;

namespace owl::app {

namespace {

QString severityName(ServerMessage::Severity severity)
{
    switch (severity) {
    case ServerMessage::Severity::Debug:
        return u"debug"_s;
    case ServerMessage::Severity::Info:
        return u"info"_s;
    case ServerMessage::Severity::Notice:
        return u"notice"_s;
    case ServerMessage::Severity::Warning:
        return u"warning"_s;
    }
    return u"notice"_s;
}

// How the engines number parameters (SQLite's rule, which covers the others): a bare `?` takes
// the next number, `?N` / `$N` is N, a name takes the next number the first time it appears.
struct Binding
{
    QString key; // what the user gives a value for
    QString label;
    int index = 0; // 1-based bind position
};

QList<Binding> bindingsOf(const IDialect &dialect, int statement, const QString &sql)
{
    QList<Binding> out;
    QHash<QString, int> named;
    int max = 0;
    int bare = 0;
    for (const Placeholder &p : dialect.placeholders(sql)) {
        const QString text = sql.mid(p.start, p.length);
        Binding b;
        bool numeric = false;
        const int n = p.name.toInt(&numeric);
        if (p.name.isEmpty()) {
            ++bare;
            b.key = u"?%1.%2"_s.arg(statement).arg(bare);
            b.label = u"? #%1"_s.arg(bare);
            b.index = ++max;
        } else if (numeric && n > 0) {
            b.key = text;
            b.label = text;
            b.index = n;
            max = qMax(max, n);
        } else {
            b.key = text;
            b.label = text;
            if (!named.contains(text))
                named.insert(text, ++max);
            b.index = named.value(text);
        }
        out << b;
    }
    return out;
}

} // namespace

QueryRunner::QueryRunner(QObject *parent)
    : QueryRunner(AppContext::current()->sessionManager(), parent)
{ }

QueryRunner::QueryRunner(SessionManager *sessions, QObject *parent)
    : QObject(parent)
    , m_sessions(sessions)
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

const IDialect *QueryRunner::dialect() const
{
    return m_sessions && !m_sessionId.isEmpty() ? m_sessions->dialectOf(m_sessionId) : nullptr;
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
                           {u"complete"_s, e.complete},
                           {u"affected"_s, e.affected},
                           {u"hasRows"_s, e.model != nullptr},
                           {u"ms"_s, e.ms},
                           {u"error"_s, e.error},
                           {u"errorPosition"_s, e.errorPosition},
                           {u"messages"_s, e.messages}};
    return out;
}

int QueryRunner::lastResult() const
{
    for (auto i = static_cast<int>(m_entries.size()) - 1; i >= 0; --i) {
        if (m_entries.at(i).model)
            return i;
    }
    return -1;
}

ResultModel *QueryRunner::resultModel(int index) const
{
    return index >= 0 && std::cmp_less(index, m_entries.size()) ? m_entries.at(index).model
                                                                : nullptr;
}

void QueryRunner::setRunning(bool running)
{
    if (running == m_running)
        return;
    m_running = running;
    emit runningChanged();
}

void QueryRunner::clearEntries()
{
    for (Entry &e : m_entries) {
        if (e.model)
            e.model->deleteLater(); // QML may still show it until the next frame
    }
    m_entries.clear();
}

QVariantList QueryRunner::placeholders(const QVariantList &statements) const
{
    const IDialect *d = dialect();
    QVariantList out;
    if (!d)
        return out;
    QStringList seen;
    for (qsizetype i = 0; i < statements.size(); ++i) {
        const QString sql = statements.at(i).toMap().value(u"sql"_s).toString();
        for (const Binding &b : bindingsOf(*d, static_cast<int>(i), sql)) {
            if (seen.contains(b.key))
                continue;
            seen << b.key;
            const QString label = b.key.startsWith(u'?') && statements.size() > 1
                ? tr("%1 in statement %2").arg(b.label).arg(i + 1)
                : b.label;
            out << QVariantMap{{u"key"_s, b.key}, {u"label"_s, label}};
        }
    }
    return out;
}

QVariantList QueryRunner::bind(const QVariantList &statements, const QVariantMap &values) const
{
    const IDialect *d = dialect();
    QVariantList out;
    for (qsizetype i = 0; i < statements.size(); ++i) {
        QVariantMap statement = statements.at(i).toMap();
        const QList<Binding> bindings = d
            ? bindingsOf(*d, static_cast<int>(i), statement.value(u"sql"_s).toString())
            : QList<Binding>();
        int count = 0;
        for (const Binding &b : bindings)
            count = qMax(count, b.index);
        QVariantList params(count); // unnamed gaps ($2 without $1) bind NULL
        for (const Binding &b : bindings) {
            const QVariantMap v = values.value(b.key).toMap();
            params[b.index - 1] = QVariantMap{{u"value"_s, v.value(u"value"_s).toString()},
                                              {u"isNull"_s, v.value(u"isNull"_s).toBool()}};
        }
        if (count > 0)
            statement.insert(u"params"_s, params);
        out << statement;
    }
    return out;
}

QVariantMap QueryRunner::review(const QVariantList &statements) const
{
    const IDialect *d = dialect();
    const SafetyLevel level
        = m_sessions ? m_sessions->safetyLevelOf(m_sessionId) : SafetyLevel::Dev;
    const bool prod = level == SafetyLevel::Prod;
    QVariantList items;
    bool blocked = false;
    for (qsizetype i = 0; d && i < statements.size(); ++i) {
        const QVariantMap s = statements.at(i).toMap();
        QString kind;
        switch (d->classify(s.value(u"sql"_s).toString())) {
        case StatementClass::WriteUnbounded:
            kind = u"unbounded"_s;
            blocked = blocked || prod;
            break;
        case StatementClass::Write:
            kind = prod ? u"write"_s : QString();
            break;
        case StatementClass::Ddl:
            kind = prod ? u"ddl"_s : QString();
            break;
        default:
            break;
        }
        if (!kind.isEmpty())
            items << QVariantMap{{u"index"_s, i},
                                 {u"sql"_s, s.value(u"sql"_s)},
                                 {u"start"_s, s.value(u"start"_s)},
                                 {u"kind"_s, kind}};
    }
    return {{u"level"_s, safetyLevelName(level)},
            {u"confirm"_s, !items.isEmpty()},
            {u"blocked"_s, blocked},
            {u"items"_s, items}};
}

void QueryRunner::run(const QVariantList &statements)
{
    if (m_running || statements.isEmpty())
        return;
    delete m_job; // a paused result's cursor
    clearEntries();
    for (const QVariant &v : statements) {
        const QVariantMap m = v.toMap();
        Entry e;
        e.sql = m.value(u"sql"_s).toString();
        e.start = m.value(u"start"_s).toInt();
        for (const QVariant &p : m.value(u"params"_s).toList()) {
            const QVariantMap param = p.toMap();
            e.params << (param.value(u"isNull"_s).toBool()
                             ? Value()
                             : Value::text(param.value(u"value"_s).toString()));
        }
        if (!e.sql.trimmed().isEmpty())
            m_entries.push_back(std::move(e));
    }
    if (m_entries.empty())
        return;
    m_next = 0;
    setRunning(true);
    emit resultsChanged();
    runNext();
}

void QueryRunner::runNext()
{
    if (std::cmp_greater_equal(m_next, m_entries.size())) {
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
        {.sql = entry.sql, .params = entry.params, .origin = StatementOrigin::User},
        s->defaultExecOptions());
    m_job = job;
    const bool last = std::cmp_equal(index, m_entries.size() - 1);
    connect(job, &QueryJob::columnsReady, this,
            [this, index](const QList<ColumnInfo> &columns, int resultIndex) {
                Entry &e = m_entries[index];
                e.currentResult = resultIndex;
                if (resultIndex != 0 || columns.isEmpty() || e.model)
                    return;
                e.model = new ResultModel(this);
                e.model->reset(columns, {}, 1);
            });
    connect(job, &QueryJob::rowsReady, this, [this, index](const RowBatch &batch) {
        Entry &e = m_entries[index];
        if (e.currentResult != 0) // further results (MySQL procedures) are not shown yet
            return;
        if (e.model)
            e.model->append(batch);
        e.rows += batch.rowCount();
    });
    connect(job, &QueryJob::resultFinished, this, [this, index](int resultIndex, qint64 affected) {
        if (resultIndex == 0 && affected >= 0)
            m_entries[index].affected = affected;
    });
    connect(job, &QueryJob::message, this, [this, index](const ServerMessage &message) {
        m_entries[index].messages << QVariantMap{{u"severity"_s, severityName(message.severity)},
                                                 {u"text"_s, message.text}};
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
            e.complete = job->isComplete();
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
    for (auto i = static_cast<size_t>(m_next); i < m_entries.size(); ++i)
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

QString QueryRunner::formatAs(ResultModel *model, const QModelIndexList &indexes,
                              const QString &format) const
{
    if (!model)
        return {};
    const IDialect *d = dialect();
    QString table = u"table_name"_s;
    const QList<ColumnInfo> &columns = model->columnInfos();
    if (d && !columns.isEmpty() && !columns.first().table.isEmpty()
        && std::ranges::all_of(columns, [&](const ColumnInfo &c) {
               return c.table == columns.first().table && c.schema == columns.first().schema;
           })) {
        table
            = (columns.first().schema.isEmpty() ? QString()
                                                : d->quoteIdentifier(columns.first().schema) + u'.')
            + d->quoteIdentifier(columns.first().table);
    }
    return model->formatAs(indexes, format, d, table);
}

bool QueryRunner::copyAs(ResultModel *model, const QModelIndexList &indexes,
                         const QString &format) const
{
    const QString text = formatAs(model, indexes, format);
    if (text.isEmpty())
        return false;
    if (QClipboard *clipboard = QGuiApplication::clipboard())
        clipboard->setText(text);
    return true;
}

} // namespace owl::app
