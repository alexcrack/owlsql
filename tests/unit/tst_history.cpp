// SPDX-License-Identifier: GPL-3.0-or-later
// Query history (roadmap 1.13b, app-store.md §4): history.db, the writer, search, retention and
// the History panel's model.
#include "historymodel.h"
#include "historystore.h"

#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

using namespace Qt::StringLiterals;
using owl::app::HistoryModel;
using owl::app::HistoryStore;

namespace {

HistoryStore::Record ran(const QString &sql, const QString &session = u"s1"_s,
                         const QString &status = u"ok"_s,
                         const QDateTime &at = QDateTime::currentDateTime())
{
    HistoryStore::Record r;
    r.at = at;
    r.sessionId = session;
    r.sessionName = u"Session "_s + session;
    r.driverId = u"sqlite"_s;
    r.sql = sql;
    r.status = status;
    r.durationMs = 3;
    r.rows = 2;
    if (status == u"error")
        r.error = u"no such table"_s;
    return r;
}

HistoryStore::Query query(const QString &text = {}, const QString &sessionId = {},
                          bool errorsOnly = false, int limit = 500)
{
    HistoryStore::Query q;
    q.text = text;
    q.sessionId = sessionId;
    q.errorsOnly = errorsOnly;
    q.limit = limit;
    return q;
}

QStringList sqls(const QList<HistoryStore::Entry> &entries)
{
    QStringList out;
    for (const HistoryStore::Entry &e : entries)
        out << e.sql;
    return out;
}

} // namespace

class TestHistory : public QObject
{
    Q_OBJECT

    QTemporaryDir m_dir;

    QString path(const QString &name) const { return m_dir.filePath(name); }

private slots:
    void recordsAndSearches()
    {
        HistoryStore store;
        QString error;
        QVERIFY2(store.open(path(u"h1.db"_s), path(u"backups"_s), &error), qPrintable(error));
        QSignalSpy changed(&store, &HistoryStore::changed);
        const QDateTime base = QDateTime::currentDateTime().addSecs(-60);
        store.record(ran(u"SELECT * FROM customer WHERE id = 1"_s, u"s1"_s, u"ok"_s, base));
        store.record(ran(u"SELECT count(*) FROM orders"_s, u"s1"_s, u"ok"_s, base.addSecs(1)));
        store.record(ran(u"DELETE FROM missing"_s, u"s2"_s, u"error"_s, base.addSecs(2)));
        store.record(ran(u"   "_s));
        store.flush();
        QTRY_VERIFY(changed.count() > 0);

        QList<HistoryStore::Entry> all = store.search(query());
        QCOMPARE(sqls(all),
                 (QStringList{u"DELETE FROM missing"_s, u"SELECT count(*) FROM orders"_s,
                              u"SELECT * FROM customer WHERE id = 1"_s}));
        const HistoryStore::Entry &failed = all.first();
        QCOMPARE(failed.status, u"error"_s);
        QCOMPARE(failed.error, u"no such table"_s);
        QCOMPARE(failed.sessionName, u"Session s2"_s);
        QCOMPARE(failed.driverId, u"sqlite"_s);
        QCOMPARE(failed.durationMs, 3);
        QCOMPARE(failed.rows, 2);
        QCOMPARE(failed.runCount, 1);
        QCOMPARE(failed.at.toSecsSinceEpoch(), base.addSecs(2).toSecsSinceEpoch());

        // Words, prefixes, any order; punctuation-only text falls back to a substring.
        QCOMPARE(sqls(store.search(query(u"cust"_s))),
                 QStringList{u"SELECT * FROM customer WHERE id = 1"_s});
        QCOMPARE(store.search(query(u"orders count"_s)).size(), 1);
        QCOMPARE(store.search(query(u"nothing"_s)).size(), 0);
        QCOMPARE(store.search(query(u"(*)"_s)).size(), 1);
        QCOMPARE(store.search(query(u"\"quoted"_s)).size(), 0);
        QCOMPARE(store.search(query({}, u"s2"_s)).size(), 1);
        QCOMPARE(sqls(store.search(query({}, {}, true))), QStringList{u"DELETE FROM missing"_s});
        QCOMPARE(store.search(query({}, {}, false, 2)).size(), 2);
    }

    // The same statement again in the same session updates the entry; elsewhere it doesn't.
    void collapsesRepeats()
    {
        HistoryStore store;
        QString error;
        QVERIFY(store.open(path(u"h2.db"_s), path(u"backups"_s), &error));
        store.record(ran(u"SELECT 1"_s));
        store.record(ran(u"SELECT 1"_s, u"s1"_s, u"error"_s));
        store.record(ran(u"SELECT 1"_s, u"s2"_s));
        store.record(ran(u"SELECT 2"_s));
        store.record(ran(u"SELECT 1"_s));
        store.flush();
        const QList<HistoryStore::Entry> all = store.search(query());
        QCOMPARE(all.size(), 4);
        const auto s1First = std::ranges::find_if(all, [](const HistoryStore::Entry &e) {
            return e.sessionId == u"s1" && e.sql == u"SELECT 1" && e.runCount == 2;
        });
        QVERIFY(s1First != all.end());
        QCOMPARE(s1First->status, u"error"_s);
    }

    // A feature plugin's statement keeps its source; the user's same statement right after is an
    // entry of its own, not a repeat of the plugin's.
    void keepsSource()
    {
        HistoryStore store;
        QString error;
        QVERIFY(store.open(path(u"h-source.db"_s), path(u"backups"_s), &error));
        HistoryStore::Record killed = ran(u"KILL 42"_s);
        killed.source = u"Activity"_s;
        store.record(killed);
        store.record(killed);
        store.record(ran(u"KILL 42"_s));
        store.flush();
        const QList<HistoryStore::Entry> all = store.search(query());
        QCOMPARE(all.size(), 2);
        const auto plugin = std::ranges::find_if(
            all, [](const HistoryStore::Entry &e) { return e.source == u"Activity"; });
        QVERIFY(plugin != all.end());
        QCOMPARE(plugin->runCount, 2);
        QCOMPARE(std::ranges::count_if(
                     all, [](const HistoryStore::Entry &e) { return e.source.isEmpty(); }),
                 1);
    }

