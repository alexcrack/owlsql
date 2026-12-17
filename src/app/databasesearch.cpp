// SPDX-License-Identifier: GPL-3.0-or-later
#include "databasesearch.h"

#include "appcontext.h"
#include "owl/core/connectionworker.h"
#include "owl/core/queryjob.h"
#include "session.h"
#include "sessionmanager.h"

using namespace Qt::StringLiterals;

namespace owl::app {

namespace {

TextMatch textMatch(DatabaseSearch::Match match)
{
    switch (match) {
    case DatabaseSearch::Match::Exact:
        return TextMatch::Exact;
    case DatabaseSearch::Match::StartsWith:
        return TextMatch::StartsWith;
    case DatabaseSearch::Match::Contains:
        break;
    }
    return TextMatch::Contains;
}

} // namespace

DatabaseSearch::DatabaseSearch(QObject *parent)
    : DatabaseSearch(AppContext::current()->sessionManager(), parent)
{ }

DatabaseSearch::DatabaseSearch(SessionManager *sessions, QObject *parent)
    : QAbstractListModel(parent)
    , m_sessions(sessions)
{ }

DatabaseSearch::~DatabaseSearch()
{
    delete m_job; // cancels a running statement
}

void DatabaseSearch::setSessionId(const QString &id)
{
    if (id == m_sessionId)
        return;
    stop();
    m_sessionId = id;
    emit sessionIdChanged();
}

void DatabaseSearch::setTabId(const QString &id)
{
    if (id == m_tabId)
        return;
    m_tabId = id;
    emit tabIdChanged();
}

void DatabaseSearch::setDatabase(const QString &database)
{
    if (database == m_database)
        return;
    stop();
    // The tab's connection is on the old database: the next search opens one on the new.
    if (Session *s = session())
        s->releaseTab(m_tabId);
    m_database = database;
    emit databaseChanged();
}

void DatabaseSearch::setText(const QString &text)
{
    if (text == m_form.text)
        return;
    m_form.text = text;
    emit formChanged();
}

void DatabaseSearch::setMatchMode(Match match)
{
    if (match == m_form.match)
        return;
    m_form.match = match;
    emit formChanged();
}

void DatabaseSearch::setMatchCase(bool on)
{
    if (on == m_form.matchCase)
        return;
    m_form.matchCase = on;
    emit formChanged();
}

void DatabaseSearch::setAllTypes(bool on)
{
    if (on == m_form.allTypes)
        return;
    m_form.allTypes = on;
    emit formChanged();
}

void DatabaseSearch::setIncludeViews(bool on)
{
    if (on == m_form.includeViews)
        return;
    m_form.includeViews = on;
    emit formChanged();
}

void DatabaseSearch::setRowsPerTable(int rows)
{
    rows = qMax(1, rows);
    if (rows == m_form.rowsPerTable)
        return;
    m_form.rowsPerTable = rows;
    emit formChanged();
}

bool DatabaseSearch::isRunning() const
{
    return m_state == State::Listing || m_state == State::Confirming || m_state == State::Searching;
}

qint64 DatabaseSearch::elapsedMs() const
{
    if (m_finalElapsed >= 0)
        return m_finalElapsed;
    return m_timer.isValid() ? m_timer.elapsed() : 0;
}

Session *DatabaseSearch::session() const
{
    return m_sessions && !m_sessionId.isEmpty() ? m_sessions->session(m_sessionId) : nullptr;
}

const IDialect *DatabaseSearch::dialect() const
{
    const Session *s = session();
    return s && s->driver() ? &s->driver()->dialect() : nullptr;
}

int DatabaseSearch::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : static_cast<int>(m_results.size());
}

QVariant DatabaseSearch::data(const QModelIndex &index, int role) const
{
    if (!index.isValid() || index.row() >= m_results.size())
        return {};
    const Item &item = m_results.at(index.row());
    switch (role) {
    case Qt::DisplayRole:
    case TableRole: {
        const QString schema = item.table.path.find(kind::Schema);
        const QString name = item.table.path.last().name;
        return schema.isEmpty() ? name : schema + u'.' + name;
    }
    case PathRole:
        return item.table.path.toVariant();
    case KindRole:
        return item.table.kind;
    case IconRole:
        return iconFor(item.table.kind);
    case ColumnsRole: {
        QStringList names;
        for (qsizetype i = 0; i < item.columns.size(); ++i) {
            if (item.matched.value(i))
                names << item.table.columns.at(item.columns.at(i)).name;
        }
        return names;
    }
    case RowsRole:
        return qMin<qint64>(item.rows, m_run.rowsPerTable);
    case MoreRole:
        return item.rows > m_run.rowsPerTable;
    case ErrorRole:
        return item.error;
    default:
        return {};
    }
}

