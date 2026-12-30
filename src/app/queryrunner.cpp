// SPDX-License-Identifier: GPL-3.0-or-later
#include "queryrunner.h"

#include "appcontext.h"
#include "owl/core/catalogcache.h"
#include "owl/core/connectionworker.h"
#include "owl/core/dialect.h"
#include "resultediting.h"
#include "session.h"
#include "sessionmanager.h"

#include <QClipboard>
#include <QGuiApplication>

#include <algorithm>
#include <array>
#include <memory>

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

namespace {
QHash<QString, QueryRunner *> &runnersByTab()
{
    static QHash<QString, QueryRunner *> runners;
    return runners;
}
} // namespace

QueryRunner::~QueryRunner()
{
    if (runnersByTab().value(m_tabId) == this)
        runnersByTab().remove(m_tabId);
    delete m_job; // cancels a running statement
}

QueryRunner *QueryRunner::forTab(const QString &tabId)
{
    return tabId.isEmpty() ? nullptr : runnersByTab().value(tabId);
}

ExecOptions QueryRunner::execOptions() const
{
    const Session *s = session();
    return s ? s->defaultExecOptions() : ExecOptions{};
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
    if (runnersByTab().value(m_tabId) == this)
        runnersByTab().remove(m_tabId);
    m_tabId = id;
    if (!m_tabId.isEmpty())
        runnersByTab().insert(m_tabId, this);
    emit tabIdChanged();
}

void QueryRunner::setDatabase(const QString &database)
{
    if (database == m_database)
        return;
    m_database = database;
    // The tab's connection is on the old database: the next run opens one on the new.
    if (!m_running && !m_applying) {
        delete m_job;
        if (Session *s = session())
            s->releaseTab(m_tabId);
    }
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
    const bool hadChanges = changeCount() > 0;
    m_entries.clear();
    if (hadChanges)
        emit changesChanged();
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
    return review(dialect(), m_sessions ? m_sessions->safetyLevelOf(m_sessionId) : SafetyLevel::Dev,
                  statements);
}

