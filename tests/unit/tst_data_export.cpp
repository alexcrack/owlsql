// SPDX-License-Identifier: GPL-3.0-or-later
// Export (specs/export-import.md §3, slice a1) over a real SQLite session: a table with its
// filter and sort, every row, values whole; a query run again; a grid's rows; Cancel and
// failures leaving no file; the connection released.
#include "appdatabase.h"
#include "export/dataexport.h"
#include "owl/core/driverregistry.h"
#include "resultmodel.h"
#include "secretstore.h"
#include "session.h"
#include "sessionmanager.h"
#include "sessionstore.h"
#include "sqlitedriver.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QTest>

using namespace Qt::StringLiterals;
using namespace owl;
using namespace owl::app;

class TestDataExport : public QObject
{
    Q_OBJECT

    static constexpr int Items = 2500;
    static constexpr int BigSize = 100000; // over the grid's 64 KB preview limit

    QTemporaryDir m_dir;
    QString m_dbFile;
    std::unique_ptr<AppDatabase> m_db;
    std::unique_ptr<SessionStore> m_store;
    DriverRegistry m_drivers;
    MemorySecretStore m_secrets;
    std::unique_ptr<SessionManager> m_manager;
    QString m_sessionId;

    std::unique_ptr<DataExport> exporter(const QString &file)
    {
        auto e = std::make_unique<DataExport>(m_manager.get());
        e->setSessionId(m_sessionId);
        e->setFile(m_dir.filePath(file));
        return e;
    }

    static bool done(const DataExport &e)
    {
        return QTest::qWaitFor([&] { return !e.isRunning(); }, 20000);
    }

    QByteArray contents(const QString &file) const
    {
        QFile f(m_dir.filePath(file));
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    }

    static QVariantList itemPath()
    {
        return {QVariantMap{{u"kind"_s, u"database"_s}, {u"name"_s, u"main"_s}},
                QVariantMap{{u"kind"_s, u"table"_s}, {u"name"_s, u"item"_s}}};
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_drivers.add(std::make_shared<sqlite::SqliteDriver>()));
        m_dbFile = m_dir.filePath(u"shop.db"_s);
        {
            QSqlDatabase db = QSqlDatabase::addDatabase(u"QSQLITE"_s, u"target"_s);
            db.setDatabaseName(m_dbFile);
            QVERIFY(db.open());
            QSqlQuery q(db);
            QVERIFY(q.exec(u"CREATE TABLE item (id INTEGER PRIMARY KEY, name TEXT, note TEXT)"_s));
            QVERIFY(
                q.exec(u"WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n "
                       u"WHERE i < %1) INSERT INTO item SELECT i, 'item ' || i, NULL FROM n"_s.arg(
                           Items)));
            QVERIFY(q.exec(u"UPDATE item SET note = 'say \"hi\", ok' WHERE id = 2"_s));
            QVERIFY(q.exec(
                u"UPDATE item SET note = printf('%.*c', %1, 'x') WHERE id = 3"_s.arg(BigSize)));
        }
        QSqlDatabase::removeDatabase(u"target"_s);

