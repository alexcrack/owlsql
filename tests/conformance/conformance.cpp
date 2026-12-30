// SPDX-License-Identifier: GPL-3.0-or-later
#include "conformance.h"

#include "owl/core/catalogcache.h"
#include "owl/core/connectionworker.h"
#include "owl/core/driverregistry.h"

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTest>
#include <QThread>

#include <algorithm>

using namespace Qt::StringLiterals;

namespace owl::conformance {

namespace {

// Runs a statement synchronously and collects every row of the first result.
struct Rows
{
    QList<ColumnInfo> columns;
    QList<QList<Value>> rows;
    qint64 affected = -1;
};

Result<Rows> runAll(IConnection &conn, const QString &sql, QList<Value> params = {},
                    ExecOptions options = {})
{
    Statement statement;
    statement.sql = sql;
    statement.params = std::move(params);
    Result<std::unique_ptr<IResultCursor>> cursor = conn.execute(statement, options);
    if (!cursor)
        return fail(cursor.error());
    Rows out;
    out.columns = (*cursor)->columns();
    while (!out.columns.isEmpty() && !(*cursor)->atEnd()) {
        Result<RowBatch> batch = (*cursor)->fetch(500);
        if (!batch)
            return fail(batch.error());
        for (qsizetype r = 0; r < batch->rowCount(); ++r) {
            QList<Value> row;
            for (qsizetype c = 0; c < batch->columnCount; ++c)
                row.append(batch->at(r, c));
            out.rows.append(row);
        }
        if (batch->cells.isEmpty())
            break;
    }
    out.affected = (*cursor)->affectedRows();
    (*cursor)->close();
    return out;
}

} // namespace

class DriverConformance : public QObject
{
    Q_OBJECT

    Fixtures m_f;
    DriverRegistry m_registry;
    IDriver *m_driver = nullptr;
    std::unique_ptr<IConnection> m_conn;
    QString m_tablesContainer; // owl_conf_tables, renamed per run

    std::unique_ptr<IConnection> openConnection()
    {
        std::unique_ptr<IConnection> conn = m_driver->createConnection();
        Result<ConnectionParams> params = m_f.route ? m_f.route->route(m_f.params) : m_f.params;
        if (!params) {
            qWarning("route failed: %s", qPrintable(params.error().toString()));
            return conn;
        }
        if (Result<void> opened = conn->open(*params); !opened)
            qWarning("open failed: %s", qPrintable(opened.error().toString()));
        return conn;
    }

    std::unique_ptr<ConnectionWorker> openWorker()
    {
        auto worker = std::make_unique<ConnectionWorker>(m_driver);
        QSignalSpy opened(worker.get(), &ConnectionWorker::opened);
        worker->open(m_f.params, {}, m_f.route);
        if (!opened.wait(10000))
            return nullptr;
        return worker;
    }

public:
    explicit DriverConformance(Fixtures fixtures)
        : m_f(std::move(fixtures))
    {
        // Each run its own walk table: the same suite may run on the same server at once (the
        // _ssh runs).
        const QString own = walkTable();
        m_f.createWalkTable.replace(u"owl_conf_walk"_s, own);
        m_f.dropWalkTable.replace(u"owl_conf_walk"_s, own);
        const QString container = u"owl_conf_tables_%1"_s.arg(QCoreApplication::applicationPid());
        for (QString &sql : m_f.createTablesContainer)
            sql.replace(u"owl_conf_tables"_s, container);
        for (QString &sql : m_f.dropTablesContainer)
            sql.replace(u"owl_conf_tables"_s, container);
        m_tablesContainer = container;
    }

private slots:
    void initTestCase()
    {
        if (!m_f.setupError.isEmpty())
            QFAIL(qPrintable(m_f.setupError));
        if (!m_f.skipReason.isEmpty())
            QSKIP(qPrintable(m_f.skipReason));
        const QStringList problems = m_registry.loadPlugins(m_f.pluginDirectory);
        for (const QString &p : problems)
            qWarning("plugin: %s", qPrintable(p));
        m_driver = m_registry.driver(m_f.driverId);
        QVERIFY2(m_driver,
                 qPrintable(u"driver plugin '%1' not found in %2"_s.arg(m_f.driverId,
                                                                        m_f.pluginDirectory)));
        m_conn = openConnection();
        QVERIFY(m_conn->isOpen());
    }

