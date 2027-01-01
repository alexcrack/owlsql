// SPDX-License-Identifier: GPL-3.0-or-later
#include "historystore.h"

#include <QHash>
#include <QLoggingCategory>
#include <QRegularExpression>
#include <QSqlError>
#include <QSqlQuery>
#include <QThread>
#include <QTimer>

#include <atomic>

using namespace Qt::StringLiterals;

Q_STATIC_LOGGING_CATEGORY(lcHistory, "owlsql.history")

namespace owl::app {

namespace {

std::atomic<int> nextConnection{1};

// Stored in UTC, so text order is time order.
QString timestamp(const QDateTime &at)
{
    return at.toUTC().toString(Qt::ISODateWithMs);
}

QVariant nullable(const QString &text)
{
    return text.isEmpty() ? QVariant() : QVariant(text);
}

// NOT NULL text columns: a null QString would be bound as NULL.
QString required(const QString &value)
{
    return value.isNull() ? u""_s : value;
}

QVariant nullable(qint64 value)
{
    return value < 0 ? QVariant() : QVariant(value);
}

// The words of `text` as an FTS5 query: each a quoted prefix, all required. Empty when the text
// has no letters or digits (FTS5 would have nothing to match).
QString ftsQuery(const QString &text)
{
    static const QRegularExpression word(u"[\\p{L}\\p{N}_]+"_s);
    QStringList terms;
    for (const QRegularExpressionMatch &m : word.globalMatch(text))
        terms << u"\""_s + m.captured() + u"\"*"_s;
    return terms.join(u' ');
}

} // namespace

// Owns the writing connection; runs on the store's thread.
class HistoryStore::Writer : public QObject
{
public:
    explicit Writer(QString path)
        : m_path(std::move(path))
        , m_connection(u"owlsql-history-writer-%1"_s.arg(nextConnection++))
    { }

    // On the writer thread.
    void start(HistoryStore *store)
    {
        m_store = store;
        QSqlDatabase db = QSqlDatabase::addDatabase(u"QSQLITE"_s, m_connection);
        db.setDatabaseName(m_path);
        db.setConnectOptions(u"QSQLITE_BUSY_TIMEOUT=5000"_s);
        if (!db.open()) {
            qCWarning(lcHistory) << "Cannot open" << m_path << db.lastError().text();
            return;
        }
        QSqlQuery(db).exec(u"PRAGMA journal_mode = WAL"_s);
        m_batch = new QTimer(this);
        m_batch->setSingleShot(true);
        m_batch->setInterval(250);
        connect(m_batch, &QTimer::timeout, this, &Writer::commit);
    }

    void stop()
    {
        commit();
        delete m_batch; // timers die on their own thread
        m_batch = nullptr;
        {
            QSqlDatabase db = QSqlDatabase::database(m_connection, false);
            db.close();
        }
        QSqlDatabase::removeDatabase(m_connection);
    }

    void add(const Record &record)
    {
        m_pending.append(record);
        if (m_batch && !m_batch->isActive())
            m_batch->start();
    }

    void commit()
    {
        if (m_pending.isEmpty())
            return;
        QSqlDatabase db = QSqlDatabase::database(m_connection, false);
        if (!db.isOpen()) {
            m_pending.clear();
            return;
        }
        db.transaction();
        for (const Record &r : std::as_const(m_pending))
            write(db, r);
        if (!db.commit()) {
            qCWarning(lcHistory) << "Cannot save history:" << db.lastError().text();
            db.rollback();
            m_last.clear();
        }
        m_pending.clear();
        notify();
    }

    void run(const QString &sql, const QVariantList &values)
    {
        commit();
        QSqlQuery q(QSqlDatabase::database(m_connection, false));
        q.prepare(sql);
        for (const QVariant &v : values)
            q.addBindValue(v);
        if (!q.exec())
            qCWarning(lcHistory) << "History update failed:" << q.lastError().text();
        m_last.clear();
        notify();
    }

private:
    struct Last
    {
        qint64 id = 0;
        QString sql;
        QString source;
    };

