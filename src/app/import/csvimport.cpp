// SPDX-License-Identifier: GPL-3.0-or-later
#include "import/csvimport.h"

#include "appcontext.h"
#include "owl/core/catalog.h"
#include "owl/core/connectionworker.h"
#include "owl/core/dialect.h"
#include "resultmodel.h"
#include "session.h"
#include "sessionmanager.h"

#include <QFile>

#include <algorithm>
#include <optional>

using namespace Qt::StringLiterals;

namespace owl::app {

namespace {

constexpr int MaxRowsPerStatement = 500;
constexpr qint64 SampleBytes = qint64{64} * 1024;

int g_imports = 0; // for the connections' ids

// A name as matched against a header: case, `_` and spaces ignored.
QString matchKey(const QString &name)
{
    QString out = name.trimmed().toLower();
    out.remove(u'_');
    out.remove(u' ');
    return out;
}

// A field's text as the column's value (the grid's paste rules, decision 105). MySQL's BOOLEAN is
// tinyint(1), an integer to the catalog: its boolean words become 1 / 0.
Value convert(const ColumnInfo &column, const QString &text)
{
    if (column.kind == ValueKind::Int
        && column.nativeType.startsWith(u"tinyint(1)"_s, Qt::CaseInsensitive)) {
        ColumnInfo asBool = column;
        asBool.kind = ValueKind::Bool;
        if (const Value b = ResultModel::parseInput(asBool, text); b.kind() == ValueKind::Bool)
            return Value::fromInt(b.toBool() ? 1 : 0);
    }
    return ResultModel::parseInput(column, text);
}

bool required(const ColumnDef &c)
{
    return !c.nullable && c.defaultExpr.isEmpty() && !c.autoIncrement && c.generatedExpr.isEmpty();
}

// A table column the INSERT names, and where its value comes from.
struct Target
{
    QString name;
    ColumnInfo info; // for the text → value conversion
    int source = CsvImport::Null; // a CSV column's index, or Null
};

} // namespace

// What the worker's task reports back.
struct CsvImport::Outcome
{
    State state = State::Finished;
    QString error;
    qint64 errorLine = 0;
    qint64 rows = 0;
    qint64 line = 0;
};

CsvImport::CsvImport(QObject *parent)
    : CsvImport(AppContext::current()->sessionManager(), parent)
{ }

CsvImport::CsvImport(SessionManager *sessions, QObject *parent)
    : QObject(parent)
    , m_sessions(sessions)
{ }

CsvImport::~CsvImport()
{
    if (m_cancel)
        m_cancel->store(true);
    release();
}

void CsvImport::setSessionId(const QString &id)
{
    if (id == m_sessionId)
        return;
    m_sessionId = id;
    emit targetChanged();
}

void CsvImport::setDatabase(const QString &database)
{
    if (database == m_database)
        return;
    m_database = database;
    emit targetChanged();
}

void CsvImport::setTable(const QVariantList &table)
{
    if (table == m_table)
        return;
    m_table = table;
    m_columns.clear();
    emit targetChanged();
    emit columnsChanged();
}

void CsvImport::setFile(const QString &file)
{
    if (file == m_file)
        return;
    m_file = file;
    emit fileChanged();
}

void CsvImport::setOptions(const QVariantMap &options)
{
    if (options == m_options)
        return;
    m_options = options;
    emit fileChanged();
}

void CsvImport::setMapping(const QVariantMap &mapping)
{
    if (mapping == m_mapping)
        return;
    m_mapping = mapping;
    emit mappingChanged();
}

void CsvImport::setDeleteFirst(bool on)
{
    if (on == m_deleteFirst)
        return;
    m_deleteFirst = on;
    emit mappingChanged();
}

qint64 CsvImport::elapsedMs() const
{
    return isRunning() && m_timer.isValid() ? m_timer.elapsed() : m_finalElapsed;
}

Session *CsvImport::session() const
{
    return m_sessions ? m_sessions->session(m_sessionId) : nullptr;
}

CsvFormat CsvImport::format() const
{
    CsvFormat f;
    const QString delimiter = m_options.value(u"delimiter"_s).toString();
    if (delimiter == u"tab"_s || delimiter == u"\t"_s)
        f.delimiter = u'\t';
    else if (!delimiter.isEmpty())
        f.delimiter = delimiter.at(0);
    if (const QString quote = m_options.value(u"quote"_s).toString(); !quote.isEmpty())
        f.quote = quote.at(0);
    if (const QString encoding = m_options.value(u"encoding"_s).toString(); !encoding.isEmpty())
        f.encoding = encoding;
    f.header = m_options.value(u"header"_s, true).toBool();
    f.skipLines = qMax(0, m_options.value(u"skipLines"_s).toInt());
    return f;
}

QVariantMap CsvImport::detect() const
{
    QFile in(m_file);
    if (!in.open(QIODevice::ReadOnly))
        return {};
    const CsvFormat f = CsvReader::detect(in.read(SampleBytes));
    return {{u"delimiter"_s, f.delimiter == u'\t' ? u"tab"_s : QString(f.delimiter)},
            {u"quote"_s, QString(f.quote)},
            {u"encoding"_s, f.encoding},
            {u"header"_s, f.header}};
}

QVariantMap CsvImport::preview(int rows)
{
    QVariantMap out;
    QFile in(m_file);
    QStringList columns;
    QVariantList records;
    QVariantList lines;
    QString error;
    if (!in.open(QIODevice::ReadOnly)) {
        error = tr("Can't read %1: %2").arg(m_file, in.errorString());
    } else {
        const CsvFormat f = format();
        CsvReader reader(&in, f);
        if (!reader.isValid())
            error = tr("Unknown encoding: %1").arg(f.encoding);
        QStringList fields;
        bool first = true;
        qsizetype width = 0;
        while (error.isEmpty() && records.size() < rows && reader.next(fields)) {
            if (fields.size() == 1 && fields.first().isEmpty())
                continue; // an empty line
            if (first && f.header) {
                first = false;
                columns = fields;
                continue;
            }
            first = false;
            width = qMax(width, fields.size());
            records << QVariant(fields);
            lines << reader.line();
        }
        if (error.isEmpty())
            error = reader.error();
        for (qsizetype i = columns.size(); i < width; ++i)
            columns << tr("Column %1").arg(i + 1);
    }
    if (columns != m_csvColumns) {
        m_csvColumns = columns;
        emit fileChanged();
    }
    out.insert(u"columns"_s, columns);
    out.insert(u"rows"_s, records);
    out.insert(u"lines"_s, lines);
    out.insert(u"error"_s, error);
    return out;
}

void CsvImport::loadTable()
{
    Session *s = session();
    ConnectionWorker *worker
        = s ? s->workerFor(ObjectPath::fromVariant(m_table).find(kind::Database)) : nullptr;
    if (!worker || m_table.isEmpty())
        return;
    QPointer<CsvImport> self(this);
    const ObjectPath path = ObjectPath::fromVariant(m_table);
    const QVariantList table = m_table;
    worker->runTask([self, worker, path, table](IConnection *c) {
        Result<TableDef> def = c->catalog().table(path);
        QVariantList columns;
        if (def) {
            for (const ColumnDef &col : std::as_const(def->columns)) {
                columns << QVariantMap{
                    {u"name"_s, col.name},
                    {u"type"_s, col.type},
                    {u"kind"_s, static_cast<int>(col.kind)},
                    {u"nullable"_s, col.nullable},
                    {u"hasDefault"_s, !col.defaultExpr.isEmpty() || col.autoIncrement},
                    {u"generated"_s, !col.generatedExpr.isEmpty()},
                    {u"required"_s, required(col)}};
            }
        }
        QMetaObject::invokeMethod(
            worker,
            [self, table, columns] {
                if (!self || self->m_table != table)
                    return;
                self->m_columns = columns;
                emit self->columnsChanged();
                if (self->m_mapping.isEmpty())
                    self->setMapping(self->autoMapping());
            },
            Qt::QueuedConnection);
    });
}

QVariantMap CsvImport::autoMapping() const
{
    QVariantMap out;
    QHash<QString, int> byName;
    for (int i = 0; i < m_csvColumns.size(); ++i)
        byName.insert(matchKey(m_csvColumns.at(i)), i);
    const bool header = format().header;
    int position = 0;
    for (const QVariant &v : m_columns) {
        const QVariantMap column = v.toMap();
        const QString name = column.value(u"name"_s).toString();
        int source = Default;
        if (column.value(u"generated"_s).toBool())
            source = Default;
        else if (header)
            source = byName.value(matchKey(name), Default);
        else if (position < m_csvColumns.size())
            source = position;
        ++position;
        out.insert(name, source);
    }
    return out;
}

QStringList CsvImport::problems() const
{
    QStringList out;
    bool any = false;
    for (const QVariant &v : m_columns) {
        const QVariantMap column = v.toMap();
        const QString name = column.value(u"name"_s).toString();
        const int source = m_mapping.value(name, static_cast<int>(Default)).toInt();
        if (source != Default)
            any = true;
        if (source == Default && column.value(u"required"_s).toBool())
            out << tr("%1 needs a value: it has no default and can't be NULL.").arg(name);
    }
    if (!any && !m_columns.isEmpty())
        out << tr("No column is imported.");
    return out;
}

bool CsvImport::convertible(const QString &column, const QString &text) const
{
    if (text.isEmpty() && m_options.value(u"emptyIsNull"_s, true).toBool())
        return true;
    if (const QString nullText = m_options.value(u"nullText"_s).toString();
        !nullText.isEmpty() && text == nullText)
        return true;
    for (const QVariant &v : m_columns) {
        const QVariantMap c = v.toMap();
        if (c.value(u"name"_s).toString() != column)
            continue;
        ColumnInfo info;
        info.kind = static_cast<ValueKind>(c.value(u"kind"_s).toInt());
        info.nativeType = c.value(u"type"_s).toString();
        switch (info.kind) {
        case ValueKind::Int:
        case ValueKind::UInt:
        case ValueKind::Double:
        case ValueKind::Decimal:
        case ValueKind::Bool:
        case ValueKind::Bytes:
            return convert(info, text).kind() != ValueKind::Text;
        default:
            return true;
        }
    }
    return true;
}

QString CsvImport::statementPreview() const
{
    const Session *s = session();
    if (!s || !s->driver() || m_table.isEmpty())
        return {};
    const IDialect &d = s->driver()->dialect();
    const bool dollar = s->driver()->id() == u"postgres"_s;
    QStringList names;
    QStringList marks;
    for (const QVariant &v : m_columns) {
        const QString name = v.toMap().value(u"name"_s).toString();
        if (m_mapping.value(name, static_cast<int>(Default)).toInt() == Default)
            continue;
        names << d.quoteIdentifier(name);
        marks << (dollar ? u"$%1"_s.arg(marks.size() + 1) : u"?"_s);
    }
    if (names.isEmpty())
        return {};
    return u"INSERT INTO %1 (%2) VALUES (%3)"_s.arg(
        d.qualifiedName(ObjectPath::fromVariant(m_table)), names.join(u", "_s),
        marks.join(u", "_s));
}

int CsvImport::rowsPerStatement(const QString &driverId, int columns)
{
    // Bound parameters per statement: SQLite's SQLITE_MAX_VARIABLE_NUMBER (since 3.32), the
    // PostgreSQL and MySQL protocols' 16-bit count.
    const int limit = driverId == u"sqlite"_s ? 32766 : 65535;
    return std::clamp(limit / qMax(1, columns), 1, MaxRowsPerStatement);
}

void CsvImport::start()
{
    if (isRunning())
        return;
    ++m_generation;
    m_rows = 0;
    m_line = 0;
    m_error.clear();
    m_errorLine = 0;
    m_finalElapsed = 0;
    m_state = State::Running;
    m_timer.start();
    emit progressChanged();

    Session *s = session();
    if (!s || s->state() != Session::State::Connected || !s->driver()) {
        finish(State::Failed, tr("Not connected."));
        return;
    }
    if (m_table.isEmpty()) {
        finish(State::Failed, tr("No table to import into."));
        return;
    }
    if (m_file.isEmpty()) {
        finish(State::Failed, tr("Choose a file to import."));
        return;
    }
    if (const CsvFormat f = format(); !CsvReader(nullptr, f).isValid()) {
        finish(State::Failed, tr("Unknown encoding: %1").arg(f.encoding));
        return;
    }
    const bool multiple = s->driver()->capabilities().has(Capability::MultipleDatabases);
    m_tabId = u"import:%1"_s.arg(++g_imports);
    ConnectionWorker *worker = s->workerForTab(m_tabId, multiple ? m_database : QString());
    if (!worker) {
        finish(State::Failed, tr("Not connected."));
        return;
    }
    m_worker = worker;
    connect(worker, &QObject::destroyed, this, [this] {
        if (isRunning())
            finish(State::Failed, tr("The connection was closed."));
    });

    m_cancel = std::make_shared<std::atomic_bool>(false);
    const std::shared_ptr<std::atomic_bool> cancelled = m_cancel;
    const IDialect &dialect = s->driver()->dialect();
    const QString driverId = s->driver()->id();
    const bool dollar = driverId == u"postgres"_s; // $1, else ?
    const ObjectPath path = ObjectPath::fromVariant(m_table);
    const QString table = dialect.qualifiedName(path);
    const QString begin = dialect.beginTransactionSql();
    const QString deleteSql = m_deleteFirst ? u"DELETE FROM "_s + table : QString();
    const QVariantMap mapping = m_mapping;
    const CsvFormat csv = format();
    const QString nullText = m_options.value(u"nullText"_s).toString();
    const bool emptyIsNull = m_options.value(u"emptyIsNull"_s, true).toBool();
    const QString file = m_file;
    ExecOptions options = s->defaultExecOptions();
    options.readOnly = false;
    const int generation = m_generation;
    QPointer<CsvImport> self(this);
    // Reports to this thread through the worker (it lives here).
    const auto report = [self, worker, generation](const Outcome &o, bool done) {
        QMetaObject::invokeMethod(
            worker,
            [self, generation, o, done] {
                if (!self || self->m_generation != generation || !self->isRunning())
                    return;
                self->m_rows = o.rows;
                self->m_line = o.line;
                if (done)
                    self->finish(o.state, o.error, o.errorLine);
                else
                    emit self->progressChanged();
            },
            Qt::QueuedConnection);
    };
    // The quoted list of names for the dialect, for the task (the dialect is thread-safe).
    const IDialect *dia = &dialect;

    worker->runTask([=](IConnection *c) {
        Outcome o;
        const auto fail = [&](const QString &error, qint64 line = 0) {
            o.state = State::Failed;
            o.error = error;
            o.errorLine = line;
        };
        const auto exec = [&](const QString &sql, const QList<Value> &params,
                              StatementOrigin origin) -> std::optional<DbError> {
            Result<std::unique_ptr<IResultCursor>> r
                = c->execute({.sql = sql, .params = params, .origin = origin}, options);
            if (!r)
                return r.error();
            (*r)->close();
            return std::nullopt;
        };

        // The columns written, in the table's order.
        Result<TableDef> def = c->catalog().table(path);
        if (!def) {
            fail(def.error().message);
            report(o, true);
            return;
        }
        QList<Target> targets;
        for (const ColumnDef &col : std::as_const(def->columns)) {
            const int source = mapping.value(col.name, static_cast<int>(Default)).toInt();
            if (source == Default) {
                if (required(col)) {
                    fail(
                        tr("%1 needs a value: it has no default and can't be NULL.").arg(col.name));
                    report(o, true);
                    return;
                }
                continue;
            }
            Target t;
            t.name = col.name;
            t.info.name = col.name;
            t.info.kind = col.kind;
            t.info.nativeType = col.type;
            t.source = source;
            targets << t;
        }
        if (targets.isEmpty()) {
            fail(tr("No column is imported."));
            report(o, true);
            return;
        }

        QFile in(file);
        if (!in.open(QIODevice::ReadOnly)) {
            fail(tr("Can't read %1: %2").arg(file, in.errorString()));
            report(o, true);
            return;
        }
        CsvReader reader(&in, csv);

        QStringList names;
        for (const Target &t : std::as_const(targets))
            names << dia->quoteIdentifier(t.name);
        const QString head = u"INSERT INTO %1 (%2) VALUES "_s.arg(table, names.join(u", "_s));
        const int perStatement = rowsPerStatement(driverId, static_cast<int>(targets.size()));
        const auto insertSql = [&](qsizetype rows) {
            QStringList tuples;
            int n = 0;
            for (qsizetype r = 0; r < rows; ++r) {
                QStringList marks;
                for (qsizetype i = 0; i < targets.size(); ++i)
                    marks << (dollar ? u"$%1"_s.arg(++n) : u"?"_s);
                tuples << u'(' + marks.join(u", "_s) + u')';
            }
            return head + tuples.join(u", "_s);
        };
        QString fullSql; // for full batches, built once

        if (const auto e = exec(begin, {}, StatementOrigin::Internal)) {
            fail(e->message);
            report(o, true);
            return;
        }
        const auto rollback = [&] {
            exec(u"ROLLBACK"_s, {}, StatementOrigin::Internal);
        };
        if (!deleteSql.isEmpty()) {
            if (const auto e = exec(deleteSql, {}, StatementOrigin::User)) {
                rollback();
                fail(e->message);
                report(o, true);
                return;
            }
        }

        QList<Value> params;
        QList<qint64> lines; // of the batch's rows
        const QString savepoint = u"owl_import"_s;
        // Writes the batch; false (and `o` failed) when it can't.
        const auto flush = [&]() -> bool {
            if (lines.isEmpty())
                return true;
            const qsizetype rows = lines.size();
            if (rows == perStatement && fullSql.isEmpty())
                fullSql = insertSql(rows);
            const QString sql = rows == perStatement ? fullSql : insertSql(rows);
            if (const auto e = exec(u"SAVEPOINT "_s + savepoint, {}, StatementOrigin::Internal)) {
                fail(e->message);
                return false;
            }
            if (const auto e = exec(sql, params, StatementOrigin::Internal)) {
                // Which row: each on its own, until one fails.
                exec(u"ROLLBACK TO SAVEPOINT "_s + savepoint, {}, StatementOrigin::Internal);
                const QString one = insertSql(1);
                const qsizetype width = targets.size();
                for (qsizetype r = 0; r < rows; ++r) {
                    if (const auto rowError
                        = exec(one, params.mid(r * width, width), StatementOrigin::Internal)) {
                        fail(tr("Line %1: %2").arg(lines.at(r)).arg(rowError->message),
                             lines.at(r));
                        return false;
                    }
                }
                fail(e->message, lines.first());
                return false;
            }
            if (const auto e
                = exec(u"RELEASE SAVEPOINT "_s + savepoint, {}, StatementOrigin::Internal)) {
                fail(e->message);
                return false;
            }
            o.rows += rows;
            params.clear();
            lines.clear();
            report(o, false);
            return true;
        };

        QStringList fields;
        bool headerSkipped = !csv.header;
        bool ok = true;
        while (ok && reader.next(fields)) {
            o.line = reader.line();
            if (fields.size() == 1 && fields.first().isEmpty())
                continue; // an empty line
            if (!headerSkipped) {
                headerSkipped = true;
                continue;
            }
            for (const Target &t : std::as_const(targets)) {
                if (t.source == Null) {
                    params << Value::null();
                    continue;
                }
                if (t.source >= fields.size()) {
                    fail(tr("Line %1 has %n field(s); %2 is read from field %3.", "",
                            static_cast<int>(fields.size()))
                             .arg(reader.line())
                             .arg(t.name)
                             .arg(t.source + 1),
                         reader.line());
                    ok = false;
                    break;
                }
                const QString &text = fields.at(t.source);
                if ((emptyIsNull && text.isEmpty()) || (!nullText.isEmpty() && text == nullText))
                    params << Value::null();
                else
                    params << convert(t.info, text);
            }
            if (!ok)
                break;
            lines << reader.line();
            if (lines.size() >= perStatement) {
                if (cancelled->load()) {
                    o.state = State::Cancelled;
                    ok = false;
                    break;
                }
                ok = flush();
            }
        }
        if (ok && !reader.error().isEmpty()) {
            fail(reader.error(), reader.line());
            ok = false;
        }
        if (ok && cancelled->load()) {
            o.state = State::Cancelled;
            ok = false;
        }
        if (ok)
            ok = flush();
        if (ok) {
            if (const auto e = exec(u"COMMIT"_s, {}, StatementOrigin::Internal)) {
                fail(e->message);
                rollback();
            }
        } else {
            rollback();
        }
        if (o.state != State::Finished)
            o.rows = 0; // rolled back: nothing kept
        report(o, true);
    });
}

void CsvImport::cancel()
{
    if (!isRunning())
        return;
    if (m_cancel)
        m_cancel->store(true);
}

void CsvImport::finish(State state, const QString &error, qint64 errorLine)
{
    ++m_generation;
    m_cancel.reset();
    m_error = error;
    m_errorLine = errorLine;
    release();
    m_state = state;
    m_finalElapsed = m_timer.isValid() ? m_timer.elapsed() : 0;
    emit progressChanged();
    if (state == State::Finished)
        emit finished();
}

void CsvImport::release()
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