    void cleanupTestCase()
    {
        if (m_conn)
            m_conn->close();
    }

    void identifiesServer()
    {
        const ServerInfo info = m_conn->serverInfo();
        qInfo("%s %s", qPrintable(info.product), qPrintable(info.version));
        QVERIFY(!info.product.isEmpty());
        QVERIFY(info.versionNumber > 0);
        QVERIFY(m_conn->ping());
    }

    void scalarTypes()
    {
        const Result<Rows> r = runAll(*m_conn, m_f.selectScalars);
        QVERIFY2(r, qPrintable(r ? QString() : r.error().toString()));
        QCOMPARE(r->columns.size(), 8);
        QCOMPARE(r->rows.size(), 1);
        const QList<Value> &row = r->rows.first();
        QCOMPARE(row.at(0).toInt(), 42);
        QCOMPARE(row.at(1).toInt(), Q_INT64_C(4611686018427387904));
        QCOMPARE(row.at(2).toInt(), -7);
        QCOMPARE(row.at(3).kind(), ValueKind::Double);
        QCOMPARE(row.at(3).toDouble(), 2.5);
        QCOMPARE(row.at(4).toText(), u"Ωmega 🦉"_s);
        QVERIFY(row.at(5).isNull());
        QCOMPARE(row.at(6).kind(), ValueKind::Text); // empty text is not NULL
        QCOMPARE(row.at(6).toText(), QString(u""_s));
        QCOMPARE(row.at(7).kind(), ValueKind::Bytes);
        QCOMPARE(row.at(7).toBytes(), QByteArray("\x00\xff\x10", 3));
    }

    void boundParameters()
    {
        const Result<Rows> r = runAll(*m_conn, m_f.selectThreeParams,
                                      {Value::fromInt(7), Value::text(u"it's"_s), Value()});
        QVERIFY2(r, qPrintable(r ? QString() : r.error().toString()));
        QCOMPARE(r->rows.size(), 1);
        QCOMPARE(r->rows.first().at(0).toInt(), 7);
        QCOMPARE(r->rows.first().at(1).toText(), u"it's"_s);
        QVERIFY(r->rows.first().at(2).isNull());

        const Result<Rows> wrongCount = runAll(*m_conn, m_f.selectThreeParams, {Value::fromInt(1)});
        QVERIFY(!wrongCount);
    }

    void syntaxErrorHasCategoryAndPosition()
    {
        const Result<Rows> r = runAll(*m_conn, m_f.syntaxError);
        QVERIFY(!r);
        qInfo("%s (position %d)", qPrintable(r.error().toString()), r.error().position);
        QCOMPARE(r.error().category, DbError::Category::Syntax);
        if (m_f.syntaxErrorPosition >= 0)
            QCOMPARE(r.error().position, m_f.syntaxErrorPosition);
    }

    void constraintsAndAffectedRows()
    {
        QVERIFY(runAll(*m_conn, m_f.createUniqueTable));
        const Result<Rows> inserted = runAll(*m_conn, m_f.insertThreeRows);
        QVERIFY(inserted);
        QCOMPARE(inserted->affected, 3);
        const Result<Rows> duplicate = runAll(*m_conn, m_f.insertDuplicate);
        QVERIFY(!duplicate);
        QCOMPARE(duplicate.error().category, DbError::Category::Constraint);
        const Result<Rows> updated = runAll(*m_conn, m_f.updateAllRows);
        QVERIFY(updated);
        QCOMPARE(updated->affected, 3);
    }

    void transactionState()
    {
        QCOMPARE(m_conn->txState(), TxState::Idle);
        QVERIFY(runAll(*m_conn, u"BEGIN"_s));
        QCOMPARE(m_conn->txState(), TxState::InTransaction);
        QVERIFY(runAll(*m_conn, u"ROLLBACK"_s));
        QCOMPARE(m_conn->txState(), TxState::Idle);
    }