    void notify()
    {
        QMetaObject::invokeMethod(m_store, &HistoryStore::changed, Qt::QueuedConnection);
    }

    // The newest entry of a session (from the database the first time).
    Last last(const QSqlDatabase &db, const QString &sessionId)
    {
        auto it = m_last.constFind(sessionId);
        if (it != m_last.cend())
            return *it;
        Last found;
        QSqlQuery q(db);
        q.prepare(u"SELECT id, sql, source FROM entry WHERE session_id IS ? "
                  u"ORDER BY id DESC LIMIT 1"_s);
        q.addBindValue(nullable(sessionId));
        if (q.exec() && q.next())
            found = {.id = q.value(0).toLongLong(),
                     .sql = q.value(1).toString(),
                     .source = q.value(2).toString()};
        m_last.insert(sessionId, found);
        return found;
    }

    void write(const QSqlDatabase &db, const Record &r)
    {
        const Last previous = last(db, r.sessionId);
        QSqlQuery q(db);
        if (previous.id != 0 && previous.sql == r.sql && previous.source == r.source) {
            q.prepare(u"UPDATE entry SET executed_at = ?, duration_ms = ?, row_count = ?, "
                      u"status = ?, error = ?, run_count = run_count + 1, session_name = ? "
                      u"WHERE id = ?"_s);
            q.addBindValue(timestamp(r.at));
            q.addBindValue(nullable(r.durationMs));
            q.addBindValue(nullable(r.rows));
            q.addBindValue(required(r.status));
            q.addBindValue(nullable(r.error));
            q.addBindValue(required(r.sessionName));
            q.addBindValue(previous.id);
            if (!q.exec())
                qCWarning(lcHistory) << "Cannot update history:" << q.lastError().text();
            return;
        }
        q.prepare(u"INSERT INTO entry (executed_at, session_id, session_name, driver_id, database, "
                  u"sql, duration_ms, row_count, status, error, source) "
                  u"VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)"_s);
        q.addBindValue(timestamp(r.at));
        q.addBindValue(nullable(r.sessionId));
        q.addBindValue(required(r.sessionName));
        q.addBindValue(required(r.driverId));
        q.addBindValue(nullable(r.database));
        q.addBindValue(r.sql);
        q.addBindValue(nullable(r.durationMs));
        q.addBindValue(nullable(r.rows));
        q.addBindValue(required(r.status));
        q.addBindValue(nullable(r.error));
        q.addBindValue(nullable(r.source));
        if (!q.exec()) {
            qCWarning(lcHistory) << "Cannot save history:" << q.lastError().text();
            return;
        }
        m_last.insert(r.sessionId,
                      {.id = q.lastInsertId().toLongLong(), .sql = r.sql, .source = r.source});
    }