QHash<int, QByteArray> DatabaseSearch::roleNames() const
{
    return {{TableRole, "table"},     {PathRole, "path"}, {KindRole, "kind"}, {IconRole, "icon"},
            {ColumnsRole, "columns"}, {RowsRole, "rows"}, {MoreRole, "more"}, {ErrorRole, "error"}};
}

QString DatabaseSearch::condition(const SearchColumn &column) const
{
    const IDialect *d = dialect();
    return d ? d->findTextCondition(column.name, column.kind, m_run.text, textMatch(m_run.match),
                                    m_run.matchCase)
             : QString();
}

QString DatabaseSearch::tableSql(const SearchTable &table, const QList<int> &columns) const
{
    const IDialect *d = dialect();
    if (!d || columns.isEmpty())
        return {};
    QStringList flags;
    QStringList conditions;
    for (const int i : columns) {
        const QString c = condition(table.columns.at(i));
        flags << u"CASE WHEN %1 THEN 1 ELSE 0 END"_s.arg(c);
        conditions << u'(' + c + u')';
    }
    return u"SELECT %1 FROM %2 WHERE %3 LIMIT %4"_s.arg(
        flags.join(u", "_s), d->qualifiedName(table.path), conditions.join(u" OR "_s),
        QString::number(qint64{m_run.rowsPerTable} + 1));
}

void DatabaseSearch::start()
{
    stop();
    beginResetModel();
    m_results.clear();
    endResetModel();
    m_queue.clear();
    m_current = {};
    m_total = m_done = m_matched = m_skipped = 0;
    m_error.clear();
    m_run = m_form;
    m_timer.start();
    m_finalElapsed = -1;
    const quint64 generation = ++m_generation;

    if (m_run.text.isEmpty()) {
        finish(State::Failed, tr("Type the text to find."));
        return;
    }
    Session *s = session();
    if (!s || s->state() != Session::State::Connected) {
        finish(State::Failed, tr("Not connected."));
        return;
    }
    // A database only means a connection of its own where a session has several (SQLite's
    // "main" from a tree path is no file to open).
    const bool multiple = s->driver()->capabilities().has(Capability::MultipleDatabases);
    const QString database = multiple ? m_database : QString();
    ConnectionWorker *worker = s->workerForTab(m_tabId, database);
    if (!worker) {
        finish(State::Failed, tr("Not connected."));
        return;
    }
    if (m_worker != worker) {
        if (m_worker)
            m_worker->disconnect(this);
        m_worker = worker;
        // Closed under the search (disconnected, the tab released): it can't go on.
        connect(worker, &QObject::destroyed, this, [this] {
            m_job = nullptr; // the worker's child: deleted with it
            if (isRunning())
                finish(State::Failed, tr("The connection was closed."));
        });
    }
    // Engines that switch databases within a connection (MySQL) search the tab's database;
    // the others search what the connection reaches: all schemas, all attached databases.
    const QString databaseName = database.isEmpty() ? s->info().params.database : database;
    ObjectPath container;
    if (s->driver()->capabilities().has(Capability::DatabaseSwitchInSession)
        && !databaseName.isEmpty())
        container = container.child({.kind = kind::Database, .name = databaseName, .oid = {}});

    setState(State::Listing);
    // The answer is posted to the worker, which lives on this thread; the QPointer drops it if
    // the search is gone by then (as CatalogCache does, decision 139).
    QPointer<DatabaseSearch> self(this);
    worker->runTask([self, worker, generation, container](IConnection *connection) {
        Result<QList<SearchTable>> tables = connection
            ? connection->catalog().searchableColumns(container)
            : Result<QList<SearchTable>>(
                  fail(DbError::Category::Connection, QStringLiteral("Not connected")));
        QMetaObject::invokeMethod(
            worker,
            [self, generation, tables = std::move(tables)] {
                if (self)
                    self->listed(generation, tables);
            },
            Qt::QueuedConnection);
    });
}

