// SPDX-License-Identifier: GPL-3.0-or-later
// The Log panel's model (roadmap 1.13a, driver-api.md §8): entries, updates, filters, capacity.
#include "logmodel.h"

#include <QClipboard>
#include <QGuiApplication>
#include <QSignalSpy>
#include <QTest>

using namespace Qt::StringLiterals;
using owl::app::LogModel;

namespace {

owl::LogEvent started(quint64 id, const QString &sql,
                      owl::StatementOrigin origin = owl::StatementOrigin::User)
{
    owl::LogEvent e;
    e.id = id;
    e.at = QDateTime::currentDateTime();
    e.sql = sql;
    e.origin = origin;
    return e;
}

owl::LogEvent finished(owl::LogEvent e, qint64 rows, const QString &error = {})
{
    e.done = true;
    e.durationMs = 4;
    e.rows = rows;
    if (!error.isEmpty()) {
        owl::DbError d;
        d.message = error;
        e.error = d;
    }
    return e;
}

QVariant at(const LogModel &log, int row, LogModel::Role role)
{
    return log.data(log.index(row), role);
}

} // namespace

class TestLog : public QObject
{
    Q_OBJECT

private slots:
    void statementsStartAndFinish()
    {
        LogModel log(nullptr);
        const owl::LogEvent select = started(1, u"SELECT *\n  FROM t"_s);
        log.logStatement(u"s1"_s, u"main"_s, select);
        QCOMPARE(log.rowCount(), 1);
        QCOMPARE(at(log, 0, LogModel::StatusRole).toString(), u"running"_s);
        QCOMPARE(at(log, 0, LogModel::SqlLineRole).toString(), u"SELECT * FROM t"_s);
        QCOMPARE(at(log, 0, LogModel::SqlRole).toString(), u"SELECT *\n  FROM t"_s);
        QCOMPARE(at(log, 0, LogModel::KindRole).toString(), u"user"_s);
        QCOMPARE(at(log, 0, LogModel::ConnectionRole).toString(), u"main"_s);

        QSignalSpy changed(&log, &LogModel::dataChanged);
        log.logStatement(u"s1"_s, u"main"_s, finished(select, 12));
        QCOMPARE(log.rowCount(), 1);
        QCOMPARE(changed.count(), 1);
        QCOMPARE(at(log, 0, LogModel::StatusRole).toString(), u"ok"_s);
        QCOMPARE(at(log, 0, LogModel::RowsRole).toLongLong(), 12);
        QCOMPARE(at(log, 0, LogModel::DurationRole).toLongLong(), 4);

        const owl::LogEvent bad = started(2, u"SELEC 1"_s);
        log.logStatement(u"s1"_s, u"main"_s, bad);
        log.logStatement(u"s1"_s, u"main"_s, finished(bad, 0, u"syntax error"_s));
        QCOMPARE(at(log, 1, LogModel::StatusRole).toString(), u"error"_s);
        QCOMPARE(at(log, 1, LogModel::ErrorRole).toString(), u"syntax error"_s);

        owl::ServerMessage warning;
        warning.severity = owl::ServerMessage::Severity::Warning;
        warning.text = u"Data truncated"_s;
        log.logNotice(u"s1"_s, u"tab:x"_s, warning);
        QCOMPARE(at(log, 2, LogModel::KindRole).toString(), u"notice"_s);
        QCOMPARE(at(log, 2, LogModel::StatusRole).toString(), u"warning"_s);
        QCOMPARE(log.entry(0).value(u"sql"_s).toString(), u"SELECT *\n  FROM t"_s);
        QCOMPARE(log.entry(0).value(u"sessionId"_s).toString(), u"s1"_s);
    }

    void filters()
    {
        LogModel log(nullptr);
        log.logStatement(u"a"_s, u"main"_s, finished(started(1, u"select user"_s), 1));
        log.logStatement(u"a"_s, u"main"_s,
                         finished(started(2, u"select page"_s, owl::StatementOrigin::Browse), 40));
        log.logStatement(u"b"_s, u"main"_s,
                         finished(started(3, u"pg_catalog"_s, owl::StatementOrigin::Internal), 9));
        const owl::LogEvent failing = started(4, u"select broken"_s);
        log.logStatement(u"b"_s, u"main"_s, failing);
        owl::ServerMessage notice;
        notice.text = u"relation exists, skipping"_s;
        log.logNotice(u"b"_s, u"main"_s, notice);
        QCOMPARE(log.rowCount(), 5);
        QCOMPARE(log.total(), 5);

        log.setShowInternal(false);
        QCOMPARE(log.rowCount(), 4);
        log.setShowBrowse(false);
        log.setShowNotices(false);
        QCOMPARE(log.rowCount(), 2);
        log.setSearch(u"BROKEN"_s);
        QCOMPARE(log.rowCount(), 1);
        log.setSearch({});

        // Errors only: an entry that fails later appears in place.
        log.setErrorsOnly(true);
        QCOMPARE(log.rowCount(), 0);
        log.logStatement(u"b"_s, u"main"_s, finished(failing, 0, u"no such column"_s));
        QCOMPARE(log.rowCount(), 1);
        QCOMPARE(at(log, 0, LogModel::SqlRole).toString(), u"select broken"_s);

        log.setErrorsOnly(false);
        log.setShowInternal(true);
        log.setShowBrowse(true);
        log.setShowNotices(true);
        QCOMPARE(log.rowCount(), 5);
        QCOMPARE(log.total(), 5);
    }

    void capacityDropsTheOldest()
    {
        LogModel log(nullptr);
        log.setCapacity(3);
        const owl::LogEvent first = started(1, u"one"_s);
        log.logStatement(u"a"_s, u"main"_s, first);
        for (quint64 id = 2; id <= 5; ++id)
            log.logStatement(u"a"_s, u"main"_s,
                             finished(started(id, u"n"_s + QString::number(id)), 1));
        QCOMPARE(log.total(), 3);
        QCOMPARE(log.rowCount(), 3);
        QCOMPARE(at(log, 0, LogModel::SqlRole).toString(), u"n3"_s);
        // The dropped statement's end is ignored.
        log.logStatement(u"a"_s, u"main"_s, finished(first, 1));
        QCOMPARE(log.total(), 3);

        log.setShowUser(false);
        QCOMPARE(log.rowCount(), 0);
        log.logStatement(u"a"_s, u"main"_s, finished(started(9, u"hidden"_s), 1));
        QCOMPARE(log.total(), 3);
        log.setShowUser(true);
        QCOMPARE(at(log, 2, LogModel::SqlRole).toString(), u"hidden"_s);

        log.clear();
        QCOMPARE(log.total(), 0);
        QCOMPARE(log.rowCount(), 0);
        log.logStatement(u"a"_s, u"main"_s, finished(started(10, u"after"_s), 1));
        QCOMPARE(at(log, 0, LogModel::SqlRole).toString(), u"after"_s);
    }

    void copiesTheStatement()
    {
        LogModel log(nullptr);
        log.logStatement(u"a"_s, u"main"_s, finished(started(1, u"SELECT 42"_s), 1));
        log.copySql(0);
        QCOMPARE(QGuiApplication::clipboard()->text(), u"SELECT 42"_s);
    }
};

QTEST_MAIN(TestLog)
#include "tst_log.moc"