    // Auto-commit off (decision 211): the first statement opens a transaction that stays open
    // until COMMIT / ROLLBACK; turning it back on runs each statement on its own again.
    void manualCommit()
    {
        QString create = m_f.createUniqueTable;
        create.replace(u"owl_conf"_s, u"owl_tx"_s);
        QString insert = m_f.insertThreeRows;
        insert.replace(u"owl_conf"_s, u"owl_tx"_s);
        QVERIFY(runAll(*m_conn, create));
        const auto restore = qScopeGuard([this] {
            if (m_conn->txState() != TxState::Idle)
                (void)runAll(*m_conn, u"ROLLBACK"_s);
            (void)m_conn->setAutocommit(true);
            (void)runAll(*m_conn, u"DROP TABLE owl_tx"_s);
        });
        QVERIFY(m_conn->isAutocommit());

        QVERIFY(m_conn->setAutocommit(false));
        QVERIFY(!m_conn->isAutocommit());
        QVERIFY(runAll(*m_conn, insert));
        QCOMPARE(m_conn->txState(), TxState::InTransaction);
        QVERIFY(runAll(*m_conn, u"ROLLBACK"_s));
        QCOMPARE(m_conn->txState(), TxState::Idle);
        Result<Rows> rows = runAll(*m_conn, u"SELECT x FROM owl_tx"_s);
        QVERIFY(rows);
        QCOMPARE(rows->rows.size(), 0);
        QVERIFY(runAll(*m_conn, u"ROLLBACK"_s)); // the SELECT may have opened one

        QVERIFY(runAll(*m_conn, insert));
        QCOMPARE(m_conn->txState(), TxState::InTransaction);
        QVERIFY(runAll(*m_conn, u"COMMIT"_s));
        QCOMPARE(m_conn->txState(), TxState::Idle);

        QVERIFY(m_conn->setAutocommit(true));
        QVERIFY(m_conn->isAutocommit());
        QVERIFY(runAll(*m_conn, u"DELETE FROM owl_tx"_s));
        QCOMPARE(m_conn->txState(), TxState::Idle);
        rows = runAll(*m_conn, u"SELECT x FROM owl_tx"_s);
        QVERIFY(rows);
        QCOMPARE(rows->rows.size(), 0);
    }