void DatabaseSearch::listed(quint64 generation, const Result<QList<SearchTable>> &tables)
{
    if (generation != m_generation || m_state != State::Listing)
        return;
    if (!tables) {
        finish(State::Failed, tables.error().message);
        return;
    }
    for (const SearchTable &table : *tables) {
        if (table.kind == kind::View && !m_run.includeViews)
            continue;
        Item item{.table = table, .columns = {}, .matched = {}, .rows = 0, .error = {}};
        for (qsizetype i = 0; i < table.columns.size(); ++i) {
            if (table.columns.at(i).textLike || m_run.allTypes)
                item.columns << static_cast<int>(i);
        }
        if (item.columns.isEmpty()) {
            ++m_skipped;
            continue;
        }
        item.matched.fill(false, item.columns.size());
        m_queue.append(std::move(item));
    }
    m_total = static_cast<int>(m_queue.size());
    const Session *s = session();
    if (s && s->info().safetyLevel == SafetyLevel::Prod && m_total > 0) {
        setState(State::Confirming);
        emit confirmationNeeded(m_total);
        return;
    }
    setState(State::Searching);
    next();
}

void DatabaseSearch::confirm()
{
    if (m_state != State::Confirming)
        return;
    setState(State::Searching);
    next();
}

void DatabaseSearch::next()
{
    if (m_queue.isEmpty()) {
        finish(State::Finished);
        return;
    }
    Session *s = session();
    if (!m_worker || !s) {
        finish(State::Failed, tr("The connection was closed."));
        return;
    }
    m_current = m_queue.takeFirst();
    Statement statement;
    statement.sql = tableSql(m_current.table, m_current.columns);
    statement.origin = StatementOrigin::Browse;
    ExecOptions options = s->defaultExecOptions();
    options.readOnly = true;
    options.fetchChunk = qint64{m_run.rowsPerTable} + 1; // all rows in one batch, no pause
    QueryJob *job = m_worker->execute(statement, options);
    m_job = job;
    connect(job, &QueryJob::rowsReady, this, &DatabaseSearch::rows);
    connect(job, &QueryJob::finished, this, [this, job] {
        m_job = nullptr;
        job->deleteLater();
        tableDone({});
    });
    connect(job, &QueryJob::failed, this, [this, job](const DbError &error) {
        m_job = nullptr;
        job->deleteLater();
        if (error.category == DbError::Category::Lost
            || error.category == DbError::Category::Connection) {
            finish(State::Failed, error.message);
            return;
        }
        tableDone(error.message.isEmpty() ? error.toString() : error.message);
    });
    emit progressChanged();
}

void DatabaseSearch::rows(const RowBatch &batch)
{
    const qsizetype rowsIn = batch.rowCount();
    for (qsizetype r = 0; r < rowsIn; ++r) {
        ++m_current.rows;
        for (qsizetype c = 0; c < batch.columnCount && c < m_current.matched.size(); ++c) {
            if (batch.at(r, c).toInt() == 1)
                m_current.matched[c] = true;
        }
    }
}

void DatabaseSearch::tableDone(const QString &error)
{
    m_job = nullptr;
    ++m_done;
    m_current.error = error;
    if (m_current.rows > 0 || !error.isEmpty()) {
        if (m_current.rows > 0)
            ++m_matched;
        const int row = static_cast<int>(m_results.size());
        beginInsertRows({}, row, row);
        m_results.append(std::move(m_current));
        endInsertRows();
    }
    m_current = {};
    next();
}

void DatabaseSearch::stop()
{
    if (!isRunning())
        return;
    finish(State::Stopped);
}

void DatabaseSearch::release()
{
    stop();
    if (Session *s = session())
        s->releaseTab(m_tabId);
}

void DatabaseSearch::finish(State state, const QString &error)
{
    ++m_generation; // a listing still on its way is dropped
    if (m_job) {
        m_job->disconnect(this);
        delete m_job; // cancels the running statement
    }
    m_job = nullptr;
    m_queue.clear();
    m_current = {};
    m_error = error;
    m_finalElapsed = m_timer.isValid() ? m_timer.elapsed() : 0;
    setState(state);
}

void DatabaseSearch::setState(State state)
{
    m_state = state;
    emit progressChanged();
}

QVariantMap DatabaseSearch::openResult(int row) const
{
    if (row < 0 || row >= m_results.size())
        return {};
    const Item &item = m_results.at(row);
    QStringList conditions;
    for (qsizetype i = 0; i < item.columns.size(); ++i) {
        if (item.matched.value(i))
            conditions << condition(item.table.columns.at(item.columns.at(i)));
    }
    QString filter = conditions.size() == 1 ? conditions.first() : QString();
    if (conditions.size() > 1) {
        for (QString &c : conditions)
            c = u'(' + c + u')';
        filter = conditions.join(u" OR "_s);
    }
    return {{u"path"_s, item.table.path.toVariant()},
            {u"title"_s, item.table.path.last().name},
            {u"icon"_s, iconFor(item.table.kind)},
            {u"filter"_s, filter}};
}

} // namespace owl::app