QVariantMap QueryRunner::review(const IDialect *d, SafetyLevel level,
                                const QVariantList &statements)
{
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
    if (m_running || m_applying || statements.isEmpty())
        return;
    delete m_job; // a paused result's cursor
    clearEntries();
    ++m_generation;
    if (!m_applyError.isEmpty()) {
        m_applyError.clear();
        emit applyStateChanged();
    }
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
    ConnectionWorker *worker = tabWorker(true);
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
                connect(e.model, &ResultModel::changesChanged, this, &QueryRunner::changesChanged);
                prepareEditing(index);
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

void QueryRunner::fetchAll()
{
    if (!hasMore())
        return;
    m_job->fetchAll();
    emit resultsChanged(); // hasMore: not while fetching
}

QVariantMap QueryRunner::exportSource(int index) const
{
    if (index < 0 || std::cmp_greater_equal(index, m_entries.size()))
        return {};
    const Entry &e = m_entries.at(static_cast<size_t>(index));
    if (!e.model)
        return {};
    const IDialect *d = dialect();
    const bool reads = d && d->classify(e.sql) == StatementClass::Read;
    const bool inTransaction = m_txState != TxState::Idle;
    QVariantList params;
    for (const Value &v : e.params)
        params << QVariantMap{{u"value"_s, plainText(v)}, {u"isNull"_s, v.isNull()}};
    const bool last = std::cmp_equal(index, m_entries.size() - 1);
    return {{u"sql"_s, e.sql},
            {u"params"_s, params},
            {u"database"_s, databaseName()},
            {u"rerun"_s, reads && !inTransaction},
            {u"reason"_s,
             !reads              ? tr("The statement doesn't only read, so it isn't run again.")
                 : inTransaction ? tr("The tab is in a transaction, so the statement isn't run "
                                      "again on another connection.")
                                 : QString()},
            {u"complete"_s, e.complete || (last && hasMore())}};
}

void QueryRunner::release()
{
    delete m_job;
    if (Session *s = session())
        s->releaseTab(m_tabId);
}

QString QueryRunner::databaseName() const
{
    if (!m_database.isEmpty())
        return m_database;
    const Session *s = session();
    return s ? s->info().params.database : QString();
}

void QueryRunner::followDatabase(const QString &database)
{
    const auto busy = [this] {
        return m_running || m_applying || changeCount() > 0;
    };
    if (database.isEmpty() || database == databaseName() || busy())
        return;
    Session *s = session();
    ConnectionWorker *worker = s ? s->tabWorker(m_tabId) : nullptr;
    if (!worker) {
        setDatabase(database);
        return;
    }
    QPointer<QueryRunner> self(this);
    worker->runTask([self, worker, database, busy](IConnection *c) {
        const bool idle = !c || c->txState() == TxState::Idle;
        QMetaObject::invokeMethod(
            worker,
            [self, database, idle, busy] {
                if (self && idle && !busy())
                    self->setDatabase(database);
            },
            Qt::QueuedConnection);
    });
}

void QueryRunner::loadDatabases()
{
    Session *s = session();
    CatalogCache *cache = s ? s->catalog() : nullptr;
    if (!cache || !s->driver() || !s->driver()->capabilities().has(Capability::MultipleDatabases))
        return;
    const auto take = [this](const QList<ObjectNode> &nodes) {
        const Session *current = session();
        QStringList names;
        for (const ObjectNode &n : nodes) {
            if (n.ref.kind == kind::Database && current && current->isDatabaseVisible(n.ref.name))
                names << n.ref.name;
        }
        if (names != m_databases) {
            m_databases = names;
            emit databasesChanged();
        }
    };
    if (const std::optional<QList<ObjectNode>> nodes = cache->children({})) {
        take(*nodes);
        return;
    }
    QObject::disconnect(m_databasesConnection);
    QPointer<CatalogCache> source(cache);
    m_databasesConnection
        = connect(cache, &CatalogCache::loaded, this,
                  [this, source, take](CatalogCache::What what, const ObjectPath &path) {
                      if (what != CatalogCache::What::Children || !path.isRoot() || !source)
                          return;
                      QObject::disconnect(m_databasesConnection);
                      if (const std::optional<QList<ObjectNode>> nodes = source->children({}))
                          take(*nodes);
                  });
    cache->loadChildren({});
}

void QueryRunner::prepareEditing(int index)
{
    Session *s = session();
    ResultModel *model = resultModel(index);
    if (!s || !s->driver() || !model || s->defaultExecOptions().readOnly)
        return;
    const QList<ColumnInfo> &columns = model->columnInfos();
    const bool named
        = std::ranges::any_of(columns, [](const ColumnInfo &c) { return !c.table.isEmpty(); });
    const bool ids = std::ranges::any_of(
        columns, [](const ColumnInfo &c) { return c.tableId != 0 && c.table.isEmpty(); });
    if (!ids) {
        if (named)
            loadEditTables(index, columns);
        return;
    }
    // The tab's connection may still be reading the rows: the names come over the database's
    // shared one.
    ConnectionWorker *worker = s->workerFor(databaseName());
    if (!worker)
        return;
    QPointer<QueryRunner> self(this);
    const quint64 generation = m_generation;
    worker->runTask([self, worker, columns, index, generation](IConnection *c) {
        QList<ColumnInfo> resolved = columns;
        if (c)
            (void)c->catalog().resolveColumnOrigins(resolved);
        QMetaObject::invokeMethod(
            worker,
            [self, resolved, index, generation] {
                if (self && self->m_generation == generation)
                    self->loadEditTables(index, resolved);
            },
            Qt::QueuedConnection);
    });
}

void QueryRunner::loadEditTables(int index, const QList<ColumnInfo> &columns)
{
    Session *s = session();
    ResultModel *model = resultModel(index);
    if (!s || !s->driver() || !model)
        return;
    model->setColumnOrigins(columns);
    // The base tables, as catalog paths: database (MySQL: the column's), schema, table.
    const bool schemas = s->driver()->capabilities().has(Capability::Schemas);
    auto tables = std::make_shared<QList<ResultEditing::BaseTable>>();
    for (const ColumnInfo &c : columns) {
        if (c.table.isEmpty() || std::ranges::any_of(*tables, [&c](const auto &t) {
                return t.name == c.table && t.schema == c.schema;
            }))
            continue;
        const QString database = schemas || c.schema.isEmpty() ? databaseName() : c.schema;
        ObjectPath path = ObjectPath{}.child({.kind = kind::Database, .name = database, .oid = {}});
        if (schemas)
            path = path.child({.kind = kind::Schema, .name = c.schema, .oid = {}});
        path = path.child({.kind = kind::Table,
                           .name = c.table,
                           .oid = c.tableId != 0 ? QString::number(c.tableId) : QString()});
        tables->append({.schema = c.schema, .name = c.table, .path = path, .def = std::nullopt});
    }
    if (tables->isEmpty())
        return;

    // Each definition from the catalog (cached, or loaded); the plan once all are in.
    auto remaining = std::make_shared<qsizetype>(tables->size());
    QPointer<QueryRunner> self(this);
    QPointer<ResultModel> target(model);
    const quint64 generation = m_generation;
    const auto done = [self, target, tables, remaining, columns, generation] {
        if (--*remaining > 0 || !self || !target || self->m_generation != generation)
            return;
        const ResultEditing::Plan plan = ResultEditing::plan(columns, *tables);
        target->setEditTables(plan.tables, plan.columns, plan.lockReasons);
    };
    for (qsizetype i = 0; i < tables->size(); ++i) {
        const ObjectPath path = tables->at(i).path;
        CatalogCache *cache = s->catalogFor(path.find(kind::Database));
        if (!cache) {
            done();
            continue;
        }
        if (std::optional<TableDef> def = cache->table(path)) {
            (*tables)[i].def = std::move(def);
            done();
            continue;
        }
        auto connections = std::make_shared<std::array<QMetaObject::Connection, 2>>();
        const auto arrived = [tables, i, cache, connections, done](bool ok) {
            QObject::disconnect(connections->at(0));
            QObject::disconnect(connections->at(1));
            if (ok)
                (*tables)[i].def = cache->table(tables->at(i).path);
            done();
        };
        connections->at(0) = connect(cache, &CatalogCache::loaded, this,
                                     [path, arrived](CatalogCache::What what, const ObjectPath &p) {
                                         if (what == CatalogCache::What::Table && p == path)
                                             arrived(true);
                                     });
        connections->at(1) = connect(
            cache, &CatalogCache::loadFailed, this,
            [path, arrived](CatalogCache::What what, const ObjectPath &p, const DbError &) {
                if (what == CatalogCache::What::Table && p == path)
                    arrived(false);
            });
        cache->loadTable(path);
    }
}

ConnectionWorker *QueryRunner::tabWorker(bool create)
{
    Session *s = session();
    if (!create && m_txWorker)
        return m_txWorker; // also the shared one of a "single connection" session
    ConnectionWorker *worker = !s ? nullptr
        : create                  ? s->workerForTab(m_tabId, m_database)
                                  : s->tabWorker(m_tabId);
    if (worker && worker != m_txWorker) {
        if (m_txWorker)
            m_txWorker->disconnect(this);
        m_txWorker = worker;
        worker->setAutocommit(m_autocommit);
        connect(worker, &ConnectionWorker::transactionChanged, this,
                &QueryRunner::workerTransactionChanged);
        connect(worker, &ConnectionWorker::autocommitFailed, this, &QueryRunner::transactionFailed);
        // Closed (tab released, database switched, disconnected): the server rolled back.
        connect(worker, &QObject::destroyed, this, [this] {
            m_txState = TxState::Idle;
            m_txStatements = 0;
            emit transactionChanged();
        });
        workerTransactionChanged();
    }
    return worker;
}

void QueryRunner::workerTransactionChanged()
{
    if (!m_txWorker)
        return;
    const TxState state = m_txWorker->txState();
    const int statements = m_txWorker->txStatements();
    if (state != m_txState || statements != m_txStatements)
        m_txActivity = QDateTime::currentDateTime();
    m_txState = state;
    m_txStatements = statements;
    emit transactionChanged();
}

void QueryRunner::setAutocommit(bool on)
{
    if (on == m_autocommit)
        return;
    m_autocommit = on;
    if (m_txWorker)
        m_txWorker->setAutocommit(on);
    emit transactionChanged();
}

QString QueryRunner::txState() const
{
    switch (m_txState) {
    case TxState::InTransaction:
        return u"open"_s;
    case TxState::Failed:
        return u"failed"_s;
    default:
        return u"idle"_s;
    }
}

void QueryRunner::commit()
{
    endTransaction(u"COMMIT"_s);
}

void QueryRunner::rollback()
{
    endTransaction(u"ROLLBACK"_s);
}

void QueryRunner::endTransaction(const QString &sql)
{
    ConnectionWorker *worker = tabWorker(false);
    if (!worker || m_running || m_applying || m_txState == TxState::Idle)
        return;
    QPointer<QueryRunner> self(this);
    const ExecOptions options = session()->defaultExecOptions();
    worker->runTask([self, worker, sql, options](IConnection *c) {
        QString error = tr("Not connected");
        if (c) {
            Result<std::unique_ptr<IResultCursor>> r
                = c->execute({.sql = sql, .params = {}, .origin = StatementOrigin::User}, options);
            if (r) {
                (*r)->close();
                error.clear();
            } else {
                error = r.error().message;
            }
        }
        if (!error.isEmpty()) {
            QMetaObject::invokeMethod(
                worker,
                [self, error] {
                    if (self)
                        emit self->transactionFailed(error);
                },
                Qt::QueuedConnection);
        }
    });
}

int QueryRunner::changeCount() const
{
    int n = 0;
    for (const Entry &e : m_entries)
        n += e.model ? e.model->changeCount() : 0;
    return n;
}

QStringList QueryRunner::changeSql(int index) const
{
    const IDialect *dia = dialect();
    const ResultModel *model = resultModel(index);
    QStringList out;
    if (!dia || !model)
        return out;
    for (const RowChange &change : model->changes({}))
        out << dia->rowChangeSql(change);
    return out;
}

void QueryRunner::apply(int index)
{
    Session *s = session();
    ResultModel *model = resultModel(index);
    ConnectionWorker *worker = s ? tabWorker(true) : nullptr;
    if (m_applying || m_running || !model || !worker || !s->driver() || model->changeCount() == 0)
        return;
    const IDialect &dia = s->driver()->dialect();
    QList<int> rows;
    QStringList statements;
    QList<bool> mustMatch;
    for (const RowChange &change : model->changes({}, &rows)) {
        statements << dia.rowChangeSql(change);
        mustMatch << (change.kind != RowChange::Kind::Insert);
    }
    if (m_applyModel) {
        for (const int row : std::as_const(m_applyRows))
            m_applyModel->setRowError(row, {});
    }
    m_applyModel = model;
    m_applyRows = rows;
    m_applying = true;
    m_applyError.clear();
    emit applyStateChanged();

    QPointer<QueryRunner> self(this);
    const QString begin = dia.beginTransactionSql();
    const ExecOptions options = s->defaultExecOptions();
    worker->runTask([self, worker, statements, mustMatch, begin, options](IConnection *c) {
        const ResultEditing::Outcome outcome
            = ResultEditing::run(c, statements, mustMatch, begin, options);
        QMetaObject::invokeMethod(
            worker,
            [self, outcome] {
                if (self)
                    self->applyFinished(outcome.failed, outcome.error);
            },
            Qt::QueuedConnection);
    });
}

void QueryRunner::applyFinished(int failedStatement, const QString &error)
{
    m_applying = false;
    if (!error.isEmpty()) {
        m_applyError = error;
        if (m_applyModel && failedStatement >= 0 && failedStatement < m_applyRows.size())
            m_applyModel->setRowError(m_applyRows.at(failedStatement), error);
        emit applyStateChanged();
        return;
    }
    const auto count = static_cast<int>(m_applyRows.size());
    m_applyRows.clear();
    int index = -1;
    for (int i = 0; std::cmp_less(i, m_entries.size()); ++i) {
        if (m_entries.at(i).model == m_applyModel)
            index = i;
    }
    if (m_applyModel)
        m_applyModel->acceptChanges();
    emit applyStateChanged();
    if (index >= 0)
        emit applied(index, count);
}

void QueryRunner::discardChanges(int index)
{
    if (ResultModel *model = resultModel(index))
        model->discardChanges();
    if (!m_applyError.isEmpty()) {
        m_applyError.clear();
        emit applyStateChanged();
    }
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
