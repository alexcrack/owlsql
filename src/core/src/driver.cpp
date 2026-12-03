// SPDX-License-Identifier: GPL-3.0-or-later
#include "owl/core/driver.h"

#include <QElapsedTimer>

#include <atomic>

namespace owl {

namespace {

std::atomic<quint64> nextStatementId{1};

// Wraps a driver's cursor to tell the observer when the statement is over: how long the driver
// worked on it and how many rows were read.
class ObservedCursor final : public IResultCursor
{
public:
    ObservedCursor(std::unique_ptr<IResultCursor> cursor,
                   std::shared_ptr<IStatementObserver> observer, quint64 id, qint64 elapsedNs)
        : m_cursor(std::move(cursor))
        , m_observer(std::move(observer))
        , m_id(id)
        , m_elapsedNs(elapsedNs)
    { }

    ~ObservedCursor() override { report(nullptr); }

    ObservedCursor(const ObservedCursor &) = delete;
    ObservedCursor &operator=(const ObservedCursor &) = delete;
    ObservedCursor(ObservedCursor &&) = delete;
    ObservedCursor &operator=(ObservedCursor &&) = delete;

    QList<ColumnInfo> columns() const override { return m_cursor->columns(); }

    Result<RowBatch> fetch(qsizetype maxRows) override
    {
        QElapsedTimer timer;
        timer.start();
        Result<RowBatch> batch = m_cursor->fetch(maxRows);
        m_elapsedNs += timer.nsecsElapsed();
        if (!batch) {
            const DbError &error = batch.error();
            report(&error);
        } else {
            m_rows += batch->rowCount();
        }
        return batch;
    }

    bool atEnd() const override { return m_cursor->atEnd(); }
    qint64 affectedRows() const override { return m_cursor->affectedRows(); }
    std::optional<Value> lastInsertId() const override { return m_cursor->lastInsertId(); }

    bool nextResult() override
    {
        const qint64 affected = m_cursor->affectedRows();
        QElapsedTimer timer;
        timer.start();
        const bool next = m_cursor->nextResult();
        m_elapsedNs += timer.nsecsElapsed();
        if (next && affected >= 0)
            m_earlierAffected = qMax<qint64>(m_earlierAffected, 0) + affected;
        return next;
    }

    void close() override
    {
        if (m_reported) {
            m_cursor->close();
            return;
        }
        const qint64 affected = totalAffected();
        QElapsedTimer timer;
        timer.start();
        m_cursor->close();
        m_elapsedNs += timer.nsecsElapsed();
        finish(affected, nullptr);
    }

private:
    // Affected rows of all results so far (-1: none reported any).
    qint64 totalAffected() const
    {
        const qint64 current = m_cursor->affectedRows();
        if (current < 0)
            return m_earlierAffected;
        return qMax<qint64>(m_earlierAffected, 0) + current;
    }

    void report(const DbError *error)
    {
        if (!m_reported)
            finish(totalAffected(), error);
    }

    void finish(qint64 affected, const DbError *error)
    {
        m_reported = true;
        m_observer->statementFinished(m_id, m_elapsedNs / 1'000'000, m_rows, affected, error);
    }

    std::unique_ptr<IResultCursor> m_cursor;
    std::shared_ptr<IStatementObserver> m_observer;
    quint64 m_id;
    qint64 m_elapsedNs;
    qint64 m_rows = 0;
    qint64 m_earlierAffected = -1;
    bool m_reported = false;
};

} // namespace

Result<std::unique_ptr<IResultCursor>> IConnection::execute(const Statement &statement,
                                                            const ExecOptions &options)
{
    if (!m_observer)
        return doExecute(statement, options);
    std::shared_ptr<IStatementObserver> observer = m_observer; // doExecute may replace it
    const quint64 id = nextStatementId++;
    observer->statementStarted(id, statement);
    QElapsedTimer timer;
    timer.start();
    Result<std::unique_ptr<IResultCursor>> cursor = doExecute(statement, options);
    if (!cursor) {
        const DbError &error = cursor.error();
        observer->statementFinished(id, timer.elapsed(), 0, -1, &error);
        return cursor;
    }
    return std::unique_ptr<IResultCursor>(std::make_unique<ObservedCursor>(
        std::move(*cursor), std::move(observer), id, timer.nsecsElapsed()));
}

} // namespace owl