    void largeValuesAreTruncated()
    {
        ExecOptions options;
        options.previewLimitBytes = 64 * 1024;
        const Result<Rows> r = runAll(*m_conn, m_f.bigText(200'000), {}, options);
        QVERIFY2(r, qPrintable(r ? QString() : r.error().toString()));
        const Value &v = r->rows.first().first();
        QVERIFY(v.isTruncated());
        QCOMPARE(v.fullSize(), 200'000);
        QVERIFY(v.toText().size() <= qsizetype{64} * 1024);
        QVERIFY(v.toText().startsWith(u"xxxx"_s));
    }

    // A larger limit (an export, decision 246) reads values whole.
    void largeValuesWholeWithLargerLimit()
    {
        ExecOptions options;
        options.previewLimitBytes = 1024 * 1024;
        const Result<Rows> r = runAll(*m_conn, m_f.bigText(200'000), {}, options);
        QVERIFY2(r, qPrintable(r ? QString() : r.error().toString()));
        const Value &v = r->rows.first().first();
        QVERIFY(!v.isTruncated());
        QCOMPARE(v.toText().size(), 200'000);
    }

    void readOnlyGuard()
    {
        ExecOptions options;
        options.readOnly = true;
        const Result<Rows> write = runAll(*m_conn, m_f.writeStatement, {}, options);
        QVERIFY(!write);
        QCOMPARE(write.error().category, DbError::Category::Permission);
        QVERIFY(runAll(*m_conn, m_f.generateRows(3), {}, options)); // reads still work
    }

    void emptyStatement()
    {
        const Result<Rows> r = runAll(*m_conn, u"-- nothing to do"_s);
        QVERIFY2(r, qPrintable(r ? QString() : r.error().toString()));
        QVERIFY(r->columns.isEmpty());
    }

    // Through the worker: streaming with pause / fetchAll, as the UI uses it.
    void streamsTenThousandRows()
    {
        std::unique_ptr<ConnectionWorker> worker = openWorker();
        QVERIFY(worker);
        ExecOptions options;
        options.fetchChunk = 1000;
        Statement statement;
        statement.sql = m_f.generateRows(10'000);
        QueryJob *job = worker->execute(statement, options);
        qint64 expected = 1;
        bool inOrder = true;
        connect(job, &QueryJob::rowsReady, job, [&](const RowBatch &b) {
            for (qsizetype r = 0; r < b.rowCount(); ++r)
                inOrder = inOrder && b.at(r, 0).toInt() == expected++;
        });
        QTRY_COMPARE(job->state(), QueryJob::State::Paused);
        QCOMPARE(job->rowsFetched(), 1000);
        job->fetchAll();
        QTRY_COMPARE_WITH_TIMEOUT(job->state(), QueryJob::State::Finished, 20000);
        QCOMPARE(job->rowsFetched(), 10'000);
        QVERIFY(inOrder);
    }

    void cancelsARunawayQuery()
    {
        std::unique_ptr<ConnectionWorker> worker = openWorker();
        QVERIFY(worker);
        Statement statement;
        statement.sql = m_f.runaway;
        QueryJob *job = worker->execute(statement);
        QTRY_COMPARE(job->state(), QueryJob::State::Running);
        QTest::qWait(200);
        QElapsedTimer t;
        t.start();
        job->cancel();
        QTRY_COMPARE_WITH_TIMEOUT(job->state(), QueryJob::State::Cancelled, 5000);
        qInfo("cancelled after %lld ms", static_cast<long long>(t.elapsed()));
        QVERIFY(t.elapsed() < 3000);

        statement.sql = m_f.generateRows(2);
        QueryJob *next = worker->execute(statement);
        QTRY_COMPARE(next->state(), QueryJob::State::Finished);
        QCOMPARE(next->rowsFetched(), 2);
    }

    static QString walkTable()
    {
        return u"owl_conf_walk_%1"_s.arg(QCoreApplication::applicationPid());
    }

    // Whether `ref` is no longer among `parent`'s children.
    static bool isGone(ICatalog &catalog, const ObjectPath &parent, const ObjectRef &ref)
    {
        const Result<QList<ObjectNode>> again = catalog.children(parent);
        return again
            && std::ranges::none_of(*again, [&ref](const ObjectNode &n) { return n.ref == ref; });
    }

    // Breadth-first through the catalog: every node is presentable, every table and view has a
    // definition and DDL, and the only acceptable refusal is Unsupported (PostgreSQL's other
    // databases). System objects are skipped, and at most a few nodes per level are followed.
    void catalogWalk()
    {
        QVERIFY(runAll(*m_conn, m_f.dropWalkTable));
        QVERIFY(runAll(*m_conn, m_f.createWalkTable));
        const auto drop = qScopeGuard([this] { (void)runAll(*m_conn, m_f.dropWalkTable); });
        ICatalog &catalog = m_conn->catalog();
        QList<ObjectPath> frontier{ObjectPath{}};
        int visited = 0;
        int tables = 0;
        while (!frontier.isEmpty() && visited < 150) {
            const ObjectPath path = frontier.takeFirst();
            const Result<QList<ObjectNode>> nodes = catalog.children(path);
            if (!nodes) {
                QVERIFY2(nodes.error().category == DbError::Category::Unsupported,
                         qPrintable(path.toString() + u": "_s + nodes.error().toString()));
                continue;
            }
            int followed = 0;
            for (const ObjectNode &n : *nodes) {
                QVERIFY2(!n.displayName.isEmpty() && !n.icon.isEmpty(),
                         qPrintable(path.toString()));
                // Other tests' fixtures (owl_cat, owl_tree_db, other runs' walk tables) come and
                // go while this walks.
                if (n.isSystem || followed >= 4
                    || (n.ref.name.startsWith(u"owl_"_s) && n.ref.name != walkTable()))
                    continue;
                ++followed;
                ++visited;
                const ObjectPath child = path.child(n.ref);
                if (n.ref.kind == kind::Table || n.ref.kind == kind::View) {
                    const Result<TableDef> def = catalog.table(child);
                    // Other tests share the server and drop their fixtures (tst_pg_catalog's
                    // owl_cat): an object gone since the listing is skipped, not a failure.
                    if (!def && isGone(catalog, path, n.ref))
                        continue;
                    ++tables;
                    QVERIFY2(def,
                             qPrintable(child.toString() + u": "_s
                                        + (def ? QString() : def.error().toString())));
                    QVERIFY(!def->columns.isEmpty());
                    const Result<QString> ddl = catalog.ddl(child);
                    QVERIFY2(ddl && ddl->contains(u"CREATE"_s, Qt::CaseInsensitive),
                             qPrintable(child.toString()));
                }
                if (n.hasChildren)
                    frontier.append(child);
            }
        }
        qInfo("visited %d nodes, %d tables / views", visited, tables);
        QVERIFY(tables >= 1);
    }

    // tables(): every table and view of a container at once, each as table() gives it, in
    // children()'s order (the default implementation, which uses those two).
    void bulkTables()
    {
        const auto runEach = [this](const QStringList &statements) -> QString {
            for (const QString &sql : statements) {
                if (const Result<Rows> r = runAll(*m_conn, sql); !r)
                    return sql + u": "_s + r.error().toString();
            }
            return {};
        };
        (void)runEach(m_f.dropTablesContainer);
        const QString created = runEach(m_f.createTablesContainer);
        QVERIFY2(created.isEmpty(), qPrintable(created));
        const auto drop = qScopeGuard([&] { (void)runEach(m_f.dropTablesContainer); });
        ICatalog &catalog = m_conn->catalog();
        const ObjectPath container = m_f.tablesContainer(m_tablesContainer);

        const Result<QList<TableDef>> all = catalog.tables(container);
        QVERIFY2(all, qPrintable(all ? QString() : all.error().toString()));
        const Result<QList<TableDef>> each = catalog.ICatalog::tables(container);
        QVERIFY2(each, qPrintable(each ? QString() : each.error().toString()));
        QStringList names;
        QStringList eachNames;
        for (const TableDef &t : *all)
            names << t.name;
        for (const TableDef &t : *each)
            eachNames << t.name;
        QCOMPARE(names, eachNames);
        QVERIFY2(names.mid(0, 2) == QStringList({u"child"_s, u"parent"_s})
                     && names.contains(u"child_view"_s),
                 qPrintable(names.join(u", "_s)));
        for (qsizetype i = 0; i < all->size(); ++i)
            QVERIFY2(all->at(i) == each->at(i), qPrintable(u"differs: "_s + all->at(i).name));

        const TableDef &child = all->first();
        QCOMPARE(child.foreignKeys.size(), 1);
        QCOMPARE(child.foreignKeys.first().refTable, u"parent"_s);
        QCOMPARE(child.foreignKeys.first().columns, QStringList{u"parent_id"_s});
        QCOMPARE(child.primaryKey, QStringList{u"id"_s});
        QVERIFY(std::ranges::any_of(child.indexes, [](const IndexDef &i) {
            return i.columns == QStringList{u"qty"_s} && !i.unique;
        }));
        QCOMPARE(child.triggers.size(), 1);
        QCOMPARE(all->at(1).uniques.size(), 1); // parent.name
    }

    void catalogThroughCache()
    {
        std::unique_ptr<ConnectionWorker> worker = openWorker();
        QVERIFY(worker);
        CatalogCache cache(worker.get());
        QSignalSpy loaded(&cache, &CatalogCache::loaded);
        cache.loadChildren({});
        QVERIFY(loaded.wait(10000));
        QVERIFY(!cache.children({}).value_or(QList<ObjectNode>{}).isEmpty());
    }
};

int runConformance(int argc, char **argv, const Fixtures &fixtures)
{
    QCoreApplication app(argc, argv);
    DriverConformance test(fixtures);
    return QTest::qExec(&test, argc, argv);
}

} // namespace owl::conformance

#include "conformance.moc"