    QString m_path;
    QString m_connection;
    HistoryStore *m_store = nullptr;
    QTimer *m_batch = nullptr;
    QList<Record> m_pending;
    QHash<QString, Last> m_last; // newest entry per session id
};

HistoryStore::HistoryStore(QObject *parent)
    : QObject(parent)
    , m_reader(u"owlsql-history-%1"_s.arg(nextConnection++))
{ }

HistoryStore::~HistoryStore()
{
    if (m_thread) {
        QMetaObject::invokeMethod(
            m_writer, [w = m_writer] { w->stop(); }, Qt::BlockingQueuedConnection);
        m_thread->quit();
        m_thread->wait();
        delete m_writer;
    }
    m_reader.close();
}

bool HistoryStore::open(const QString &path, const QString &backupsDir, QString *error)
{
    if (m_open)
        return true;
    if (!m_reader.open(path, backupsDir, AppDatabase::builtinMigrations(u"history"_s), error))
        return false;
    m_thread = new QThread(this);
    m_thread->setObjectName(u"history-writer"_s);
    m_writer = new Writer(path);
    m_writer->moveToThread(m_thread);
    m_thread->start();
    QMetaObject::invokeMethod(
        m_writer, [w = m_writer, this] { w->start(this); }, Qt::BlockingQueuedConnection);
    m_open = true;
    return true;
}

void HistoryStore::record(const Record &record)
{
    if (!m_open || record.sql.trimmed().isEmpty())
        return;
    QMetaObject::invokeMethod(
        m_writer, [w = m_writer, record] { w->add(record); }, Qt::QueuedConnection);
}

void HistoryStore::remove(qint64 id)
{
    if (!m_open)
        return;
    QMetaObject::invokeMethod(
        m_writer, [w = m_writer, id] { w->run(u"DELETE FROM entry WHERE id = ?"_s, {id}); },
        Qt::QueuedConnection);
}

void HistoryStore::clear()
{
    if (!m_open)
        return;
    QMetaObject::invokeMethod(
        m_writer, [w = m_writer] { w->run(u"DELETE FROM entry"_s, {}); }, Qt::QueuedConnection);
}

void HistoryStore::prune(int days)
{
    if (!m_open || days <= 0)
        return;
    const QString cutoff = timestamp(QDateTime::currentDateTime().addDays(-days));
    QMetaObject::invokeMethod(
        m_writer,
        [w = m_writer, cutoff] { w->run(u"DELETE FROM entry WHERE executed_at < ?"_s, {cutoff}); },
        Qt::QueuedConnection);
}

void HistoryStore::flush()
{
    if (m_open)
        QMetaObject::invokeMethod(
            m_writer, [w = m_writer] { w->commit(); }, Qt::BlockingQueuedConnection);
}

QList<HistoryStore::Entry> HistoryStore::search(const Query &query) const
{
    QList<Entry> entries;
    if (!m_open)
        return entries;
    QStringList where;
    QVariantList values;
    const QString text = query.text.trimmed();
    const QString fts = ftsQuery(text);
    if (!fts.isEmpty()) {
        where << u"e.id IN (SELECT rowid FROM entry_fts WHERE entry_fts MATCH ?)"_s;
        values << fts;
    } else if (!text.isEmpty()) {
        where << u"instr(lower(e.sql), lower(?)) > 0"_s;
        values << text;
    }
    if (!query.sessionId.isEmpty()) {
        where << u"e.session_id = ?"_s;
        values << query.sessionId;
    }
    if (query.errorsOnly)
        where << u"e.status = 'error'"_s;
    QString sql = u"SELECT e.id, e.executed_at, e.session_id, e.session_name, e.driver_id, "
                  u"e.database, e.sql, e.status, e.error, e.duration_ms, e.row_count, e.run_count, "
                  u"e.source "
                  u"FROM entry e"_s;
    if (!where.isEmpty())
        sql += u" WHERE "_s + where.join(u" AND "_s);
    sql += u" ORDER BY e.executed_at DESC, e.id DESC LIMIT ?"_s;
    values << qMax(1, query.limit);

    QSqlQuery q(m_reader.database());
    q.prepare(sql);
    for (const QVariant &v : std::as_const(values))
        q.addBindValue(v);
    if (!q.exec()) {
        qCWarning(lcHistory) << "History search failed:" << q.lastError().text();
        return entries;
    }
    while (q.next()) {
        Entry e;
        e.id = q.value(0).toLongLong();
        e.at = QDateTime::fromString(q.value(1).toString(), Qt::ISODateWithMs).toLocalTime();
        e.sessionId = q.value(2).toString();
        e.sessionName = q.value(3).toString();
        e.driverId = q.value(4).toString();
        e.database = q.value(5).toString();
        e.sql = q.value(6).toString();
        e.status = q.value(7).toString();
        e.error = q.value(8).toString();
        e.durationMs = q.value(9).isNull() ? -1 : q.value(9).toLongLong();
        e.rows = q.value(10).isNull() ? -1 : q.value(10).toLongLong();
        e.runCount = q.value(11).toInt();
        e.source = q.value(12).toString();
        entries.append(e);
    }
    return entries;
}

} // namespace owl::app