        m_db = std::make_unique<AppDatabase>(u"export"_s);
        QString error;
        QVERIFY(m_db->open(m_dir.filePath(u"owlsql.db"_s), m_dir.filePath(u"backups"_s), &error));
        m_store = std::make_unique<SessionStore>(m_db->database());
        m_manager = std::make_unique<SessionManager>(m_store.get(), &m_drivers, &m_secrets);
        QVariantMap d = m_manager->newDraft(u"sqlite"_s);
        d.insert(u"name"_s, u"shop"_s);
        QVariantMap values = d.value(u"values"_s).toMap();
        values.insert(u"database"_s, m_dbFile);
        d.insert(u"values"_s, values);
        m_sessionId = m_manager->save(d).value(u"id"_s).toString();
        QVERIFY(!m_sessionId.isEmpty());
    }

    void init()
    {
        m_manager->open(m_sessionId);
        QTRY_COMPARE(m_manager->state(m_sessionId), u"connected"_s);
    }

    void cleanup() { m_manager->close(m_sessionId); }

    // An object tab's rows: its filter and sort, columns picked and ordered, every row (more
    // than one batch), the long value whole; the connection closed after.
    void table()
    {
        const auto e = exporter(u"items.csv"_s);
        e->setTable(itemPath());
        e->setWhere(u"id > 1"_s);
        e->setOrderBy({QVariantMap{{u"column"_s, u"id"_s}, {u"descending"_s, true}}});
        e->setColumns({u"note"_s, u"id"_s});
        e->setFormat(u"csv"_s);
        e->setOptions({{u"lineEnd"_s, u"lf"_s}});
        QCOMPARE(e->sourceSql(),
                 u"SELECT * FROM \"main\".\"item\" WHERE id > 1 ORDER BY \"id\" DESC"_s);
        QSignalSpy finished(e.get(), &DataExport::finished);
        e->start();
        QVERIFY(e->isRunning());
        const QString connection = e->connectionId();
        QVERIFY(!connection.isEmpty());
        QVERIFY(done(*e));
        QCOMPARE(e->state(), DataExport::State::Finished);
        QCOMPARE(finished.size(), 1);
        QVERIFY(e->error().isEmpty());
        QCOMPARE(e->rows(), Items - 1);

        const QByteArray file = contents(u"items.csv"_s);
        QCOMPARE(e->bytes(), file.size());
        const QList<QByteArray> lines = file.split('\n');
        QCOMPARE(lines.size(), Items + 1); // header, rows, the empty piece after the last \n
        QCOMPARE(lines.at(0), "note,id");
        QCOMPARE(lines.at(1), ",2500");
        QCOMPARE(lines.at(Items - 2), "x" + QByteArray(BigSize - 1, 'x') + ",3");
        QCOMPARE(lines.at(Items - 1), "\"say \"\"hi\"\", ok\",2");
        QVERIFY(!m_manager->session(m_sessionId)->tabWorker(connection));
    }

    // A query result run again with its parameters, as JSON; only the first result.
    void statement()
    {
        const auto e = exporter(u"result.json"_s);
        e->setStatement(u"SELECT id, name FROM item WHERE id <= ? ORDER BY id"_s);
        e->setParams({QVariantMap{{u"value"_s, u"3"_s}, {u"isNull"_s, false}}});
        e->setFormat(u"json"_s);
        e->start();
        QVERIFY(done(*e));
        QCOMPARE(e->state(), DataExport::State::Finished);
        QCOMPARE(e->rows(), 3);
        const QJsonArray rows = QJsonDocument::fromJson(contents(u"result.json"_s)).array();
        QCOMPARE(rows.size(), 3);
        QCOMPARE(rows.at(2).toObject().value(u"name"_s).toString(), u"item 3"_s);
        QCOMPARE(rows.at(2).toObject().value(u"id"_s).toInteger(), 3);
    }

    // SQL INSERT of a table, its CREATE TABLE first, in batches; JSON Lines; a BOM.
    void formats()
    {
        const auto sql = exporter(u"items.sql"_s);
        sql->setTable(itemPath());
        sql->setWhere(u"id <= 3"_s);
        sql->setColumns({u"id"_s, u"name"_s});
        sql->setFormat(u"sql"_s);
        sql->setOptions({{u"createTable"_s, true}, {u"rowsPerStatement"_s, 2}});
        sql->start();
        QVERIFY(done(*sql));
        QCOMPARE(sql->state(), DataExport::State::Finished);
        const QString text = QString::fromUtf8(contents(u"items.sql"_s));
        QVERIFY2(text.startsWith(u"CREATE TABLE item"_s), qPrintable(text));
        QVERIFY2(text.contains(u";\n\nINSERT INTO \"main\".\"item\" (\"id\", \"name\") VALUES\n"
                               u"  (1, 'item 1'),\n  (2, 'item 2');\n"_s),
                 qPrintable(text));
        QVERIFY(text.endsWith(u"VALUES\n  (3, 'item 3');\n"_s));

        const auto lines = exporter(u"items.jsonl"_s);
        lines->setStatement(u"SELECT id FROM item WHERE id <= 2"_s);
        lines->setFormat(u"jsonl"_s);
        lines->setOptions({{u"bom"_s, true}});
        lines->start();
        QVERIFY(done(*lines));
        QCOMPARE(contents(u"items.jsonl"_s), "\xEF\xBB\xBF{\"id\":1}\n{\"id\":2}\n");
    }

    // A grid's rows (a query that can't run again): written as the model has them, its shown
    // columns in order.
    void model()
    {
        ResultModel model;
        ColumnInfo a;
        a.name = u"a"_s;
        a.kind = ValueKind::Int;
        ColumnInfo b;
        b.name = u"b"_s;
        b.kind = ValueKind::Text;
        model.reset({a, b});
        RowBatch batch{.firstRow = 0, .columnCount = 2, .cells = {}};
        for (int i = 0; i < DataExport::ModelChunk + 5; ++i)
            batch.cells << Value::fromInt(i) << Value::text(u"row %1"_s.arg(i));
        model.append(batch);
        model.moveColumn(u"b"_s, -1);

        const auto e = exporter(u"model.tsv"_s);
        e->setModel(&model);
        e->setFormat(u"tsv"_s);
        QCOMPARE(e->preview(&model, 2), u"b\ta\nrow 0\t0\nrow 1\t1\n"_s);
        e->start();
        QVERIFY(done(*e));
        QCOMPARE(e->state(), DataExport::State::Finished);
        QCOMPARE(e->rows(), DataExport::ModelChunk + 5);
        const QList<QByteArray> lines = contents(u"model.tsv"_s).split('\n');
        QCOMPARE(lines.size(), DataExport::ModelChunk + 7);
        QCOMPARE(lines.at(DataExport::ModelChunk + 5), "row 2004\t2004");
    }

    // Cancel stops reading: no file, the connection closed.
    void cancel()
    {
        const auto e = exporter(u"cancelled.csv"_s);
        e->setStatement(u"WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL SELECT i + 1 FROM n) "
                        u"SELECT i FROM n"_s); // endless
        e->start();
        const QString connection = e->connectionId();
        QTRY_VERIFY(e->rows() > 0);
        e->cancel();
        QCOMPARE(e->state(), DataExport::State::Cancelled);
        QVERIFY(!QFile::exists(m_dir.filePath(u"cancelled.csv"_s)));
        QVERIFY(!m_manager->session(m_sessionId)->tabWorker(connection));
    }

    void failures()
    {
        // A failing statement: the message, no file.
        auto e = exporter(u"bad.csv"_s);
        e->setStatement(u"SELECT * FROM missing"_s);
        e->start();
        QVERIFY(done(*e));
        QCOMPARE(e->state(), DataExport::State::Failed);
        QVERIFY2(e->error().contains(u"missing"_s), qPrintable(e->error()));
        QVERIFY(!QFile::exists(m_dir.filePath(u"bad.csv"_s)));

        // Nothing to read.
        e = exporter(u"none.csv"_s);
        e->setStatement(u"CREATE TEMP TABLE t (a)"_s);
        e->start();
        QVERIFY(done(*e));
        QCOMPARE(e->state(), DataExport::State::Failed);
        QVERIFY(!QFile::exists(m_dir.filePath(u"none.csv"_s)));

        // The form.
        e = exporter({});
        e->setFile({});
        e->setStatement(u"SELECT 1"_s);
        e->start();
        QCOMPARE(e->state(), DataExport::State::Failed);
        e = exporter(u"x.csv"_s);
        e->setStatement(u"SELECT 1"_s);
        e->setFormat(u"xlsx"_s);
        e->start();
        QCOMPARE(e->state(), DataExport::State::Failed);
        e = exporter(u"x.csv"_s);
        e->setStatement(u"SELECT 1"_s);
        e->setOptions({{u"encoding"_s, u"no-such-encoding"_s}});
        e->start();
        QCOMPARE(e->state(), DataExport::State::Failed);

        // Not connected.
        m_manager->close(m_sessionId);
        QTRY_VERIFY(m_manager->state(m_sessionId).isEmpty());
        e = exporter(u"x.csv"_s);
        e->setStatement(u"SELECT 1"_s);
        e->start();
        QCOMPARE(e->state(), DataExport::State::Failed);
        QVERIFY(!QFile::exists(m_dir.filePath(u"x.csv"_s)));
    }
};

QTEST_GUILESS_MAIN(TestDataExport)
#include "tst_data_export.moc"