    void persistsAndCollapsesAcrossRestarts()
    {
        const QString file = path(u"h3.db"_s);
        QString error;
        {
            HistoryStore store;
            QVERIFY(store.open(file, path(u"backups"_s), &error));
            store.record(ran(u"SELECT now()"_s));
        } // the destructor writes what is pending
        HistoryStore store;
        QVERIFY(store.open(file, path(u"backups"_s), &error));
        QCOMPARE(store.search(query()).size(), 1);
        store.record(ran(u"SELECT now()"_s));
        store.flush();
        QCOMPARE(store.search(query()).first().runCount, 2);
    }

    void removesAndPrunes()
    {
        HistoryStore store;
        QString error;
        QVERIFY(store.open(path(u"h4.db"_s), path(u"backups"_s), &error));
        const QDateTime now = QDateTime::currentDateTime();
        store.record(ran(u"old one"_s, u"s1"_s, u"ok"_s, now.addDays(-100)));
        store.record(ran(u"recent"_s, u"s2"_s, u"ok"_s, now.addDays(-2)));
        store.record(ran(u"today"_s, u"s3"_s, u"ok"_s, now));
        store.flush();
        QCOMPARE(store.search(query()).size(), 3);

        store.prune(0); // 0 keeps everything
        store.prune(90);
        store.flush();
        QCOMPARE(sqls(store.search(query())), (QStringList{u"today"_s, u"recent"_s}));
        QCOMPARE(store.search(query(u"old"_s)).size(), 0); // gone from the index too

        store.remove(store.search(query()).first().id);
        store.flush();
        QCOMPARE(sqls(store.search(query())), QStringList{u"recent"_s});
        store.clear();
        store.flush();
        QVERIFY(store.search(query()).isEmpty());
        // A statement after clearing starts a new entry.
        store.record(ran(u"recent"_s, u"s2"_s));
        store.flush();
        QCOMPARE(store.search(query()).first().runCount, 1);
    }

    void modelRecordsUserStatements()
    {
        HistoryStore store;
        QString error;
        QVERIFY(store.open(path(u"h5.db"_s), path(u"backups"_s), &error));
        HistoryModel model(&store, nullptr, nullptr);
        QVERIFY(model.isAvailable());
        QCOMPARE(model.rowCount(), 0);

        owl::LogEvent event;
        event.id = 1;
        event.at = QDateTime::currentDateTime();
        event.sql = u"SELECT * FROM t\n"_s;
        event.durationMs = 5;
        event.rows = 9;
        model.logStatement(u"s1"_s, u"main"_s, event); // still running: ignored
        event.done = true;
        model.logStatement(u"s1"_s, u"main"_s, event);
        owl::LogEvent browse = event;
        browse.origin = owl::StatementOrigin::Browse;
        model.logStatement(u"s1"_s, u"main"_s, browse); // not the user's: ignored
        owl::LogEvent failed = event;
        failed.sql = u"SELEC 1"_s;
        owl::DbError e;
        e.message = u"syntax error"_s;
        failed.error = e;
        model.logStatement(u"s1"_s, u"tab:x"_s, failed);
        owl::LogEvent cancelled = event;
        cancelled.sql = u"SELECT pg_sleep(10)"_s;
        e.category = owl::DbError::Category::Cancelled;
        cancelled.error = e;
        model.logStatement(u"s1"_s, u"tab:x"_s, cancelled);
        store.flush();
        QTRY_COMPARE(model.rowCount(), 3);
        QCOMPARE(model.data(model.index(0), HistoryModel::StatusRole).toString(), u"cancelled"_s);
        QCOMPARE(model.data(model.index(1), HistoryModel::StatusRole).toString(), u"error"_s);
        QCOMPARE(model.data(model.index(1), HistoryModel::ErrorRole).toString(), u"syntax error"_s);
        QCOMPARE(model.data(model.index(2), HistoryModel::SqlRole).toString(),
                 u"SELECT * FROM t"_s);
        QCOMPARE(model.data(model.index(2), HistoryModel::RowsRole).toLongLong(), 9);
        QCOMPARE(model.entry(2).value(u"sessionId"_s).toString(), u"s1"_s);

        model.setErrorsOnly(true);
        QCOMPARE(model.rowCount(), 1);
        model.setErrorsOnly(false);
        model.setSearch(u"selec"_s);
        QCOMPARE(model.rowCount(), 3);
        model.setSearch(u"sleep"_s);
        QCOMPARE(model.rowCount(), 1);
        model.setSearch({});

        model.remove(0);
        QCOMPARE(model.rowCount(), 2);
        store.flush();
        QTRY_COMPARE(store.search(query()).size(), 2);
        model.clear();
        QCOMPARE(model.rowCount(), 0);
        store.flush();
        QVERIFY(store.search(query()).isEmpty());
    }

    void closedStoreRecordsNothing()
    {
        HistoryStore store;
        HistoryModel model(&store, nullptr, nullptr);
        QVERIFY(!model.isAvailable());
        store.record(ran(u"SELECT 1"_s));
        store.flush();
        QVERIFY(store.search(query()).isEmpty());
        model.reload();
        QCOMPARE(model.rowCount(), 0);
    }
};

QTEST_MAIN(TestHistory)
#include "tst_history.moc"
