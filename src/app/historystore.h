// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "appdatabase.h"

#include <QDateTime>
#include <QObject>

class QThread;

namespace owl::app {

// history.db (app-store.md §4, decisions 037, 083, 199): the statements the user ran, searchable
// with FTS5. Writes — record(), remove(), clear(), prune() — go to a writer thread with its own
// connection and are committed in batches, so recording never blocks the UI; search() reads on
// the calling (main) thread through WAL. An identical statement run again right after in the
// same session updates the previous entry (run count, last time and outcome) instead of adding
// one.
class HistoryStore : public QObject
{
    Q_OBJECT

public:
    struct Record
    {
        QDateTime at;
        QString sessionId;
        QString sessionName;
        QString driverId;
        QString database;
        QString sql;
        QString status; // "ok" | "error" | "cancelled"
        QString error;
        qint64 durationMs = -1;
        qint64 rows = -1;
        QString source; // a feature plugin's name when it ran the statement; empty: the user
    };

    struct Entry
    {
        qint64 id = 0;
        QDateTime at; // the last run, local time
        QString sessionId;
        QString sessionName;
        QString driverId;
        QString database;
        QString sql;
        QString status;
        QString error;
        qint64 durationMs = -1;
        qint64 rows = -1;
        int runCount = 1;
        QString source;
    };

    struct Query
    {
        QString text; // words the SQL contains (prefixes); empty: everything
        QString sessionId; // empty: all sessions
        bool errorsOnly = false;
        int limit = 500;
    };

    explicit HistoryStore(QObject *parent = nullptr);
    // Writes what is pending and stops the writer.
    ~HistoryStore() override;

    // Opens (creating and migrating) the database and starts the writer. On failure returns
    // false with *error; the store then records nothing.
    bool open(const QString &path, const QString &backupsDir, QString *error);
    bool isOpen() const { return m_open; }

    void record(const Record &record);
    void remove(qint64 id);
    void clear();
    // Deletes entries last run more than `days` days ago (nothing when days <= 0).
    void prune(int days);
    // Blocks until everything handed to the writer so far is committed (tests, shutdown).
    void flush();

    // Newest first.
    QList<Entry> search(const Query &query) const;

signals:
    // The writer committed something: searches may return more (or less).
    void changed();

private:
    class Writer;

    AppDatabase m_reader;
    QThread *m_thread = nullptr;
    Writer *m_writer = nullptr; // lives on m_thread
    bool m_open = false;
};

} // namespace owl::app
