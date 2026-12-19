// SPDX-License-Identifier: GPL-3.0-or-later
#include "export/dataexport.h"

#include "appcontext.h"
#include "owl/core/connectionworker.h"
#include "owl/core/dialect.h"
#include "owl/core/queryjob.h"
#include "resultmodel.h"
#include "session.h"
#include "sessionmanager.h"

#include <QDir>
#include <QFileInfo>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>

#include <algorithm>
#include <limits>

using namespace Qt::StringLiterals;

namespace owl::app {

namespace {

// Values are read whole: the limit the drivers cut at is out of reach (1 GB).
constexpr int NoPreviewLimit = std::numeric_limits<int>::max() / 2;
constexpr qsizetype FetchChunk = 1000;

int g_exports = 0; // for the connections' ids

} // namespace

DataExport::DataExport(QObject *parent)
    : DataExport(AppContext::current()->sessionManager(), parent)
{ }

DataExport::DataExport(SessionManager *sessions, QObject *parent)
    : QObject(parent)
    , m_sessions(sessions)
{ }

DataExport::~DataExport()
{
    if (isRunning())
        finish(State::Cancelled);
}

void DataExport::setSessionId(const QString &id)
{
    if (id == m_sessionId)
        return;
    m_sessionId = id;
    emit sourceChanged();
}

void DataExport::setDatabase(const QString &database)
{
    if (database == m_database)
        return;
    m_database = database;
    emit sourceChanged();
}

void DataExport::setTable(const QVariantList &table)
{
    if (table == m_table)
        return;
    m_table = table;
    emit sourceChanged();
}

void DataExport::setWhere(const QString &where)
{
    if (where == m_where)
        return;
    m_where = where;
    emit sourceChanged();
}

void DataExport::setOrderBy(const QVariantList &orderBy)
{
    if (orderBy == m_orderBy)
        return;
    m_orderBy = orderBy;
    emit sourceChanged();
}

void DataExport::setStatement(const QString &statement)
{
    if (statement == m_statement)
        return;
    m_statement = statement;
    emit sourceChanged();
}

void DataExport::setParams(const QVariantList &params)
{
    if (params == m_params)
        return;
    m_params = params;
    emit sourceChanged();
}

void DataExport::setModel(ResultModel *model)
{
    if (model == m_model)
        return;
    m_model = model;
    emit sourceChanged();
}

void DataExport::setColumns(const QStringList &columns)
{
    if (columns == m_columns)
        return;
    m_columns = columns;
    emit sourceChanged();
}

void DataExport::setFormat(const QString &format)
{
    if (format == m_format)
        return;
    m_format = format;
    emit formatChanged();
}

void DataExport::setOptions(const QVariantMap &options)
{
    if (options == m_options)
        return;
    m_options = options;
    emit formatChanged();
}

void DataExport::setFile(const QString &file)
{
    if (file == m_file)
        return;
    m_file = file;
    emit formatChanged();
}

qint64 DataExport::elapsedMs() const
{
    if (m_finalElapsed >= 0)
        return m_finalElapsed;
    return m_timer.isValid() ? m_timer.elapsed() : 0;
}

Session *DataExport::session() const
{
    return m_sessions ? m_sessions->session(m_sessionId) : nullptr;
}

const IDialect *DataExport::dialect() const
{
    if (const Session *s = session(); s && s->driver())
        return &s->driver()->dialect();
    return m_sessions ? m_sessions->dialectOf(m_sessionId) : nullptr;
}

QString DataExport::sourceSql() const
{
    const IDialect *d = dialect();
    if (!d || m_table.isEmpty())
        return {};
    BrowseRequest request;
    request.object = ObjectPath::fromVariant(m_table);
    request.where = m_where.trimmed();
    for (const QVariant &key : m_orderBy) {
        const QVariantMap m = key.toMap();
        request.orderBy << SortKey{.column = m.value(u"column"_s).toString(),
                                   .descending = m.value(u"descending"_s).toBool()};
    }
    return d->browseQuery(request); // no LIMIT: every row
}

std::unique_ptr<ExportWriter> DataExport::writer(const QString &prologue) const
{
    QVariantMap options = m_options;
    const IDialect *d = dialect();
    if (m_format == u"sql" && d) {
        if (options.value(u"table"_s).toString().trimmed().isEmpty())
            options.insert(u"table"_s,
                           m_table.isEmpty() ? d->quoteIdentifier(u"result")
                                             : d->qualifiedName(ObjectPath::fromVariant(m_table)));
        options.insert(u"prologue"_s, prologue);
    }
    return makeExportWriter(m_format, options, d);
}

QList<int> DataExport::pick(const QStringList &available) const
{
    QList<int> out;
    if (m_columns.isEmpty()) {
        for (qsizetype i = 0; i < available.size(); ++i)
            out << static_cast<int>(i);
        return out;
    }
    for (const QString &name : m_columns) {
        const qsizetype i = available.indexOf(name);
        if (i >= 0)
            out << static_cast<int>(i);
    }
    return out;
}

QString DataExport::preview(ResultModel *model, int rows) const
{
    if (!model)
        return {};
    std::unique_ptr<ExportWriter> w = writer({});
    if (!w)
        return {};
    QStringList names;
    for (int c = 0; c < model->columnCount(); ++c)
        names << model->columnName(c);
    const QList<int> picked = pick(names);
    QList<ExportColumn> columns;
    for (const int c : picked)
        columns << ExportColumn{.name = names.at(c), .kind = model->columnInfo(c).kind};
    QString out = w->begin(columns);
    const int count = qMin(rows, model->rowCount());
    for (int r = 0; r < count; ++r) {
        QList<Value> values;
        values.reserve(picked.size());
        for (const int c : picked)
            values << model->value(r, c);
        out += w->row(values);
    }
    return out + w->end();
}

void DataExport::start()
{
    if (isRunning())
        return;
    ++m_generation;
    m_rows = 0;
    m_bytes = 0;
    m_error.clear();
    m_finalElapsed = -1;
    m_begun = false;
    m_inFirst = false;
    m_timer.start();
    m_state = State::Running;
    emit progressChanged();

    if (m_file.trimmed().isEmpty()) {
        finish(State::Failed, tr("Choose a file to export to."));
        return;
    }
    if (!writer({})) {
        finish(State::Failed, tr("Unknown format: %1").arg(m_format));
        return;
    }
    const QString encoding = m_options.value(u"encoding"_s, u"UTF-8"_s).toString();
    m_encoder.emplace(encoding.toLatin1().constData(),
                      m_options.value(u"bom"_s).toBool() ? QStringConverter::Flag::WriteBom
                                                         : QStringConverter::Flag::Default);
    if (!m_encoder->isValid()) {
        finish(State::Failed, tr("Unknown encoding: %1").arg(encoding));
        return;
    }
    m_out = std::make_unique<QSaveFile>(m_file);
    if (!m_out->open(QIODevice::WriteOnly)) {
        finish(State::Failed, m_out->errorString());
        return;
    }

    if (m_model) {
        m_writer = writer({});
        QStringList names;
        for (int c = 0; c < m_model->columnCount(); ++c)
            names << m_model->columnName(c);
        m_picked = pick(names);
        QList<ExportColumn> columns;
        for (const int c : std::as_const(m_picked))
            columns << ExportColumn{.name = names.at(c), .kind = m_model->columnInfo(c).kind};
        if (!write(m_writer->begin(columns)))
            return;
        m_begun = true;
        modelStep(0);
        return;
    }

    Session *s = session();
    if (!s || s->state() != Session::State::Connected || !s->driver()) {
        finish(State::Failed, tr("Not connected."));
        return;
    }
    if (m_table.isEmpty() && m_statement.trimmed().isEmpty()) {
        finish(State::Failed, tr("Nothing to export."));
        return;
    }
    const bool multiple = s->driver()->capabilities().has(Capability::MultipleDatabases);
    m_tabId = u"export:%1"_s.arg(++g_exports);
    ConnectionWorker *worker = s->workerForTab(m_tabId, multiple ? m_database : QString());
    if (!worker) {
        finish(State::Failed, tr("Not connected."));
        return;
    }
    m_worker = worker;
    connect(worker, &QObject::destroyed, this, [this] {
        m_job = nullptr; // the worker's child: deleted with it
        if (isRunning())
            finish(State::Failed, tr("The connection was closed."));
    });

    // SQL INSERT of a table can start with its CREATE TABLE, read on the same connection.
    if (m_format == u"sql" && m_options.value(u"createTable"_s).toBool() && !m_table.isEmpty()) {
        const quint64 generation = m_generation;
        const ObjectPath path = ObjectPath::fromVariant(m_table);
        QPointer<DataExport> self(this);
        worker->runTask([self, worker, generation, path](IConnection *connection) {
            Result<QString> ddl = connection
                ? connection->catalog().ddl(path)
                : Result<QString>(fail(DbError::Category::Connection, u"Not connected"_s));
            QMetaObject::invokeMethod(
                worker,
                [self, generation, ddl = std::move(ddl)] {
                    if (!self || generation != self->m_generation || !self->isRunning())
                        return;
                    if (!ddl) {
                        self->finish(State::Failed, ddl.error().message);
                        return;
                    }
                    QString text = ddl->trimmed();
                    if (!text.endsWith(u';'))
                        text += u';';
                    self->startReading(text);
                },
                Qt::QueuedConnection);
        });
        return;
    }
    startReading({});
}

void DataExport::startReading(const QString &prologue)
{
    Session *s = session();
    if (!s || !m_worker) {
        finish(State::Failed, tr("The connection was closed."));
        return;
    }
    m_writer = writer(prologue);
    Statement statement;
    if (!m_table.isEmpty()) {
        statement.sql = sourceSql();
        statement.origin = StatementOrigin::Browse;
    } else {
        statement.sql = m_statement;
        for (const QVariant &p : std::as_const(m_params)) {
            const QVariantMap param = p.toMap();
            statement.params << (param.value(u"isNull"_s).toBool()
                                     ? Value()
                                     : Value::text(param.value(u"value"_s).toString()));
        }
        statement.origin = StatementOrigin::User;
    }
    ExecOptions options = s->defaultExecOptions();
    options.readOnly = true;
    options.previewLimitBytes = NoPreviewLimit;
    options.fetchChunk = FetchChunk;
    QueryJob *job = m_worker->execute(statement, options);
    m_job = job;
    connect(job, &QueryJob::columnsReady, this, &DataExport::columnsReady);
    connect(job, &QueryJob::rowsReady, this, &DataExport::rowsReady);
    connect(job, &QueryJob::stateChanged, this, [job] {
        if (job->state() == QueryJob::State::Paused)
            job->fetchMore(FetchChunk);
    });
    connect(job, &QueryJob::finished, this, [this, job] {
        m_job = nullptr;
        job->deleteLater();
        if (!isRunning())
            return;
        if (!m_begun) {
            finish(State::Failed, tr("The statement returned no rows to export."));
            return;
        }
        if (write(m_writer->end()))
            finish(State::Finished);
    });
    connect(job, &QueryJob::failed, this, [this, job](const DbError &error) {
        m_job = nullptr;
        job->deleteLater();
        if (isRunning())
            finish(State::Failed, error.message.isEmpty() ? error.toString() : error.message);
    });
}

void DataExport::columnsReady(const QList<ColumnInfo> &columns, int resultIndex)
{
    // Only the first result is exported (a statement can return several).
    m_inFirst = resultIndex == 0 && !m_begun;
    if (!m_inFirst || !isRunning())
        return;
    QStringList names;
    for (const ColumnInfo &c : columns)
        names << c.name;
    m_picked = pick(names);
    QList<ExportColumn> out;
    for (const int c : std::as_const(m_picked))
        out << ExportColumn{.name = columns.at(c).name, .kind = columns.at(c).kind};
    if (write(m_writer->begin(out)))
        m_begun = true;
}

void DataExport::rowsReady(const RowBatch &batch)
{
    if (!m_inFirst || !isRunning())
        return;
    QString text;
    QList<Value> values;
    for (qsizetype r = 0; r < batch.rowCount(); ++r) {
        values.clear();
        for (const int c : std::as_const(m_picked))
            values << batch.at(r, c);
        text += m_writer->row(values);
    }
    if (!write(text))
        return;
    m_rows += batch.rowCount();
    emit progressChanged();
}

void DataExport::modelStep(int from)
{
    if (!isRunning())
        return;
    if (!m_model) {
        finish(State::Failed, tr("The result was closed."));
        return;
    }
    const int to = qMin(from + ModelChunk, m_model->rowCount());
    QString text;
    QList<Value> values;
    for (int r = from; r < to; ++r) {
        values.clear();
        for (const int c : std::as_const(m_picked))
            values << m_model->value(r, c);
        text += m_writer->row(values);
    }
    if (!write(text))
        return;
    m_rows += to - from;
    emit progressChanged();
    if (to >= m_model->rowCount()) {
        if (write(m_writer->end()))
            finish(State::Finished);
        return;
    }
    const quint64 generation = m_generation;
    QTimer::singleShot(0, this, [this, generation, to] {
        if (generation == m_generation)
            modelStep(to);
    });
}

bool DataExport::write(const QString &text)
{
    if (text.isEmpty())
        return true;
    if (!m_out || !m_encoder) {
        finish(State::Failed, tr("The file is closed."));
        return false;
    }
    const QByteArray bytes = m_encoder->encode(text);
    if (m_out->write(bytes) != bytes.size()) {
        finish(State::Failed, m_out->errorString());
        return false;
    }
    m_bytes += bytes.size();
    return true;
}

QString DataExport::sourceText() const
{
    QString text = m_table.isEmpty() ? m_statement : sourceSql();
    return text.simplified();
}

QStringList DataExport::encodings()
{
    QStringList out = QStringConverter::availableCodecs();
    out.removeAll(u"UTF-8"_s);
    std::ranges::sort(out, [](const QString &a, const QString &b) {
        return a.compare(b, Qt::CaseInsensitive) < 0;
    });
    out.prepend(u"UTF-8"_s);
    return out;
}

bool DataExport::fileExists(const QString &path)
{
    return !path.isEmpty() && QFileInfo::exists(path);
}

QString DataExport::defaultFolder()
{
    const QString documents = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    return documents.isEmpty() ? QDir::homePath() : documents;
}

QString DataExport::folderOf(const QString &path)
{
    return QFileInfo(path).absolutePath();
}

QString DataExport::fileNameOf(const QString &path)
{
    return QFileInfo(path).fileName();
}

QUrl DataExport::fileUrl(const QString &path)
{
    return QUrl::fromLocalFile(path);
}

void DataExport::cancel()
{
    if (isRunning())
        finish(State::Cancelled);
}

void DataExport::finish(State state, const QString &error)
{
    ++m_generation;
    if (m_job) {
        m_job->disconnect(this);
        delete m_job; // cancels the running statement
    }
    m_job = nullptr;
    if (m_out) {
        if (state == State::Finished && !m_out->commit()) {
            state = State::Failed;
            m_error = m_out->errorString();
        } else if (state != State::Finished) {
            m_out->cancelWriting(); // nothing is written
        }
        m_out.reset();
    }
    if (m_error.isEmpty())
        m_error = error;
    m_writer.reset();
    m_encoder.reset();
    release();
    m_state = state;
    m_finalElapsed = m_timer.isValid() ? m_timer.elapsed() : 0;
    emit progressChanged();
    if (state == State::Finished)
        emit finished();
}

void DataExport::release()
{
    if (m_worker)
        m_worker->disconnect(this);
    m_worker = nullptr;
    if (!m_tabId.isEmpty()) {
        if (Session *s = session())
            s->releaseTab(m_tabId);
        m_tabId.clear();
    }
}

} // namespace owl::app
