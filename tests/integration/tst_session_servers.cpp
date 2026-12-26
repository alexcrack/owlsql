// SPDX-License-Identifier: GPL-3.0-or-later
// Runtime sessions against real servers: the startup script runs on every physical connection,
// PostgreSQL gets one connection (and catalog) per browsed database, MySQL browses every database
// through the meta connection (decision 043).
#include "appdatabase.h"
#include "completionsource.h"
#include "databasesearch.h"
#include "export/dataexport.h"
#include "import/csvimport.h"
#include "mysqldriver.h"
#include "objectaction.h"
#include "objecteditor.h"
#include "objecttreemodel.h"
#include "owl/core/completion.h"
#include "owl/core/driverregistry.h"
#include "pgdriver.h"
#include "queryrunner.h"
#include "resultmodel.h"
#include "secretstore.h"
#include "session.h"
#include "sessionmanager.h"
#include "sessionstore.h"
#include "tablebrowser.h"
#include "tablestructure.h"
#include "testserver.h"
#include "uistate.h"

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

using namespace Qt::StringLiterals;
using namespace owl;
using namespace owl::app;

namespace {

QModelIndex childNamed(const QAbstractItemModel &model, const QModelIndex &parent,
                       const QString &name)
{
    for (int r = 0; r < model.rowCount(parent); ++r) {
        const QModelIndex i = model.index(r, 0, parent);
        if (i.data(ObjectTreeModel::NameRole).toString() == name)
            return i;
    }
    return {};
}

// Expands a row as the view would and waits for its real children (not "Loading…").
bool expandAndWait(ObjectTreeModel &model, const QModelIndex &index)
{
    model.expand(index);
    return QTest::qWaitFor(
        [&] {
            return model.rowCount(index) > 0
                && model.index(0, 0, index).data(ObjectTreeModel::NodeTypeRole) != u"message"_s;
        },
        15000);
}

// The first value of a statement run through a worker (as the app runs queries).
Value firstValue(ConnectionWorker *worker, const QString &sql)
{
    Statement s;
    s.sql = sql;
    QueryJob *job = worker->execute(s);
    Value out;
    QObject::connect(job, &QueryJob::rowsReady, job, [&out](const RowBatch &b) {
        if (b.rowCount() > 0 && out.isNull())
            out = b.at(0, 0);
    });
    if (!QTest::qWaitFor([job] { return job->isDone(); }, 10000))
        qWarning("statement did not finish: %s", qPrintable(sql));
    if (job->state() == QueryJob::State::Failed)
        qWarning("%s: %s", qPrintable(sql), qPrintable(job->error().toString()));
    return out;
}

SessionInfo sessionFor(const test::TestServer &server, const QString &script)
{
    SessionInfo info;
    info.id = newId();
    info.name = u"test"_s;
    info.driverId = server.params.driverId;
    info.params = server.params;
    info.params.password.clear();
    info.options.startupScript = script;
    info.secretModes.insert(secret::Password, SecretMode::Keychain);
    return info;
}

} // namespace

class TestSessionServers : public QObject
{
    Q_OBJECT

    test::TestServer m_pg = test::testServer("OWL_TEST_PG_URL", u"postgres"_s);
    test::TestServer m_mysql = test::testServer("OWL_TEST_MYSQL_URL", u"mysql"_s);
    postgres::PgDriver m_pgDriver;
    mysql::MySqlDriver m_mysqlDriver;
    MemorySecretStore m_secrets;

    static void need(const test::TestServer &server)
    {
        if (!server.error.isEmpty())
            QFAIL(qPrintable(server.error));
        if (!server.skipReason.isEmpty())
            QSKIP(qPrintable(server.skipReason));
    }

    void exec(IConnection &conn, const QString &sql)
    {
        Statement s;
        s.sql = sql;
        auto c = conn.execute(s, {});
        QVERIFY2(c, qPrintable(sql + u": "_s + (c ? QString() : c.error().toString())));
        (*c)->close();
    }

    // Rows of a statement as "a|b|NULL" lines.
    static QStringList rowsOf(IConnection &conn, const QString &sql)
    {
        QStringList out;
        Statement st;
        st.sql = sql;
        auto c = conn.execute(st, {});
        if (!c) {
            qWarning("%s: %s", qPrintable(sql), qPrintable(c.error().toString()));
            return out;
        }
        while (!(*c)->atEnd()) {
            auto batch = (*c)->fetch(100);
            if (!batch)
                break;
            for (qsizetype r = 0; r < batch->rowCount(); ++r) {
                QStringList row;
                for (qsizetype col = 0; col < batch->columnCount; ++col) {
                    const Value &v = batch->at(r, col);
                    row << (v.isNull() ? u"NULL"_s : plainText(v));
                }
                out << row.join(u'|');
            }
        }
        (*c)->close();
        return out;
    }

    // The sidebar tree over a saved session: databases at the top, another database's objects
    // through the catalog the session routes it to.
    void browseTree(const test::TestServer &server, const std::shared_ptr<IDriver> &driver)
    {
        {
            std::unique_ptr<IConnection> admin = driver->createConnection();
            QVERIFY(admin->open(server.params));
            exec(*admin, u"DROP DATABASE IF EXISTS owl_tree_db"_s);
            exec(*admin, u"CREATE DATABASE owl_tree_db"_s);
        }
        {
            ConnectionParams params = server.params;
            params.database = u"owl_tree_db"_s;
            std::unique_ptr<IConnection> conn = driver->createConnection();
            QVERIFY(conn->open(params));
            exec(*conn, u"CREATE TABLE tree_t (id INTEGER PRIMARY KEY, label VARCHAR(20))"_s);
            exec(*conn, u"INSERT INTO tree_t VALUES (3, 'c'), (1, 'a'), (2, NULL)"_s);
            // Grid editing (M2.1a / M2.1b): enum (and MySQL SET) members from the catalog.
            if (driver->id() == u"postgres") {
                exec(*conn, u"CREATE TYPE mood AS ENUM ('sad', 'it''s ok', 'happy')"_s);
                exec(*conn,
                     u"CREATE TABLE edit_t (id INTEGER PRIMARY KEY, label VARCHAR(20), "
                     u"mood mood, tags VARCHAR(20))"_s);
            } else {
                exec(*conn,
                     u"CREATE TABLE edit_t (id INTEGER PRIMARY KEY, label VARCHAR(20), "
                     u"mood ENUM('sad', 'it''s ok', 'happy'), tags SET('a', 'b', 'c'))"_s);
            }
            exec(*conn,
                 u"INSERT INTO edit_t VALUES (1, 'one', 'sad', NULL), "
                 u"(2, 'two', NULL, NULL), (3, 'three', 'happy', NULL)"_s);
            // A value larger than the grid preview (M2.1b-2).
            exec(*conn,
                 driver->id() == u"postgres"
                     ? u"CREATE TABLE big_t (id INTEGER PRIMARY KEY, body TEXT)"_s
                     : u"CREATE TABLE big_t (id INTEGER PRIMARY KEY, body MEDIUMTEXT)"_s);
            exec(*conn, u"INSERT INTO big_t VALUES (1, '%1')"_s.arg(QString(70000, u'z')));
            // Bytes (M2.1b-4).
            if (driver->id() == u"postgres") {
                exec(*conn, u"CREATE TABLE bin_t (id INTEGER PRIMARY KEY, data BYTEA)"_s);
                exec(*conn, u"INSERT INTO bin_t VALUES (1, '\\x00ff'::bytea), (2, NULL)"_s);
            } else {
                exec(*conn, u"CREATE TABLE bin_t (id INTEGER PRIMARY KEY, data BLOB)"_s);
                exec(*conn, u"INSERT INTO bin_t VALUES (1, X'00FF'), (2, NULL)"_s);
            }
            // Foreign keys (M2.2).
            exec(*conn, u"CREATE TABLE parent_t (id INTEGER PRIMARY KEY, name VARCHAR(20))"_s);
            exec(*conn, u"INSERT INTO parent_t VALUES (1, 'alpha'), (2, 'beta'), (3, 'gamma')"_s);
            exec(*conn,
                 u"CREATE TABLE child_t (id INTEGER PRIMARY KEY, parent_id INTEGER, "
                 u"FOREIGN KEY (parent_id) REFERENCES parent_t (id))"_s);
            exec(*conn, u"INSERT INTO child_t VALUES (1, 2)"_s);
        }

        QTemporaryDir dir;
        AppDatabase db(u"tree-servers"_s);
        QString error;
        QVERIFY(db.open(dir.filePath(u"owlsql.db"_s), dir.filePath(u"backups"_s), &error));
        SessionStore store(db.database());
        DriverRegistry drivers;
        QVERIFY(drivers.add(driver));
        SessionManager manager(&store, &drivers, &m_secrets);
        const SessionInfo info = sessionFor(server, {});
        m_secrets.write(info.id, secret::Password, server.params.password);
        QVERIFY(store.saveSession(info));

        UiState uiState(nullptr, nullptr); // in memory
        ObjectTreeModel model(&store, &manager, &uiState);
        const QModelIndex session = model.index(0, 0);
        QVERIFY(expandAndWait(model, session));
        QVERIFY(childNamed(model, session, server.params.database).isValid());
        QModelIndex parent = childNamed(model, session, u"owl_tree_db"_s);
        QVERIFY(parent.isValid());
        // The database the user expands becomes current: the badge moves to it.
        manager.setCurrentDatabase(info.id, u"owl_tree_db"_s);
        QCOMPARE(parent.data(ObjectTreeModel::BadgeRole).toString(), u"current"_s);
        QVERIFY(childNamed(model, session, server.params.database)
                    .data(ObjectTreeModel::BadgeRole)
                    .toString()
                    .isEmpty());
        {
            // After a restart (another manager and tree on the same UI state) it is current
            // again once the databases are listed.
            SessionManager restarted(&store, &drivers, &m_secrets);
            ObjectTreeModel tree(&store, &restarted, &uiState);
            QVERIFY(expandAndWait(tree, tree.index(0, 0)));
            QCOMPARE(restarted.currentDatabase(info.id), u"owl_tree_db"_s);
            QCOMPARE(childNamed(tree, tree.index(0, 0), u"owl_tree_db"_s)
                         .data(ObjectTreeModel::BadgeRole)
                         .toString(),
                     u"current"_s);
        }
        QVERIFY(expandAndWait(model, parent));
        if (const QModelIndex schema = childNamed(model, parent, u"public"_s); schema.isValid()) {
            parent = schema; // PostgreSQL: database → schema → groups
            QVERIFY(expandAndWait(model, parent));
        }
        const QModelIndex tables = childNamed(model, parent, u"Tables"_s);
        QVERIFY(tables.isValid());
        QVERIFY(expandAndWait(model, tables));
        const QModelIndex table = childNamed(model, tables, u"tree_t"_s);
        QVERIFY(table.isValid());

        // Browsing it in a tab: the database's own connection, pages in key order.
        TableBrowser browser(&manager);
        browser.setPageSize(2);
        browser.setSessionId(info.id);
        browser.setPath(model.pathOf(table).toVariant());
        const auto idle = [&] {
            return QTest::qWaitFor([&] { return !browser.isLoading() && !browser.isCounting(); },
                                   15000);
        };
        QVERIFY(idle());
        QVERIFY2(browser.error().isEmpty(), qPrintable(browser.error() + u" — "_s + browser.sql()));
        QCOMPARE(browser.model()->rowCount(), 2);
        QCOMPARE(browser.model()->index(0, 0).data().toString(), u"1"_s);
        QCOMPARE(browser.model()->index(1, 1).data().toString(), u"NULL"_s);
        QVERIFY(browser.hasMore());
        browser.countRows();
        QVERIFY(idle());
        QCOMPARE(browser.totalRows(), 3);
        browser.nextPage();
        QVERIFY(idle());
        QCOMPARE(browser.model()->index(0, 1).data().toString(), u"c"_s);

        // Filtered and sorted on the server, conditions in the dialect's quoting (M1.11b).
        browser.firstPage();
        QVERIFY(idle());
        browser.addCondition(browser.cellCondition(1, 1, u"ne"_s)); // NULL → IS NOT NULL
        QVERIFY(idle());
        QVERIFY2(browser.error().isEmpty(), qPrintable(browser.error() + u" — "_s + browser.sql()));
        QCOMPARE(browser.model()->rowCount(), 2);
        browser.toggleSort(browser.model()->columnName(1), false);
        browser.toggleSort(browser.model()->columnName(1), false); // descending
        QVERIFY(idle());
        QVERIFY2(browser.error().isEmpty(), qPrintable(browser.error() + u" — "_s + browser.sql()));
        QCOMPARE(browser.model()->index(0, 1).data().toString(), u"c"_s);
        browser.addCondition(
            browser.condition(browser.model()->columnName(1), u"contains"_s, u"a"_s));
        QVERIFY(idle());
        QVERIFY2(browser.error().isEmpty(), qPrintable(browser.error() + u" — "_s + browser.sql()));
        QCOMPARE(browser.model()->rowCount(), 1);
        browser.countRows();
        QVERIFY(idle());
        QCOMPARE(browser.totalRows(), 1);

        // Editing (M2.1a / M2.1b) on the database's own connection.
        {
            const QModelIndex editTable = childNamed(model, tables, u"edit_t"_s);
            QVERIFY(editTable.isValid());
            TableBrowser editor(&manager);
            editor.setSessionId(info.id);
            editor.setPath(model.pathOf(editTable).toVariant());
            QVERIFY(QTest::qWaitFor([&] { return !editor.isLoading(); }, 15000));
            QVERIFY2(editor.error().isEmpty(), qPrintable(editor.error()));
            ResultModel *rows = editor.model();
            QTRY_VERIFY_WITH_TIMEOUT(rows->isEditable(), 15000);
            QCOMPARE(rows->rowCount(), 3);
            const int label = rows->columnOf(u"label"_s);
            const int mood = rows->columnOf(u"mood"_s);
            const int tags = rows->columnOf(u"tags"_s);
            QCOMPARE(rows->editorFor(mood).value(u"type"_s).toString(), u"enum"_s);
            QCOMPARE(rows->editorFor(mood).value(u"values"_s).toStringList(),
                     (QStringList{u"sad"_s, u"it's ok"_s, u"happy"_s}));
            QCOMPARE(rows->editorFor(tags).value(u"type"_s).toString(),
                     info.driverId == u"mysql" ? u"set"_s : u"text"_s);

            ConnectionParams params = server.params;
            params.database = u"owl_tree_db"_s;
            std::unique_ptr<IConnection> other = driver->createConnection();
            QVERIFY(other->open(params));

            // Someone else sets row 1 to the value staged here: the UPDATE still matches it
            // (MySQL counts found rows, not changed ones).
            QVERIFY(rows->setText(0, label, u"same"_s));
            exec(*other, u"UPDATE edit_t SET label = 'same' WHERE id = 1"_s);
            QVERIFY(rows->setText(1, mood, u"it's ok"_s));
            if (info.driverId == u"mysql")
                QVERIFY(rows->setText(1, tags, u"a,c"_s));
            rows->deleteRows({rows->index(2, 0)});
            const int added = rows->insertRow();
            QVERIFY(rows->setText(added, 0, u"4"_s));
            QVERIFY(rows->setText(added, label, u"four"_s));
            QSignalSpy applied(&editor, &TableBrowser::applied);
            editor.apply();
            QVERIFY(QTest::qWaitFor([&] { return !editor.isApplying(); }, 15000));
            QVERIFY2(editor.applyError().isEmpty(),
                     qPrintable(editor.applyError() + u"\n"_s + editor.changeSql().join(u'\n')));
            QCOMPARE(applied.count(), 1);
            QCOMPARE(rowsOf(*other, u"SELECT id, label, mood, tags FROM edit_t ORDER BY id"_s),
                     (QStringList{u"1|same|sad|NULL"_s,
                                  info.driverId == u"mysql" ? u"2|two|it's ok|a,c"_s
                                                            : u"2|two|it's ok|NULL"_s,
                                  u"4|four|NULL|NULL"_s}));
            QVERIFY(QTest::qWaitFor([&] { return !editor.isLoading(); }, 15000));

            // A row deleted behind our back: nothing is applied, the changes stay staged.
            QCOMPARE(rows->rowCount(), 3);
            QVERIFY(rows->setText(0, label, u"uno"_s));
            QVERIFY(rows->setText(2, label, u"cuatro"_s));
            exec(*other, u"DELETE FROM edit_t WHERE id = 4"_s);
            editor.apply();
            QVERIFY(QTest::qWaitFor([&] { return !editor.isApplying(); }, 15000));
            QVERIFY(!editor.applyError().isEmpty());
            QCOMPARE(rows->changeCount(), 2);
            QCOMPARE(rowsOf(*other, u"SELECT label FROM edit_t ORDER BY id"_s),
                     (QStringList{u"same"_s, u"two"_s}));
            editor.discardChanges();
        }

        // A value cut short for the grid, fetched whole by key (M2.1b-2).
        {
            const QModelIndex bigTable = childNamed(model, tables, u"big_t"_s);
            QVERIFY(bigTable.isValid());
            TableBrowser big(&manager);
            big.setSessionId(info.id);
            big.setPath(model.pathOf(bigTable).toVariant());
            QVERIFY(QTest::qWaitFor([&] { return !big.isLoading(); }, 15000));
            QTRY_VERIFY_WITH_TIMEOUT(big.model()->isEditable(), 15000);
            QVERIFY(big.model()->cellState(0, 1).value(u"truncated"_s).toBool());
            QSignalSpy loaded(&big, &TableBrowser::fullValueLoaded);
            QVERIFY(big.loadFullValue(0, 1));
            QVERIFY(loaded.wait(15000));
            QCOMPARE(big.model()->editText(0, 1).size(), 70000);
            QVERIFY(big.model()->isCellEditable(0, 1));
        }

        // Bytes staged whole and applied as the dialect's literal (M2.1b-4): NUL, quote,
        // backslash and high bytes survive.
        {
            const QModelIndex binTable = childNamed(model, tables, u"bin_t"_s);
            QVERIFY(binTable.isValid());
            TableBrowser bin(&manager);
            bin.setSessionId(info.id);
            bin.setPath(model.pathOf(binTable).toVariant());
            QVERIFY(QTest::qWaitFor([&] { return !bin.isLoading(); }, 15000));
            QTRY_VERIFY_WITH_TIMEOUT(bin.model()->isEditable(), 15000);
            QCOMPARE(bin.model()->editorFor(1).value(u"type"_s).toString(), u"binary"_s);
            QCOMPARE(bin.model()->bytesAt(0, 1), QByteArray::fromHex("00ff"));
            const QByteArray bytes = QByteArray::fromHex("00275c22ff80");
            QVERIFY(bin.model()->setBytes(0, 1, bytes));
            QVERIFY(bin.model()->setText(1, 1, u"0xCAFE"_s));
            QSignalSpy applied(&bin, &TableBrowser::applied);
            bin.apply();
            QVERIFY2(applied.wait(15000), qPrintable(bin.applyError()));
            const QString hex
                = info.driverId == u"postgres" ? u"encode(data, 'hex')"_s : u"LOWER(HEX(data))"_s;
            ConnectionParams params = server.params;
            params.database = u"owl_tree_db"_s;
            std::unique_ptr<IConnection> reader = driver->createConnection();
            QVERIFY(reader->open(params));
            QCOMPARE(rowsOf(*reader, u"SELECT %1 FROM bin_t ORDER BY id"_s.arg(hex)),
                     (QStringList{u"00275c22ff80"_s, u"cafe"_s}));
        }

        // A foreign key: the jump's target is the parent's path in the tree (schema on
        // PostgreSQL, database on MySQL); the picker lists its rows by name (M2.2).
        {
            const QModelIndex childTable = childNamed(model, tables, u"child_t"_s);
            const QModelIndex parentTable = childNamed(model, tables, u"parent_t"_s);
            QVERIFY(childTable.isValid() && parentTable.isValid());
            TableBrowser child(&manager);
            child.setSessionId(info.id);
            child.setPath(model.pathOf(childTable).toVariant());
            QVERIFY(QTest::qWaitFor([&] { return !child.isLoading(); }, 15000));
            QTRY_VERIFY_WITH_TIMEOUT(child.model()->isEditable(), 15000);
            const int column = child.model()->columnOf(u"parent_id"_s);
            const QVariantMap ref = child.referenceOf(0, column);
            QSignalSpy resolved(&child, &TableBrowser::referenceResolved);
            QVERIFY(child.followReference(0, column));
            QVERIFY(resolved.count() == 1 || resolved.wait(15000));
            QCOMPARE(ObjectPath::fromVariant(resolved.at(0).at(0)).toString(),
                     model.pathOf(parentTable).toString());
            QVERIFY(ref.value(u"filter"_s).toString().endsWith(u" = 2"_s));
            QSignalSpy loaded(&child, &TableBrowser::lookupLoaded);
            QVERIFY(child.lookup(column, u"ET"_s));
            QVERIFY(loaded.wait(15000));
            const QVariantList rows = loaded.at(0).at(2).toList();
            QCOMPARE(rows.size(), 1);
            QCOMPARE(rows.first().toMap().value(u"label"_s).toString(), u"beta"_s);
            QCOMPARE(loaded.at(0).at(4).toString(), u"name"_s);
        }

        // A query tab's statements on its own connection (M1.12a); errors carry their place.
        QueryRunner runner(&manager);
        runner.setSessionId(info.id);
        runner.setTabId(u"tab-1"_s);
        runner.setDatabase(u"owl_tree_db"_s);
        QCOMPARE(runner.databaseName(), u"owl_tree_db"_s);
        // The tree's current database: an idle tab follows it, and back.
        manager.setCurrentDatabase(info.id, server.params.database);
        QCOMPARE(manager.currentDatabase(info.id), server.params.database);
        runner.followDatabase(server.params.database);
        QCOMPARE(runner.databaseName(), server.params.database);
        runner.followDatabase(u"owl_tree_db"_s);
        QCOMPARE(runner.databaseName(), u"owl_tree_db"_s);
        // The tab's database picker lists the session's databases.
        runner.loadDatabases();
        QVERIFY(QTest::qWaitFor([&runner] { return runner.databases().contains(u"owl_tree_db"_s); },
                                15000));
        QSignalSpy finished(&runner, &QueryRunner::finished);
        runner.run(
            {QVariantMap{{u"sql"_s, u"SELECT label FROM tree_t ORDER BY id"_s}, {u"start"_s, 0}},
             QVariantMap{{u"sql"_s, u"UPDATE tree_t SET label = label WHERE id > 1"_s},
                         {u"start"_s, 40}},
             QVariantMap{{u"sql"_s, u"SELECT nope FROM tree_t"_s}, {u"start"_s, 90}}});
        QVERIFY(finished.wait(15000));
        const QVariantList results = runner.results();
        QCOMPARE(results.size(), 3);
        QCOMPARE(results.at(0).toMap().value(u"rows"_s).toLongLong(), 3);
        QCOMPARE(results.at(1).toMap().value(u"state"_s).toString(), u"done"_s);
        QVERIFY(results.at(1).toMap().value(u"affected"_s).toLongLong() >= 0);
        QCOMPARE(results.at(2).toMap().value(u"state"_s).toString(), u"failed"_s);
        QVERIFY(results.at(2).toMap().value(u"error"_s).toString().contains(u"nope"_s));
        if (info.driverId == u"postgres") // "column nope does not exist" at offset 7
            QCOMPARE(results.at(2).toMap().value(u"errorPosition"_s).toInt(), 97);
        QCOMPARE(runner.resultModel(runner.lastResult())->rowCount(), 3);

        // Editing query results (M2.1c): a join's columns change in their own tables, each by
        // its key in the result; an expression stays read-only.
        {
            finished.clear();
            runner.run(
                {QVariantMap{{u"sql"_s,
                              u"SELECT c.id, c.parent_id, p.id AS pid, p.name, UPPER(p.name) AS up "
                              u"FROM child_t c JOIN parent_t p ON p.id = c.parent_id"_s},
                             {u"start"_s, 0}}});
            QVERIFY(finished.wait(15000));
            ResultModel *rows = runner.resultModel(0);
            QVERIFY(rows);
            QVERIFY(QTest::qWaitFor([rows] { return rows->isEditable(); }, 15000));
            QVERIFY(rows->isCellEditable(0, 1));
            QVERIFY(rows->isCellEditable(0, 3));
            QVERIFY(!rows->isCellEditable(0, 4));
            QVERIFY(!rows->headerData(4, Qt::Horizontal, ResultModel::LockReasonRole)
                         .toString()
                         .isEmpty());
            QVERIFY(!rows->canInsert());
            QVERIFY(!rows->canDelete()); // two tables: which row would go is unclear
            QVERIFY(rows->setText(0, 1, u"3"_s));
            QVERIFY(rows->setText(0, 3, u"beta2"_s));
            const QStringList sql = runner.changeSql(0);
            QCOMPARE(sql.size(), 2);
            QVERIFY2(sql.at(0).contains(u"child_t"_s), qPrintable(sql.join(u'\n')));
            QVERIFY2(sql.at(1).contains(u"parent_t"_s), qPrintable(sql.join(u'\n')));
            QSignalSpy applied(&runner, &QueryRunner::applied);
            runner.apply(0);
            QVERIFY(QTest::qWaitFor([&runner] { return !runner.isApplying(); }, 15000));
            QVERIFY2(runner.applyError().isEmpty(), qPrintable(runner.applyError()));
            QCOMPARE(applied.size(), 1);
            QCOMPARE(rows->changeCount(), 0);
            QCOMPARE(rows->index(0, 3).data().toString(), u"beta2"_s); // in place, not re-run

            // One table: rows can be deleted too.
            finished.clear();
            runner.run({QVariantMap{{u"sql"_s, u"SELECT id, label FROM tree_t ORDER BY id"_s},
                                    {u"start"_s, 0}}});
            QVERIFY(finished.wait(15000));
            rows = runner.resultModel(0);
            QVERIFY(QTest::qWaitFor([rows] { return rows->isEditable(); }, 15000));
            QVERIFY(rows->canDelete());
            rows->deleteRows({rows->index(2, 0)});
            runner.apply(0);
            QVERIFY(QTest::qWaitFor([&runner] { return !runner.isApplying(); }, 15000));
            QVERIFY2(runner.applyError().isEmpty(), qPrintable(runner.applyError()));
            QCOMPARE(rows->rowCount(), 2);

            ConnectionParams params = server.params;
            params.database = u"owl_tree_db"_s;
            std::unique_ptr<IConnection> check = driver->createConnection();
            QVERIFY(check->open(params));
            QCOMPARE(rowsOf(*check, u"SELECT name FROM parent_t WHERE id = 2"_s),
                     QStringList{u"beta2"_s});
            QCOMPARE(rowsOf(*check, u"SELECT parent_id FROM child_t WHERE id = 1"_s),
                     QStringList{u"3"_s});
            QCOMPARE(rowsOf(*check, u"SELECT count(*) FROM tree_t"_s), QStringList{u"2"_s});

            // Manual commit (decision 211): statements open a transaction that waits for Commit;
            // Apply inside it uses a savepoint and leaves its changes uncommitted.
            const QStringList before = rowsOf(*check, u"SELECT name FROM parent_t WHERE id = 1"_s);
            runner.setAutocommit(false);
            for (const bool commit : {false, true}) {
                finished.clear();
                runner.run(
                    {QVariantMap{{u"sql"_s, u"UPDATE parent_t SET name = name WHERE id = 1"_s},
                                 {u"start"_s, 0}},
                     QVariantMap{{u"sql"_s, u"SELECT id, name FROM parent_t ORDER BY id"_s},
                                 {u"start"_s, 50}}});
                QVERIFY(finished.wait(15000));
                QVERIFY(
                    QTest::qWaitFor([&runner] { return runner.txState() == u"open"_s; }, 15000));
                QCOMPARE(runner.txStatements(), 2);
                rows = runner.resultModel(1);
                QVERIFY(QTest::qWaitFor([rows] { return rows->isEditable(); }, 15000));
                QVERIFY(rows->setText(0, 1, u"in-tx"_s));
                runner.apply(1);
                QVERIFY(QTest::qWaitFor([&runner] { return !runner.isApplying(); }, 15000));
                QVERIFY2(runner.applyError().isEmpty(), qPrintable(runner.applyError()));
                QCOMPARE(runner.txState(), u"open"_s);
                QCOMPARE(rowsOf(*check, u"SELECT name FROM parent_t WHERE id = 1"_s), before);
                if (commit)
                    runner.commit();
                else
                    runner.rollback();
                QVERIFY(
                    QTest::qWaitFor([&runner] { return runner.txState() == u"idle"_s; }, 15000));
                QCOMPARE(rowsOf(*check, u"SELECT name FROM parent_t WHERE id = 1"_s),
                         commit ? QStringList{u"in-tx"_s} : before);
            }
            runner.setAutocommit(true);
        }
        runner.release();

        // Structure editing through the app (decisions 213, 214): a check, an index and a
        // column rename, applied on the database's connection; once the server's definition is
        // back, nothing is left to apply and the FK follows the renamed column.
        {
            const QModelIndex child = childNamed(model, tables, u"child_t"_s);
            QVERIFY(child.isValid());
            TableStructure structure(&manager);
            structure.setSessionId(info.id);
            structure.setPath(model.pathOf(child).toVariant());
            structure.componentComplete();
            QVERIFY(QTest::qWaitFor([&] { return structure.isLoaded() && !structure.isLoading(); },
                                    15000));
            QCOMPARE(structure.lockReason(), QString());
            const int check = structure.addItem(u"checks"_s);
            QVERIFY(check >= 0);
            QVERIFY(structure.setItemValue(u"checks"_s, check, u"name"_s, u"child_id_positive"_s));
            QVERIFY(structure.setItemValue(u"checks"_s, check, u"expression"_s, u"id > 0"_s));
            const int index = structure.addItem(u"indexes"_s, u"index"_s);
            QVERIFY(structure.setItemValue(u"indexes"_s, index, u"name"_s, u"child_t_pair"_s));
            QVERIFY(structure.setItemValue(u"indexes"_s, index, u"columns"_s, u"parent_id, id"_s));
            QVERIFY(structure.setColumnValue(1, u"name"_s, u"parent"_s));
            QCOMPARE(structure.indexes().at(index).toMap().value(u"columns"_s).toStringList(),
                     (QStringList{u"parent"_s, u"id"_s}));
            QVERIFY2(structure.previewError().isEmpty(), qPrintable(structure.previewError()));
            QVERIFY(!structure.statements().isEmpty());

            QSignalSpy applied(&structure, &TableStructure::applied);
            QSignalSpy reloaded(&structure, &TableStructure::definitionChanged);
            structure.apply();
            QVERIFY(QTest::qWaitFor([&] { return !structure.isApplying(); }, 15000));
            QVERIFY2(structure.applyError().isEmpty(),
                     qPrintable(structure.applyError() + u"\n"_s
                                + structure.statements().join(u";\n"_s)));
            QCOMPARE(applied.size(), 1);
            QVERIFY(QTest::qWaitFor([&] { return !reloaded.isEmpty() && !structure.isLoading(); },
                                    15000));
            const std::optional<TableDef> &def = structure.definition();
            if (!def)
                QFAIL("no definition after the reload");
            QVERIFY(def->column(u"parent"));
            QVERIFY(std::ranges::any_of(
                def->indexes, [](const IndexDef &i) { return i.name == u"child_t_pair"_s; }));
            QCOMPARE(structure.changeCount(), 0);
            QVERIFY(structure.statements().isEmpty());
            QVERIFY(structure.columns().at(1).toMap().value(u"foreignKey"_s).toBool());
        }

        manager.close(info.id);
        QCOMPARE(model.rowCount(session), 0);
        QTest::qWait(200); // let the server see the connections close
        std::unique_ptr<IConnection> admin = driver->createConnection();
        QVERIFY(admin->open(server.params));
        exec(*admin, u"DROP DATABASE IF EXISTS owl_tree_db"_s);
    }

    // Completion over a connected session (sql-editor.md §4.5): `sql`'s cursor is '|'. Loads what
    // the engine asks for until `label` is offered; returns it, or a default item.
    static CompletionItem completeUntil(CatalogCache *cache, const QString &database,
                                        const IDialect &dialect, const QString &sql,
                                        const QString &label)
    {
        CatalogCompletionSource source(cache, database);
        QString text = sql;
        const qsizetype cursor = text.indexOf(u'|');
        text.remove(cursor, 1);
        for (int round = 0; round < 20; ++round) {
            const CompletionResult r = complete({.statement = text,
                                                 .cursor = cursor,
                                                 .dialect = &dialect,
                                                 .source = &source,
                                                 .keywordCase = KeywordCase::AsTyped,
                                                 .recent = {}});
            for (const CompletionItem &i : r.items) {
                if (i.label == label)
                    return i;
            }
            if (r.missing.isEmpty())
                break;
            QSignalSpy loaded(cache, &CatalogCache::loaded);
            source.load(r.missing);
            loaded.wait(5000);
        }
        return {};
    }

    // Another schema's (MySQL: database's) table, found by its name, inserted qualified.
    void completesOtherSchemas(const test::TestServer &server, IDriver &driver)
    {
        const bool pg = driver.id() == u"postgres";
        {
            std::unique_ptr<IConnection> admin = driver.createConnection();
            QVERIFY(admin->open(server.params));
            exec(*admin,
                 pg ? u"DROP SCHEMA IF EXISTS owl_cmp CASCADE"_s
                    : u"DROP DATABASE IF EXISTS owl_cmp"_s);
            exec(*admin, pg ? u"CREATE SCHEMA owl_cmp"_s : u"CREATE DATABASE owl_cmp"_s);
            exec(*admin, u"CREATE TABLE owl_cmp.ledger_entries (id INTEGER, note TEXT)"_s);
        }
        const SessionInfo info = sessionFor(server, {});
        m_secrets.write(info.id, secret::Password, server.params.password);
        Session session(info, &driver, &m_secrets);
        QSignalSpy connected(&session, &Session::connected);
        session.connectToServer();
        QVERIFY(connected.wait(15000));
        CatalogCache *cache = session.catalogFor(server.params.database);
        QVERIFY(cache);

        const CompletionItem found
            = completeUntil(cache, server.params.database, driver.dialect(),
                            u"SELECT * FROM ledger_e|"_s, u"ledger_entries"_s);
        QCOMPARE(found.insertText, u"owl_cmp.ledger_entries"_s);
        // Its columns, once it's in the statement.
        const CompletionItem note
            = completeUntil(cache, server.params.database, driver.dialect(),
                            u"SELECT | FROM owl_cmp.ledger_entries"_s, u"note"_s);
        QCOMPARE(note.kind, CompletionItem::Kind::Column);

        session.disconnectFromServer();
        std::unique_ptr<IConnection> admin = driver.createConnection();
        QVERIFY(admin->open(server.params));
        exec(*admin,
             pg ? u"DROP SCHEMA IF EXISTS owl_cmp CASCADE"_s
                : u"DROP DATABASE IF EXISTS owl_cmp"_s);
    }

    // Find in database (slice a2) over a saved session: the tab's own connection, text, JSON
    // and (when asked) integer columns, binary left out, and the filter that opens a result.
    // PostgreSQL searches every schema of the database; MySQL the tab's database.
    void searchesDatabase(const test::TestServer &server, const std::shared_ptr<IDriver> &driver)
    {
        const bool pg = driver->id() == u"postgres";
        std::unique_ptr<IConnection> admin = driver->createConnection();
        QVERIFY(admin->open(server.params));
        exec(*admin,
             pg ? u"DROP SCHEMA IF EXISTS owl_dbsearch CASCADE"_s
                : u"DROP DATABASE IF EXISTS owl_dbsearch"_s);
        exec(*admin, pg ? u"CREATE SCHEMA owl_dbsearch"_s : u"CREATE DATABASE owl_dbsearch"_s);
        exec(*admin,
             u"CREATE TABLE owl_dbsearch.notes (id INTEGER, body TEXT, doc %1, qty INTEGER, "
             u"data %2)"_s.arg(pg ? u"jsonb"_s : u"JSON"_s, pg ? u"bytea"_s : u"VARBINARY(8)"_s));
        exec(*admin,
             u"INSERT INTO owl_dbsearch.notes VALUES (1, 'Zebracorn one', NULL, 7731, NULL), "
             u"(2, 'two', '{\"k\": \"zebracorn\"}', 2, NULL), (3, 'three', NULL, 3, NULL)"_s);
        exec(*admin, u"CREATE TABLE owl_dbsearch.plain (t TEXT)"_s);
        exec(*admin, u"INSERT INTO owl_dbsearch.plain VALUES ('nothing here')"_s);
        exec(*admin, u"CREATE TABLE owl_dbsearch.bin (b %1)"_s.arg(pg ? u"bytea"_s : u"BLOB"_s));

        QTemporaryDir dir;
        AppDatabase db(u"search-servers"_s);
        QString error;
        QVERIFY(db.open(dir.filePath(u"owlsql.db"_s), dir.filePath(u"backups"_s), &error));
        SessionStore store(db.database());
        DriverRegistry drivers;
        QVERIFY(drivers.add(driver));
        SessionManager manager(&store, &drivers, &m_secrets);
        const SessionInfo info = sessionFor(server, {});
        m_secrets.write(info.id, secret::Password, server.params.password);
        QVERIFY(store.saveSession(info));
        manager.open(info.id);
        QTRY_COMPARE_WITH_TIMEOUT(manager.state(info.id), u"connected"_s, 15000);

        DatabaseSearch search(&manager);
        search.setSessionId(info.id);
        search.setTabId(u"find-1"_s);
        if (!pg)
            search.setDatabase(u"owl_dbsearch"_s);
        search.setText(u"ZEBRACORN"_s);
        // Rows in owl_dbsearch only: other tests use the same server at the same time.
        const auto found = [&search] {
            QStringList out;
            for (int r = 0; r < search.rowCount(); ++r) {
                const QModelIndex i = search.index(r);
                const ObjectPath path
                    = ObjectPath::fromVariant(i.data(DatabaseSearch::PathRole).toList());
                if (path.find(kind::Schema) != u"owl_dbsearch"
                    && path.find(kind::Database) != u"owl_dbsearch")
                    continue;
                out << i.data(DatabaseSearch::TableRole).toString() + u": "_s
                        + i.data(DatabaseSearch::ColumnsRole).toStringList().join(u',') + u' '
                        + QString::number(i.data(DatabaseSearch::RowsRole).toInt())
                        + i.data(DatabaseSearch::ErrorRole).toString();
            }
            return out;
        };
        const QString notes = pg ? u"owl_dbsearch.notes"_s : u"notes"_s;
        search.start();
        QTRY_VERIFY_WITH_TIMEOUT(!search.isRunning(), 30000);
        QCOMPARE(search.state(), DatabaseSearch::State::Finished);
        QCOMPARE(found(), QStringList{notes + u": body,doc 2"_s});
        if (!pg)
            QCOMPARE(search.tablesTotal(), 2); // notes, plain: bin has nothing to search

        // The filter finds the same rows.
        int row = -1;
        for (int r = 0; r < search.rowCount(); ++r) {
            if (search.index(r).data(DatabaseSearch::TableRole).toString() == notes)
                row = r;
        }
        QVERIFY(row >= 0);
        const QString filter = search.openResult(row).value(u"filter"_s).toString();
        QCOMPARE(rowsOf(*admin,
                        u"SELECT id FROM owl_dbsearch.notes WHERE "_s + filter + u" ORDER BY id"_s),
                 (QStringList{u"1"_s, u"2"_s}));

        // Integers only with allTypes.
        search.setText(u"773"_s);
        search.start();
        QTRY_VERIFY_WITH_TIMEOUT(!search.isRunning(), 30000);
        QCOMPARE(found(), QStringList{});
        search.setAllTypes(true);
        search.start();
        QTRY_VERIFY_WITH_TIMEOUT(!search.isRunning(), 30000);
        QCOMPARE(found(), QStringList{notes + u": qty 1"_s});

        // Scopes: PostgreSQL's schemas of the connection's database (system ones left out), a
        // search narrowed to one of them; none on MySQL (one database per tab).
        search.loadScopes();
        if (pg) {
            QTRY_VERIFY_WITH_TIMEOUT(search.scopes().contains(u"owl_dbsearch"_s), 15000);
            QCOMPARE(search.scopeKind(), u"schema"_s);
            QVERIFY(search.scopes().contains(u"public"_s));
            QVERIFY(!search.scopes().contains(u"pg_catalog"_s));
            QVERIFY(!search.scopes().contains(u"information_schema"_s));
            search.setSelectedScopes({u"owl_dbsearch"_s});
            search.start();
            QTRY_VERIFY_WITH_TIMEOUT(!search.isRunning(), 30000);
            QCOMPARE(found(), QStringList{notes + u": qty 1"_s});
            QCOMPARE(search.rowCount(), 1); // nothing from other schemas
            search.setSelectedScopes({u"public"_s});
            search.start();
            QTRY_VERIFY_WITH_TIMEOUT(!search.isRunning(), 30000);
            QCOMPARE(found(), QStringList{});
        } else {
            QTest::qWait(100);
            QCOMPARE(search.scopes(), QStringList());
        }

        Session *session = manager.session(info.id);
        QVERIFY(session && session->tabWorker(u"find-1"_s));
        search.release();
        QVERIFY(!session->tabWorker(u"find-1"_s));
        manager.close(info.id);
        exec(*admin,
             pg ? u"DROP SCHEMA IF EXISTS owl_dbsearch CASCADE"_s
                : u"DROP DATABASE IF EXISTS owl_dbsearch"_s);
    }

private slots:
    // Export (specs/export-import.md §3, decision 246) through a saved session: the engine's
    // types as JSON, a long value whole, and SQL INSERT run back into a copy of the table.
    void exportsData(const test::TestServer &server, const std::shared_ptr<IDriver> &driver)
    {
        const bool pg = driver->id() == u"postgres";
        std::unique_ptr<IConnection> admin = driver->createConnection();
        QVERIFY(admin->open(server.params));
        exec(*admin,
             pg ? u"DROP SCHEMA IF EXISTS owl_export CASCADE"_s
                : u"DROP DATABASE IF EXISTS owl_export"_s);
        exec(*admin, pg ? u"CREATE SCHEMA owl_export"_s : u"CREATE DATABASE owl_export"_s);
        const QString columns
            = u"(id INTEGER PRIMARY KEY, name TEXT, doc %1, amount NUMERIC(12,2), at %2, data %3, "
              u"big %4)"_s.arg(pg ? u"jsonb"_s : u"JSON"_s, pg ? u"timestamp"_s : u"DATETIME"_s,
                               pg ? u"bytea"_s : u"VARBINARY(16)"_s,
                               pg ? u"text"_s : u"LONGTEXT"_s);
        exec(*admin, u"CREATE TABLE owl_export.items "_s + columns);
        exec(*admin, u"CREATE TABLE owl_export.copy "_s + columns);
        exec(*admin,
             u"INSERT INTO owl_export.items VALUES (1, 'Alice ''A''', '{\"a\": 1}', 10.50, "
             u"'2026-12-18 10:00:00', %1, REPEAT('x', 100000)), "
             u"(2, NULL, NULL, NULL, NULL, NULL, NULL)"_s.arg(pg ? u"'\\xcafe'::bytea"_s
                                                                 : u"X'CAFE'"_s));

        QTemporaryDir dir;
        AppDatabase db(u"export-servers"_s);
        QString error;
        QVERIFY(db.open(dir.filePath(u"owlsql.db"_s), dir.filePath(u"backups"_s), &error));
        SessionStore store(db.database());
        DriverRegistry drivers;
        QVERIFY(drivers.add(driver));
        SessionManager manager(&store, &drivers, &m_secrets);
        const SessionInfo info = sessionFor(server, {});
        m_secrets.write(info.id, secret::Password, server.params.password);
        QVERIFY(store.saveSession(info));
        manager.open(info.id);
        QTRY_COMPARE_WITH_TIMEOUT(manager.state(info.id), u"connected"_s, 15000);

        ObjectPath path;
        if (pg)
            path = path.child({.kind = kind::Database, .name = server.params.database, .oid = {}})
                       .child({.kind = kind::Schema, .name = u"owl_export"_s, .oid = {}});
        else
            path = path.child({.kind = kind::Database, .name = u"owl_export"_s, .oid = {}});
        path = path.child({.kind = kind::Table, .name = u"items"_s, .oid = {}});

        DataExport json(&manager);
        json.setSessionId(info.id);
        json.setTable(path.toVariant());
        json.setOrderBy({QVariantMap{{u"column"_s, u"id"_s}, {u"descending"_s, false}}});
        json.setFormat(u"json"_s);
        json.setFile(dir.filePath(u"items.json"_s));
        json.start();
        QTRY_VERIFY_WITH_TIMEOUT(!json.isRunning(), 30000);
        QVERIFY2(json.state() == DataExport::State::Finished, qPrintable(json.error()));
        QFile file(dir.filePath(u"items.json"_s));
        QVERIFY(file.open(QIODevice::ReadOnly));
        const QJsonArray rows = QJsonDocument::fromJson(file.readAll()).array();
        QCOMPARE(rows.size(), 2);
        const QJsonObject first = rows.at(0).toObject();
        QCOMPARE(first.value(u"id"_s).toInteger(), 1);
        QCOMPARE(first.value(u"name"_s).toString(), u"Alice 'A'"_s);
        QCOMPARE(first.value(u"doc"_s).toObject().value(u"a"_s).toInteger(), 1);
        QCOMPARE(first.value(u"amount"_s).toString(), u"10.50"_s);
        QVERIFY(first.value(u"at"_s).toString().startsWith(u"2026-12-18"_s));
        QCOMPARE(first.value(u"data"_s).toString(), u"0xcafe"_s);
        QCOMPARE(first.value(u"big"_s).toString().size(), 100000); // whole
        QVERIFY(rows.at(1).toObject().value(u"name"_s).isNull());

        DataExport sql(&manager);
        sql.setSessionId(info.id);
        sql.setTable(path.toVariant());
        sql.setFormat(u"sql"_s);
        sql.setOptions({{u"table"_s, u"owl_export.copy"_s}, {u"rowsPerStatement"_s, 1}});
        sql.setFile(dir.filePath(u"items.sql"_s));
        sql.start();
        QTRY_VERIFY_WITH_TIMEOUT(!sql.isRunning(), 30000);
        QVERIFY2(sql.state() == DataExport::State::Finished, qPrintable(sql.error()));
        QFile script(dir.filePath(u"items.sql"_s));
        QVERIFY(script.open(QIODevice::ReadOnly));
        const QString text = QString::fromUtf8(script.readAll());
        for (const StatementSpan &span : driver->dialect().split(text))
            exec(*admin, text.mid(span.start, span.length));
        const QString check = u"SELECT id, name, doc, amount, at, data, %1(big) FROM owl_export.%2 "
                              u"ORDER BY id"_s;
        const QString length = pg ? u"length"_s : u"CHAR_LENGTH"_s;
        QCOMPARE(rowsOf(*admin, check.arg(length, u"copy"_s)),
                 rowsOf(*admin, check.arg(length, u"items"_s)));
        QCOMPARE(rowsOf(*admin, u"SELECT count(*) FROM owl_export.copy"_s), QStringList{u"2"_s});

        manager.close(info.id);
        exec(*admin, pg ? u"DROP SCHEMA owl_export CASCADE"_s : u"DROP DATABASE owl_export"_s);
    }

    void exportsPostgres()
    {
        need(m_pg);
        exportsData(m_pg, std::make_shared<postgres::PgDriver>());
    }

    void exportsMySql()
    {
        need(m_mysql);
        exportsData(m_mysql, std::make_shared<mysql::MySqlDriver>());
    }

    // Import CSV (specs/export-import.md §5, slice b1) on a server: values typed by the
    // columns (decimal, timestamp, date, boolean, binary), defaults, more than one batch; a
    // failing row named by its line with nothing kept (PostgreSQL aborts the transaction: the
    // batch's savepoint lets its rows be tried one by one); a wide table near the engine's limit
    // of bound parameters per statement.
    void importsData(const test::TestServer &server, const std::shared_ptr<IDriver> &driver)
    {
        const bool pg = driver->id() == u"postgres";
        std::unique_ptr<IConnection> admin = driver->createConnection();
        QVERIFY(admin->open(server.params));
        exec(*admin,
             pg ? u"DROP SCHEMA IF EXISTS owl_import CASCADE"_s
                : u"DROP DATABASE IF EXISTS owl_import"_s);
        exec(*admin, pg ? u"CREATE SCHEMA owl_import"_s : u"CREATE DATABASE owl_import"_s);
        exec(*admin,
             u"CREATE TABLE owl_import.items (id INTEGER PRIMARY KEY, name VARCHAR(40) NOT NULL, "
             u"amount NUMERIC(12,2), at %1, on_day DATE, flag BOOLEAN, data %2, "
             u"note VARCHAR(20) DEFAULT 'none')"_s.arg(pg ? u"timestamp"_s : u"DATETIME"_s,
                                                       pg ? u"bytea"_s : u"VARBINARY(16)"_s));
        QStringList wideColumns;
        for (int c = 1; c <= 200; ++c)
            wideColumns << u"c%1 INTEGER"_s.arg(c);
        exec(*admin, u"CREATE TABLE owl_import.wide (%1)"_s.arg(wideColumns.join(u", "_s)));

        QTemporaryDir dir;
        AppDatabase db(u"import-servers"_s);
        QString error;
        QVERIFY(db.open(dir.filePath(u"owlsql.db"_s), dir.filePath(u"backups"_s), &error));
        SessionStore store(db.database());
        DriverRegistry drivers;
        QVERIFY(drivers.add(driver));
        SessionManager manager(&store, &drivers, &m_secrets);
        const SessionInfo info = sessionFor(server, {});
        m_secrets.write(info.id, secret::Password, server.params.password);
        QVERIFY(store.saveSession(info));
        manager.open(info.id);
        QTRY_COMPARE_WITH_TIMEOUT(manager.state(info.id), u"connected"_s, 15000);

        const auto tablePath = [&](const QString &name) {
            ObjectPath path;
            if (pg)
                path = path.child(
                               {.kind = kind::Database, .name = server.params.database, .oid = {}})
                           .child({.kind = kind::Schema, .name = u"owl_import"_s, .oid = {}});
            else
                path = path.child({.kind = kind::Database, .name = u"owl_import"_s, .oid = {}});
            return path.child({.kind = kind::Table, .name = name, .oid = {}}).toVariant();
        };
        const auto writeFile = [&](const QString &name, const QByteArray &data) {
            QFile f(dir.filePath(name));
            if (f.open(QIODevice::WriteOnly))
                f.write(data);
            return dir.filePath(name);
        };
        const auto run = [&](CsvImport &import) {
            import.start();
            QTRY_VERIFY_WITH_TIMEOUT(!import.isRunning(), 60000);
        };

        QByteArray items = "id,name,amount,at,on_day,flag,data\n"
                           "1,\"Alice, \"\"A\"\"\",10.50,2026-12-18 10:00:00,2026-12-18,true,"
                           "0xcafe\n"
                           "2,Empty,,,,,\n";
        for (int i = 3; i <= 1200; ++i)
            items += QByteArray::number(i) + ",Item " + QByteArray::number(i) + ","
                + QByteArray::number(i) + ".25,2026-01-01 00:00:00,2026-01-02,"
                + (i % 2 ? "yes" : "no") + ",\n";
        CsvImport import(&manager);
        import.setSessionId(info.id);
        import.setTable(tablePath(u"items"_s));
        import.setFile(writeFile(u"items.csv"_s, items));
        import.preview(1);
        import.loadTable();
        QTRY_VERIFY_WITH_TIMEOUT(!import.mapping().isEmpty(), 10000);
        QCOMPARE(import.mapping().value(u"note"_s).toInt(), int(CsvImport::Default));
        run(import);
        QVERIFY2(import.state() == CsvImport::State::Finished, qPrintable(import.error()));
        QCOMPARE(import.rows(), 1200);
        const QString bin = pg ? u"encode(data, 'hex')"_s : u"HEX(data)"_s;
        const QString flag = pg ? u"flag::int"_s : u"flag"_s;
        QCOMPARE(rowsOf(*admin,
                        u"SELECT id, name, amount, at, on_day, %1, lower(%2), note "
                        u"FROM owl_import.items WHERE id <= 3 ORDER BY id"_s.arg(flag, bin)),
                 (QStringList{u"1|Alice, \"A\"|10.50|2026-12-18 10:00:00|2026-12-18|1|cafe|none"_s,
                              u"2|Empty|NULL|NULL|NULL|NULL|NULL|none"_s,
                              u"3|Item 3|3.25|2026-01-01 00:00:00|2026-01-02|1|NULL|none"_s}));
        QCOMPARE(rowsOf(*admin, u"SELECT count(*) FROM owl_import.items"_s),
                 QStringList{u"1200"_s});

        // A duplicate key on line 902: nothing kept, the table as it was.
        QByteArray again = "id,name\n";
        for (int i = 2001; i <= 2950; ++i)
            again += QByteArray::number(i == 2901 ? 5 : i) + ",Again\n";
        CsvImport failing(&manager);
        failing.setSessionId(info.id);
        failing.setTable(tablePath(u"items"_s));
        failing.setFile(writeFile(u"again.csv"_s, again));
        failing.setMapping({{u"id"_s, 0}, {u"name"_s, 1}});
        run(failing);
        QCOMPARE(failing.state(), CsvImport::State::Failed);
        QCOMPARE(failing.errorLine(), 902);
        QVERIFY2(failing.error().startsWith(u"Line 902: "_s), qPrintable(failing.error()));
        QCOMPARE(rowsOf(*admin, u"SELECT count(*) FROM owl_import.items"_s),
                 QStringList{u"1200"_s});

        // 200 columns: 327 rows per INSERT, 65 400 parameters each.
        QByteArray wide;
        for (int r = 0; r < 700; ++r) {
            QByteArrayList cells;
            for (int c = 1; c <= 200; ++c)
                cells << QByteArray::number(r * 1000 + c);
            wide += cells.join(',') + '\n';
        }
        CsvImport wideImport(&manager);
        wideImport.setSessionId(info.id);
        wideImport.setTable(tablePath(u"wide"_s));
        wideImport.setFile(writeFile(u"wide.csv"_s, wide));
        wideImport.setOptions({{u"header"_s, false}});
        QVariantMap byPosition;
        for (int c = 1; c <= 200; ++c)
            byPosition.insert(u"c%1"_s.arg(c), c - 1);
        wideImport.setMapping(byPosition);
        run(wideImport);
        QVERIFY2(wideImport.state() == CsvImport::State::Finished, qPrintable(wideImport.error()));
        QCOMPARE(rowsOf(*admin, u"SELECT count(*), sum(c200) FROM owl_import.wide"_s),
                 QStringList{u"700|%1"_s.arg(qint64{700} * 200 + qint64{1000} * (699 * 700 / 2))});

        // Into a new table (§4.1): the inferred types as the engine stores them; a failure drops
        // it (PostgreSQL: rolled back with the transaction; MySQL: dropped again).
        const auto newTable = [&](const QString &name, const QByteArray &data) {
            auto out = std::make_unique<CsvImport>(&manager);
            out->setSessionId(info.id);
            out->setTable(tablePath(name));
            out->setCreateTable(true);
            out->setFile(writeFile(name + u".csv"_s, data));
            out->setOptions(out->detect());
            out->setNewColumns(out->inferColumns(out->preview().value(u"rows"_s).toList()));
            out->setPrimaryKey(u"id"_s);
            return out;
        };
        auto created = newTable(u"fresh"_s,
                                "id,amount,paid,day,at,label\n"
                                "1,12.50,yes,2026-01-02,2026-01-02 10:00:00,a\n"
                                "2,,no,,,\n"
                                "3000000000,7.125,true,2026-01-03,2026-01-03T11:30:00,ccc\n");
        QStringList types;
        for (const QVariant &v : created->newColumns())
            types << v.toMap().value(u"type"_s).toString();
        QCOMPARE(types,
                 pg ? (QStringList{u"bigint"_s, u"numeric"_s, u"boolean"_s, u"date"_s,
                                   u"timestamp"_s, u"text"_s})
                    : (QStringList{u"bigint"_s, u"decimal(5,3)"_s, u"boolean"_s, u"date"_s,
                                   u"datetime"_s, u"varchar(255)"_s}));
        run(*created);
        QVERIFY2(created->state() == CsvImport::State::Finished, qPrintable(created->error()));
        QCOMPARE(
            rowsOf(*admin,
                   u"SELECT id, amount, %1, day, at, label FROM owl_import.fresh ORDER BY id"_s.arg(
                       pg ? u"paid::int"_s : u"paid"_s)),
            (QStringList{pg ? u"1|12.50|1|2026-01-02|2026-01-02 10:00:00|a"_s
                            : u"1|12.500|1|2026-01-02|2026-01-02 10:00:00|a"_s,
                         u"2|NULL|0|NULL|NULL|NULL"_s,
                         u"3000000000|7.125|1|2026-01-03|2026-01-03 11:30:00|ccc"_s}));

        auto dropped = newTable(u"dropped"_s, "id,name\n1,a\n1,b\n");
        run(*dropped);
        QCOMPARE(dropped->state(), CsvImport::State::Failed);
        QCOMPARE(dropped->errorLine(), 3);
        QCOMPARE(rowsOf(*admin,
                        u"SELECT count(*) FROM information_schema.tables WHERE table_schema = "
                        u"'owl_import' AND table_name = 'dropped'"_s),
                 QStringList{u"0"_s});

        manager.close(info.id);
        exec(*admin, pg ? u"DROP SCHEMA owl_import CASCADE"_s : u"DROP DATABASE owl_import"_s);
    }

    // Functions and procedures through the object editor and Drop… / Rename… (decision 257):
    // created, read, changed in place, given another argument (the tab follows the new one),
    // renamed and dropped; Run…'s call; the views calling a function.
    void editsRoutines(const test::TestServer &server, const std::shared_ptr<IDriver> &driver)
    {
        const bool pg = driver->id() == u"postgres";
        {
            std::unique_ptr<IConnection> admin = driver->createConnection();
            QVERIFY(admin->open(server.params));
            exec(*admin,
                 pg ? u"DROP SCHEMA IF EXISTS owl_fn CASCADE"_s
                    : u"DROP DATABASE IF EXISTS owl_fn"_s);
            exec(*admin, pg ? u"CREATE SCHEMA owl_fn"_s : u"CREATE DATABASE owl_fn"_s);
        }
        QTemporaryDir dir;
        AppDatabase db(u"routine-servers"_s);
        QString error;
        QVERIFY(db.open(dir.filePath(u"owlsql.db"_s), dir.filePath(u"backups"_s), &error));
        SessionStore store(db.database());
        DriverRegistry drivers;
        QVERIFY(drivers.add(driver));
        SessionManager manager(&store, &drivers, &m_secrets);
        const SessionInfo info = sessionFor(server, {});
        m_secrets.write(info.id, secret::Password, server.params.password);
        QVERIFY(store.saveSession(info));
        manager.open(info.id);
        QTRY_COMPARE_WITH_TIMEOUT(manager.state(info.id), u"connected"_s, 15000);
        ObjectPath container;
        if (pg)
            container
                = ObjectPath{}
                      .child({.kind = kind::Database, .name = server.params.database, .oid = {}})
                      .child({.kind = kind::Schema, .name = u"owl_fn"_s, .oid = {}});
        else
            container
                = ObjectPath{}.child({.kind = kind::Database, .name = u"owl_fn"_s, .oid = {}});
        const ObjectPath functions
            = container.child({.kind = kind::Group, .name = group::Functions, .oid = {}});
        const auto argument = [](const QString &name, const QString &type) {
            return QVariantMap{{u"mode"_s, u"IN"_s}, {u"name"_s, name}, {u"type"_s, type}};
        };

        // New: a body to start from, then a name, an argument and a return type.
        ObjectEditor created(&manager);
        created.setSessionId(info.id);
        created.setPath(
            functions.child({.kind = kind::Function, .name = {}, .oid = {}}).toVariant());
        created.componentComplete();
        QTRY_VERIFY(created.isLoaded());
        QCOMPARE(created.lockReason(), QString());
        QVERIFY(!created.values().value(u"body"_s).toString().isEmpty());
        QTRY_VERIFY_WITH_TIMEOUT(!created.types().isEmpty(), 15000);
        QVERIFY(!created.languages().isEmpty());
        QVERIFY(created.set(u"name"_s, u"twice"_s));
        QVERIFY(created.set(u"arguments"_s, QVariantList{argument(u"x"_s, u"integer"_s)}));
        QVERIFY(created.set(u"returnType"_s, u"integer"_s));
        if (pg) {
            QVERIFY(created.set(u"language"_s, u"sql"_s));
            QVERIFY(created.set(u"body"_s, u"SELECT x * 2"_s));
            QVERIFY(created.set(u"volatility"_s, u"IMMUTABLE"_s));
            QVERIFY(!created.set(u"deterministic"_s, true)); // MySQL's
        } else {
            QVERIFY(created.set(u"body"_s, u"RETURN x * 2"_s));
            QVERIFY(created.set(u"deterministic"_s, true));
            QVERIFY(!created.set(u"volatility"_s, u"IMMUTABLE"_s)); // PostgreSQL's
        }
        QCOMPARE(created.statements().size(), 1);
        QVERIFY2(created.previewError().isEmpty(), qPrintable(created.previewError()));
        QSignalSpy createdSpy(&created, &ObjectEditor::applied);
        created.apply();
        QTRY_COMPARE_WITH_TIMEOUT(createdSpy.count(), 1, 15000);
        QVERIFY2(created.applyError().isEmpty(), qPrintable(created.applyError()));
        const ObjectPath twicePath = ObjectPath::fromVariant(createdSpy.first().first().toList());
        QCOMPARE(twicePath.last().name, u"twice"_s);
        if (pg) // found again by its argument types: the tree's OID
            QVERIFY2(!twicePath.last().oid.isEmpty() && !twicePath.last().oid.startsWith(u'('),
                     qPrintable(twicePath.last().oid));

        // A view calls it.
        {
            std::unique_ptr<IConnection> admin = driver->createConnection();
            QVERIFY(admin->open(server.params));
            exec(*admin, u"CREATE VIEW owl_fn.doubled AS SELECT owl_fn.twice(21) AS v"_s);
        }

        // Open it: read back, Run…'s call, the view in its dependencies.
        ObjectEditor editor(&manager);
        editor.setSessionId(info.id);
        editor.setPath(twicePath.toVariant());
        editor.componentComplete();
        QTRY_VERIFY_WITH_TIMEOUT(editor.isLoaded(), 15000);
        QCOMPARE(editor.lockReason(), QString());
        QCOMPARE(editor.original().value(u"arguments"_s).toList().size(), 1);
        QCOMPARE(editor.callText(),
                 pg ? u"SELECT \"owl_fn\".\"twice\"(:x)"_s : u"SELECT `owl_fn`.`twice`(:x)"_s);
        QVERIFY(!editor.ddl().isEmpty());
        if (editor.dependenciesError().isEmpty()) {
            QCOMPARE(editor.dependencies().size(), 1);
            QCOMPARE(editor.dependencies().first().toMap().value(u"name"_s).toString(),
                     u"doubled"_s);
            QVERIFY(editor.dependencies().first().toMap().value(u"usedBy"_s).toBool());
        }

        // A new body and comment: replaced in place on PostgreSQL, dropped and created on MySQL.
        QVERIFY(editor.set(u"body"_s, pg ? u"SELECT x * 3"_s : u"RETURN x * 3"_s));
        QVERIFY(editor.set(u"comment"_s, u"Triples"_s));
        QCOMPARE(editor.destructive().isEmpty(), pg);
        QSignalSpy applied(&editor, &ObjectEditor::applied);
        editor.apply();
        QTRY_COMPARE_WITH_TIMEOUT(applied.count(), 1, 15000);
        QVERIFY2(editor.applyError().isEmpty(), qPrintable(editor.applyError()));
        QTRY_VERIFY_WITH_TIMEOUT(editor.original().value(u"comment"_s).toString() == u"Triples"_s
                                     && !editor.isLoading(),
                                 15000);

        // Another argument: dropped and created (destructive), the tab on the new one.
        if (pg) {
            QVERIFY(editor.set(
                u"arguments"_s,
                QVariantList{argument(u"x"_s, u"integer"_s), argument(u"y"_s, u"integer"_s)}));
            QVERIFY(editor.set(u"body"_s, u"SELECT x * y"_s));
            QCOMPARE(editor.destructive().size(), 1);
            // The view depends on it: PostgreSQL refuses until the view goes.
            editor.apply();
            QTRY_COMPARE_WITH_TIMEOUT(applied.count() + (editor.applyError().isEmpty() ? 0 : 1), 2,
                                      15000);
            QVERIFY(!editor.applyError().isEmpty());
            {
                std::unique_ptr<IConnection> admin = driver->createConnection();
                QVERIFY(admin->open(server.params));
                exec(*admin, u"DROP VIEW owl_fn.doubled"_s);
            }
            editor.apply();
            QTRY_COMPARE_WITH_TIMEOUT(applied.count(), 2, 15000);
            QVERIFY2(editor.applyError().isEmpty(), qPrintable(editor.applyError()));
            const ObjectPath moved = ObjectPath::fromVariant(applied.last().first().toList());
            QVERIFY(moved.last().oid != twicePath.last().oid);
            QVERIFY(!moved.last().oid.startsWith(u'('));
            QTRY_VERIFY_WITH_TIMEOUT(editor.original().value(u"arguments"_s).toList().size() == 2
                                         && !editor.isLoading(),
                                     15000);
            QCOMPARE(editor.callText(), u"SELECT \"owl_fn\".\"twice\"(:x, :y)"_s);
        }

        // Rename…, then Drop… (by its arguments on PostgreSQL).
        const ObjectPath current = ObjectPath::fromVariant(editor.path());
        ObjectAction rename(&manager);
        rename.prepare(info.id, current.toVariant(), u"rename"_s);
        QTRY_VERIFY_WITH_TIMEOUT(!rename.isLoading(), 15000);
        QCOMPARE(rename.lockReason(), QString());
        rename.setNewName(u"times"_s);
        QCOMPARE(rename.statements().size(), pg ? 1 : 2);
        QSignalSpy renamed(&rename, &ObjectAction::done);
        rename.run();
        QTRY_COMPARE_WITH_TIMEOUT(renamed.count(), 1, 15000);
        QCOMPARE(rename.error(), QString());
        const ObjectPath timesPath = ObjectPath::fromVariant(renamed.first().first().toList());
        QCOMPARE(timesPath.last().name, u"times"_s);
        ObjectAction drop(&manager);
        drop.prepare(info.id, timesPath.toVariant(), u"drop"_s);
        QTRY_VERIFY_WITH_TIMEOUT(!drop.isLoading(), 15000);
        QCOMPARE(drop.lockReason(), QString());
        QCOMPARE(drop.statements(),
                 QStringList{pg ? u"DROP FUNCTION \"owl_fn\".\"times\"(IN \"x\" integer, IN \"y\" "
                                  "integer)"_s
                                : u"DROP FUNCTION `owl_fn`.`times`"_s});
        QSignalSpy dropped(&drop, &ObjectAction::done);
        drop.run();
        QTRY_COMPARE_WITH_TIMEOUT(dropped.count(), 1, 15000);
        QCOMPARE(drop.error(), QString());

        // A procedure: created and dropped.
        ObjectEditor procedure(&manager);
        procedure.setSessionId(info.id);
        procedure.setPath(
            container.child({.kind = kind::Group, .name = group::Procedures, .oid = {}})
                .child({.kind = kind::Procedure, .name = {}, .oid = {}})
                .toVariant());
        procedure.componentComplete();
        QTRY_VERIFY(procedure.isLoaded());
        QVERIFY(!procedure.set(u"returnType"_s, u"integer"_s));
        QVERIFY(procedure.set(u"name"_s, u"bump"_s));
        QVERIFY(
            procedure.set(u"arguments"_s,
                          QVariantList{QVariantMap{{u"mode"_s, u"INOUT"_s},
                                                   {u"name"_s, u"n"_s},
                                                   {u"type"_s, pg ? u"integer"_s : u"INT"_s}}}));
        QVERIFY(procedure.set(u"body"_s, pg ? u"BEGIN n := n + 1; END;"_s : u"SET n = n + 1"_s));
        QSignalSpy procedureApplied(&procedure, &ObjectEditor::applied);
        procedure.apply();
        QTRY_COMPARE_WITH_TIMEOUT(procedureApplied.count(), 1, 15000);
        QVERIFY2(procedure.applyError().isEmpty(), qPrintable(procedure.applyError()));
        QTRY_VERIFY_WITH_TIMEOUT(!procedure.isCreating() && !procedure.isLoading()
                                     && procedure.error().isEmpty()
                                     && procedure.original().value(u"name"_s) == u"bump"_s,
                                 15000);
        QCOMPARE(procedure.callText(),
                 pg ? u"CALL \"owl_fn\".\"bump\"(:n)"_s : u"CALL `owl_fn`.`bump`(:n)"_s);
        manager.close(info.id);
    }

    void editsRoutinesPostgres()
    {
        need(m_pg);
        editsRoutines(m_pg, std::make_shared<postgres::PgDriver>());
    }

    void editsRoutinesMySql()
    {
        need(m_mysql);
        editsRoutines(m_mysql, std::make_shared<mysql::MySqlDriver>());
    }

    // Triggers through the object editor and Drop… / Rename… (decision 259): created under a
    // table (a function on PostgreSQL, a body on MySQL), changed, renamed (the same trigger on
    // PostgreSQL), dropped. On MySQL, an event too: created, rescheduled, renamed, dropped.
    void editsTriggers(const test::TestServer &server, const std::shared_ptr<IDriver> &driver)
    {
        const bool pg = driver->id() == u"postgres";
        {
            std::unique_ptr<IConnection> admin = driver->createConnection();
            QVERIFY(admin->open(server.params));
            exec(*admin,
                 pg ? u"DROP SCHEMA IF EXISTS owl_trg CASCADE"_s
                    : u"DROP DATABASE IF EXISTS owl_trg"_s);
            exec(*admin, pg ? u"CREATE SCHEMA owl_trg"_s : u"CREATE DATABASE owl_trg"_s);
            exec(*admin,
                 u"CREATE TABLE owl_trg.item (id INTEGER PRIMARY KEY, price NUMERIC(8, 2), "
                 "touched INTEGER)"_s);
            if (pg)
                exec(*admin,
                     u"CREATE FUNCTION owl_trg.touch() RETURNS trigger LANGUAGE plpgsql "
                     "AS $$ BEGIN NEW.touched := 1; RETURN NEW; END $$"_s);
        }
        QTemporaryDir dir;
        AppDatabase db(u"trigger-servers"_s);
        QString error;
        QVERIFY(db.open(dir.filePath(u"owlsql.db"_s), dir.filePath(u"backups"_s), &error));
        SessionStore store(db.database());
        DriverRegistry drivers;
        QVERIFY(drivers.add(driver));
        SessionManager manager(&store, &drivers, &m_secrets);
        const SessionInfo info = sessionFor(server, {});
        m_secrets.write(info.id, secret::Password, server.params.password);
        QVERIFY(store.saveSession(info));
        manager.open(info.id);
        QTRY_COMPARE_WITH_TIMEOUT(manager.state(info.id), u"connected"_s, 15000);
        ObjectPath container;
        if (pg)
            container
                = ObjectPath{}
                      .child({.kind = kind::Database, .name = server.params.database, .oid = {}})
                      .child({.kind = kind::Schema, .name = u"owl_trg"_s, .oid = {}});
        else
            container
                = ObjectPath{}.child({.kind = kind::Database, .name = u"owl_trg"_s, .oid = {}});
        const ObjectPath triggers
            = container.child({.kind = kind::Group, .name = group::Tables, .oid = {}})
                  .child({.kind = kind::Table, .name = u"item"_s, .oid = {}})
                  .child({.kind = kind::Group, .name = group::Triggers, .oid = {}});

        // New, under the table: it starts on that table.
        ObjectEditor created(&manager);
        created.setSessionId(info.id);
        created.setPath(triggers.child({.kind = kind::Trigger, .name = {}, .oid = {}}).toVariant());
        created.componentComplete();
        QTRY_VERIFY(created.isLoaded());
        QCOMPARE(created.lockReason(), QString());
        QCOMPARE(created.values().value(u"table"_s).toString(), u"item"_s);
        QTRY_VERIFY_WITH_TIMEOUT(created.tables().contains(u"item"_s), 15000);
        QVERIFY(created.set(u"name"_s, u"item_touch"_s));
        QVERIFY(created.set(u"events"_s, QStringList{u"UPDATE"_s}));
        if (pg) {
            QVERIFY(created.triggerFunctions().contains(u"owl_trg.touch"_s));
            QVERIFY(created.set(u"function"_s, u"owl_trg.touch"_s));
            QVERIFY(created.set(u"when"_s, u"new.price > 0"_s));
            QVERIFY(!created.set(u"order"_s, u"FOLLOWS"_s)); // MySQL's
        } else {
            QVERIFY(created.set(u"body"_s, u"SET NEW.touched = 1"_s));
            QVERIFY(!created.set(u"when"_s, u"NEW.price > 0"_s)); // PostgreSQL's
        }
        QVERIFY2(created.previewError().isEmpty(), qPrintable(created.previewError()));
        QCOMPARE(created.statements().size(), 1);
        QSignalSpy createdSpy(&created, &ObjectEditor::applied);
        created.apply();
        QTRY_COMPARE_WITH_TIMEOUT(createdSpy.count(), 1, 15000);
        QVERIFY2(created.applyError().isEmpty(), qPrintable(created.applyError()));
        const ObjectPath touchPath = ObjectPath::fromVariant(createdSpy.first().first().toList());
        QCOMPARE(touchPath.last().name, u"item_touch"_s);
        QCOMPARE(touchPath.last().oid.isEmpty(), !pg); // found again: the tree's OID

        // Open it, change its timing: dropped and created (one transaction on PostgreSQL).
        ObjectEditor editor(&manager);
        editor.setSessionId(info.id);
        editor.setPath(touchPath.toVariant());
        editor.componentComplete();
        QTRY_VERIFY_WITH_TIMEOUT(editor.isLoaded(), 15000);
        QCOMPARE(editor.lockReason(), QString());
        QCOMPARE(editor.original().value(u"timing"_s).toString(), u"BEFORE"_s);
        QCOMPARE(editor.original().value(u"events"_s).toStringList(), QStringList{u"UPDATE"_s});
        QVERIFY(!editor.ddl().isEmpty());
        QVERIFY(editor.set(u"events"_s, QStringList{u"INSERT"_s, u"UPDATE"_s}));
        QCOMPARE(editor.previewError().isEmpty(), pg); // one event per MySQL trigger
        if (!pg) {
            QVERIFY(editor.set(u"events"_s, QStringList{u"INSERT"_s}));
            QVERIFY2(editor.previewError().isEmpty(), qPrintable(editor.previewError()));
        }
        QCOMPARE(editor.destructive().isEmpty(), pg);
        QSignalSpy applied(&editor, &ObjectEditor::applied);
        editor.apply();
        QTRY_COMPARE_WITH_TIMEOUT(applied.count(), 1, 15000);
        QVERIFY2(editor.applyError().isEmpty(), qPrintable(editor.applyError()));
        QTRY_VERIFY_WITH_TIMEOUT(
            editor.original().value(u"events"_s).toStringList().contains(u"INSERT"_s)
                && !editor.isLoading(),
            15000);

        // Rename…: in place on PostgreSQL (the OID stays), dropped and created on MySQL.
        const ObjectPath current = ObjectPath::fromVariant(editor.path());
        ObjectAction rename(&manager);
        rename.prepare(info.id, current.toVariant(), u"rename"_s);
        QTRY_VERIFY_WITH_TIMEOUT(!rename.isLoading(), 15000);
        QCOMPARE(rename.lockReason(), QString());
        rename.setNewName(u"item_stamp"_s);
        QCOMPARE(rename.statements().size(), pg ? 1 : 2);
        QSignalSpy renamed(&rename, &ObjectAction::done);
        rename.run();
        QTRY_COMPARE_WITH_TIMEOUT(renamed.count(), 1, 15000);
        QCOMPARE(rename.error(), QString());
        const ObjectPath stampPath = ObjectPath::fromVariant(renamed.first().first().toList());
        QCOMPARE(stampPath.last().name, u"item_stamp"_s);
        if (pg)
            QCOMPARE(stampPath.last().oid, current.last().oid);

        ObjectAction drop(&manager);
        drop.prepare(info.id, stampPath.toVariant(), u"drop"_s);
        QTRY_VERIFY_WITH_TIMEOUT(!drop.isLoading(), 15000);
        QCOMPARE(drop.lockReason(), QString());
        QCOMPARE(drop.statements(),
                 QStringList{pg ? u"DROP TRIGGER \"item_stamp\" ON \"owl_trg\".\"item\""_s
                                : u"DROP TRIGGER `owl_trg`.`item_stamp`"_s});
        QSignalSpy dropped(&drop, &ObjectAction::done);
        drop.run();
        QTRY_COMPARE_WITH_TIMEOUT(dropped.count(), 1, 15000);
        QCOMPARE(drop.error(), QString());

        if (!pg) {
            const ObjectPath events
                = container.child({.kind = kind::Group, .name = group::Events, .oid = {}});
            ObjectEditor event(&manager);
            event.setSessionId(info.id);
            event.setPath(events.child({.kind = kind::Event, .name = {}, .oid = {}}).toVariant());
            event.componentComplete();
            QTRY_VERIFY(event.isLoaded());
            QCOMPARE(event.lockReason(), QString());
            QCOMPARE(event.values().value(u"unit"_s).toString(), u"DAY"_s);
            QVERIFY(event.set(u"name"_s, u"nightly"_s));
            QVERIFY(event.set(u"body"_s, u"UPDATE owl_trg.item SET touched = 0"_s));
            QVERIFY(event.set(u"status"_s, u"DISABLED"_s));
            QVERIFY2(event.previewError().isEmpty(), qPrintable(event.previewError()));
            QSignalSpy eventApplied(&event, &ObjectEditor::applied);
            event.apply();
            QTRY_COMPARE_WITH_TIMEOUT(eventApplied.count(), 1, 15000);
            QVERIFY2(event.applyError().isEmpty(), qPrintable(event.applyError()));
            QTRY_VERIFY_WITH_TIMEOUT(!event.isCreating() && !event.isLoading()
                                         && event.original().value(u"name"_s) == u"nightly"_s,
                                     15000);
            QCOMPARE(event.original().value(u"status"_s).toString(), u"DISABLED"_s);
            // Every 2 hours: one ALTER EVENT.
            QVERIFY(event.set(u"interval"_s, u"2"_s));
            QVERIFY(event.set(u"unit"_s, u"HOUR"_s));
            QCOMPARE(event.statements().size(), 1);
            QVERIFY(event.destructive().isEmpty());
            event.apply();
            QTRY_COMPARE_WITH_TIMEOUT(eventApplied.count(), 2, 15000);
            QVERIFY2(event.applyError().isEmpty(), qPrintable(event.applyError()));
            QTRY_VERIFY_WITH_TIMEOUT(
                event.original().value(u"unit"_s) == u"HOUR"_s && !event.isLoading(), 15000);

            const ObjectPath nightly = ObjectPath::fromVariant(event.path());
            ObjectAction renameEvent(&manager);
            renameEvent.prepare(info.id, nightly.toVariant(), u"rename"_s);
            QTRY_VERIFY_WITH_TIMEOUT(!renameEvent.isLoading(), 15000);
            QCOMPARE(renameEvent.lockReason(), QString());
            renameEvent.setNewName(u"bihourly"_s);
            QCOMPARE(renameEvent.statements().size(), 1);
            QSignalSpy eventRenamed(&renameEvent, &ObjectAction::done);
            renameEvent.run();
            QTRY_COMPARE_WITH_TIMEOUT(eventRenamed.count(), 1, 15000);
            QCOMPARE(renameEvent.error(), QString());
            const ObjectPath bihourly
                = ObjectPath::fromVariant(eventRenamed.first().first().toList());
            QCOMPARE(bihourly.last().name, u"bihourly"_s);
            ObjectAction dropEvent(&manager);
            dropEvent.prepare(info.id, bihourly.toVariant(), u"drop"_s);
            QTRY_VERIFY_WITH_TIMEOUT(!dropEvent.isLoading(), 15000);
            QCOMPARE(dropEvent.statements(), QStringList{u"DROP EVENT `owl_trg`.`bihourly`"_s});
            QSignalSpy eventDropped(&dropEvent, &ObjectAction::done);
            dropEvent.run();
            QTRY_COMPARE_WITH_TIMEOUT(eventDropped.count(), 1, 15000);
            QCOMPARE(dropEvent.error(), QString());
        }
        manager.close(info.id);
        std::unique_ptr<IConnection> admin = driver->createConnection();
        QVERIFY(admin->open(server.params));
        exec(*admin, pg ? u"DROP SCHEMA owl_trg CASCADE"_s : u"DROP DATABASE owl_trg"_s);
    }

    void editsTriggersPostgres()
    {
        need(m_pg);
        editsTriggers(m_pg, std::make_shared<postgres::PgDriver>());
    }

    void editsTriggersMySql()
    {
        need(m_mysql);
        editsTriggers(m_mysql, std::make_shared<mysql::MySqlDriver>());
    }

    // A materialized view through the object editor and Drop… / Rename… / Refresh…
    // (database-objects.md §3.1, decision 256): created with an index, its rows and indexes
    // changed in place, its dependencies listed, refreshed concurrently, renamed and dropped.
    void editsMaterializedViewPostgres()
    {
        need(m_pg);
        auto driver = std::make_shared<postgres::PgDriver>();
        {
            std::unique_ptr<IConnection> admin = driver->createConnection();
            QVERIFY(admin->open(m_pg.params));
            exec(*admin, u"DROP SCHEMA IF EXISTS owl_mv CASCADE"_s);
            exec(*admin, u"CREATE SCHEMA owl_mv"_s);
            exec(*admin,
                 u"CREATE TABLE owl_mv.sale (id INTEGER PRIMARY KEY, region TEXT, "
                 u"amount NUMERIC)"_s);
            exec(*admin,
                 u"INSERT INTO owl_mv.sale VALUES (1, 'north', 10), (2, 'south', 5), "
                 u"(3, 'north', 7)"_s);
        }
        QTemporaryDir dir;
        AppDatabase db(u"matview-servers"_s);
        QString error;
        QVERIFY(db.open(dir.filePath(u"owlsql.db"_s), dir.filePath(u"backups"_s), &error));
        SessionStore store(db.database());
        DriverRegistry drivers;
        QVERIFY(drivers.add(driver));
        SessionManager manager(&store, &drivers, &m_secrets);
        const SessionInfo info = sessionFor(m_pg, {});
        m_secrets.write(info.id, secret::Password, m_pg.params.password);
        QVERIFY(store.saveSession(info));
        manager.open(info.id);
        QTRY_COMPARE_WITH_TIMEOUT(manager.state(info.id), u"connected"_s, 15000);
        const ObjectPath group
            = ObjectPath{}
                  .child({.kind = kind::Database, .name = m_pg.params.database, .oid = {}})
                  .child({.kind = kind::Schema, .name = u"owl_mv"_s, .oid = {}})
                  .child({.kind = kind::Group, .name = group::MaterializedViews, .oid = {}});
        const auto pathOf = [&](const QString &name) {
            return group.child({.kind = kind::MaterializedView, .name = name, .oid = {}});
        };

        // New, with a unique index.
        ObjectEditor created(&manager);
        created.setSessionId(info.id);
        created.setPath(pathOf({}).toVariant());
        created.componentComplete();
        QTRY_VERIFY(created.isLoaded());
        QCOMPARE(created.lockReason(), QString());
        QVERIFY(created.set(u"name"_s, u"by_region"_s));
        QVERIFY(created.set(u"query"_s,
                            u"SELECT region, sum(amount) AS total FROM owl_mv.sale "
                            u"GROUP BY region"_s));
        QVERIFY(!created.set(u"checkOption"_s, u"LOCAL"_s)); // a view's option
        const int index = created.addIndex();
        QCOMPARE(index, 0);
        QVERIFY(created.setIndexValue(index, u"columns"_s, QStringList{u"region"_s}));
        QVERIFY(created.setIndexValue(index, u"unique"_s, true));
        QCOMPARE(created.indexes().first().toMap().value(u"state"_s).toString(), u"new"_s);
        QCOMPARE(created.statements().size(), 2);
        QVERIFY(created.statements().last().startsWith(u"CREATE UNIQUE INDEX \"by_region_idx\""_s));
        created.apply();
        QTRY_VERIFY_WITH_TIMEOUT(!created.isApplying(), 15000);
        QVERIFY2(created.applyError().isEmpty(), qPrintable(created.applyError()));
        QTRY_VERIFY(!created.isCreating());

        // Open it: indexes, dependencies, index methods; WITH NO DATA and a second index.
        ObjectEditor editor(&manager);
        editor.setSessionId(info.id);
        editor.setPath(pathOf(u"by_region"_s).toVariant());
        editor.componentComplete();
        QTRY_VERIFY_WITH_TIMEOUT(editor.isLoaded(), 15000);
        QCOMPARE(editor.lockReason(), QString());
        QCOMPARE(editor.indexes().size(), 1);
        QVERIFY(editor.indexMethods().contains(u"btree"_s));
        QCOMPARE(editor.dependencies().size(), 1);
        QCOMPARE(editor.dependencies().first().toMap().value(u"name"_s).toString(), u"sale"_s);
        QVERIFY(!editor.dependencies().first().toMap().value(u"usedBy"_s).toBool());
        QVERIFY(editor.set(u"withData"_s, false));
        const int second = editor.addIndex();
        QVERIFY(editor.setIndexValue(second, u"columns"_s, QStringList{u"total DESC"_s}));
        QCOMPARE(editor.changeCount(), 2);
        QVERIFY(editor.destructive().isEmpty());
        editor.apply();
        QTRY_VERIFY_WITH_TIMEOUT(!editor.isApplying(), 15000);
        QVERIFY2(editor.applyError().isEmpty(), qPrintable(editor.applyError()));
        QTRY_VERIFY_WITH_TIMEOUT(editor.indexes().size() == 2
                                     && !editor.original().value(u"withData"_s).toBool(),
                                 15000);
        // A removed index is listed until Apply; a new query recreates the view.
        editor.removeIndex(1);
        QCOMPARE(editor.indexes().at(1).toMap().value(u"state"_s).toString(), u"removed"_s);
        editor.removeIndex(1); // restored
        QCOMPARE(editor.changeCount(), 0);
        QVERIFY(editor.set(u"query"_s,
                           u"SELECT region, count(*) AS total FROM owl_mv.sale "
                           u"GROUP BY region"_s));
        QCOMPARE(editor.destructive().size(), 1);
        editor.discard();

        // Refresh…: filled again, concurrently once it has rows and its unique index.
        ObjectAction refresh(&manager);
        refresh.prepare(info.id, pathOf(u"by_region"_s).toVariant(), u"refresh"_s);
        QTRY_VERIFY_WITH_TIMEOUT(!refresh.isLoading(), 15000);
        QCOMPARE(refresh.lockReason(), QString());
        QVERIFY(!refresh.canConcurrently()); // no rows yet
        QCOMPARE(refresh.statements(),
                 QStringList{u"REFRESH MATERIALIZED VIEW \"owl_mv\".\"by_region\""_s});
        QSignalSpy refreshed(&refresh, &ObjectAction::done);
        refresh.run();
        QTRY_COMPARE_WITH_TIMEOUT(refreshed.count(), 1, 15000);
        QCOMPARE(refresh.error(), QString());
        refresh.prepare(info.id, pathOf(u"by_region"_s).toVariant(), u"refresh"_s);
        QTRY_VERIFY_WITH_TIMEOUT(!refresh.isLoading(), 15000);
        QVERIFY(refresh.canConcurrently());
        refresh.setConcurrently(true);
        QVERIFY(refresh.statements().first().contains(u"CONCURRENTLY"_s));
        refresh.run();
        QTRY_COMPARE_WITH_TIMEOUT(refreshed.count(), 2, 15000);
        QCOMPARE(refresh.error(), QString());

        // Rename…, then Drop….
        ObjectAction rename(&manager);
        rename.prepare(info.id, pathOf(u"by_region"_s).toVariant(), u"rename"_s);
        QTRY_VERIFY_WITH_TIMEOUT(!rename.isLoading(), 15000);
        rename.setNewName(u"per_region"_s);
        QCOMPARE(rename.statements(),
                 QStringList{u"ALTER MATERIALIZED VIEW \"owl_mv\".\"by_region\" RENAME TO "
                             u"\"per_region\""_s});
        QSignalSpy renamed(&rename, &ObjectAction::done);
        rename.run();
        QTRY_COMPARE_WITH_TIMEOUT(renamed.count(), 1, 15000);
        QCOMPARE(rename.error(), QString());
        ObjectAction drop(&manager);
        drop.prepare(info.id, pathOf(u"per_region"_s).toVariant(), u"drop"_s);
        QVERIFY(drop.canCascade());
        QCOMPARE(drop.statements(),
                 QStringList{u"DROP MATERIALIZED VIEW \"owl_mv\".\"per_region\""_s});
        QSignalSpy dropped(&drop, &ObjectAction::done);
        drop.run();
        QTRY_COMPARE_WITH_TIMEOUT(dropped.count(), 1, 15000);
        QCOMPARE(drop.error(), QString());
        manager.close(info.id);
    }

    // A sequence through the object editor and Rename… / Set value… / Drop… (decision 261):
    // created owned by a column, its options changed in one ALTER SEQUENCE, its dependents
    // listed, renamed (the OID kept), restarted and dropped.
    void editsSequencePostgres()
    {
        need(m_pg);
        auto driver = std::make_shared<postgres::PgDriver>();
        {
            std::unique_ptr<IConnection> admin = driver->createConnection();
            QVERIFY(admin->open(m_pg.params));
            exec(*admin, u"DROP SCHEMA IF EXISTS owl_seq CASCADE"_s);
            exec(*admin, u"CREATE SCHEMA owl_seq"_s);
            exec(*admin, u"CREATE TABLE owl_seq.ticket (no bigint PRIMARY KEY, note text)"_s);
        }
        QTemporaryDir dir;
        AppDatabase db(u"sequence-servers"_s);
        QString error;
        QVERIFY(db.open(dir.filePath(u"owlsql.db"_s), dir.filePath(u"backups"_s), &error));
        SessionStore store(db.database());
        DriverRegistry drivers;
        QVERIFY(drivers.add(driver));
        SessionManager manager(&store, &drivers, &m_secrets);
        const SessionInfo info = sessionFor(m_pg, {});
        m_secrets.write(info.id, secret::Password, m_pg.params.password);
        QVERIFY(store.saveSession(info));
        manager.open(info.id);
        QTRY_COMPARE_WITH_TIMEOUT(manager.state(info.id), u"connected"_s, 15000);
        const ObjectPath group
            = ObjectPath{}
                  .child({.kind = kind::Database, .name = m_pg.params.database, .oid = {}})
                  .child({.kind = kind::Schema, .name = u"owl_seq"_s, .oid = {}})
                  .child({.kind = kind::Group, .name = group::Sequences, .oid = {}});
        const auto pathOf = [&](const QString &name) {
            return group.child({.kind = kind::Sequence, .name = name, .oid = {}});
        };

        // New: a bigint counting from 1000, owned by ticket.no.
        ObjectEditor created(&manager);
        created.setSessionId(info.id);
        created.setPath(pathOf({}).toVariant());
        created.componentComplete();
        QTRY_VERIFY(created.isLoaded());
        QCOMPARE(created.lockReason(), QString());
        QCOMPARE(created.values().value(u"dataType"_s).toString(), u"bigint"_s);
        QTRY_VERIFY(created.tables().contains(u"ticket"_s));
        QVERIFY(created.set(u"name"_s, u"ticket_no"_s));
        QVERIFY(created.set(u"start"_s, u"1000"_s));
        QVERIFY(created.set(u"ownedByTable"_s, u"ticket"_s));
        QVERIFY(created.set(u"ownedByColumn"_s, u"no"_s));
        QVERIFY(!created.set(u"lastValue"_s, u"5"_s)); // read-only
        QCOMPARE(created.statements(),
                 QStringList{u"CREATE SEQUENCE \"owl_seq\".\"ticket_no\"\nAS bigint\n"
                             "START WITH 1000\nOWNED BY \"owl_seq\".\"ticket\".\"no\""_s});
        QSignalSpy createdSpy(&created, &ObjectEditor::applied);
        created.apply();
        QTRY_COMPARE_WITH_TIMEOUT(createdSpy.count(), 1, 15000);
        QVERIFY2(created.applyError().isEmpty(), qPrintable(created.applyError()));
        QVERIFY(!created.isCreating());

        // Open it: the table owning it uses it; an integer stepping by 10, with a comment.
        ObjectEditor editor(&manager);
        editor.setSessionId(info.id);
        editor.setPath(pathOf(u"ticket_no"_s).toVariant());
        editor.componentComplete();
        QTRY_VERIFY_WITH_TIMEOUT(editor.isLoaded(), 15000);
        QCOMPARE(editor.original().value(u"start"_s).toString(), u"1000"_s);
        QCOMPARE(editor.original().value(u"ownedByColumn"_s).toString(), u"no"_s);
        QVERIFY(editor.ddl().startsWith(u"CREATE SEQUENCE owl_seq.ticket_no AS bigint"_s));
        QCOMPARE(editor.dependencies().size(), 1);
        QCOMPARE(editor.dependencies().first().toMap().value(u"name"_s).toString(), u"ticket"_s);
        QVERIFY(editor.dependencies().first().toMap().value(u"usedBy"_s).toBool());
        QVERIFY(editor.set(u"dataType"_s, u"integer"_s));
        QVERIFY(editor.set(u"increment"_s, u"10"_s));
        QVERIFY(editor.set(u"comment"_s, u"Ticket numbers"_s));
        QCOMPARE(editor.statements().size(), 2);
        QVERIFY(editor.destructive().isEmpty());
        editor.apply();
        QTRY_VERIFY_WITH_TIMEOUT(!editor.isApplying(), 15000);
        QVERIFY2(editor.applyError().isEmpty(), qPrintable(editor.applyError()));
        QTRY_VERIFY_WITH_TIMEOUT(
            editor.original().value(u"maximum"_s).toString() == u"2147483647"_s, 15000);
        QCOMPARE(editor.original().value(u"increment"_s).toString(), u"10"_s);
        QCOMPARE(editor.changeCount(), 0);

        // Rename… (the OID stays), Set value…, Drop….
        ObjectAction rename(&manager);
        rename.prepare(info.id, pathOf(u"ticket_no"_s).toVariant(), u"rename"_s);
        QTRY_VERIFY_WITH_TIMEOUT(!rename.isLoading(), 15000);
        QCOMPARE(rename.lockReason(), QString());
        rename.setNewName(u"ticket_seq"_s);
        QCOMPARE(rename.statements(),
                 QStringList{u"ALTER SEQUENCE \"owl_seq\".\"ticket_no\" RENAME TO "
                             "\"ticket_seq\""_s});
        QSignalSpy renamed(&rename, &ObjectAction::done);
        rename.run();
        QTRY_COMPARE_WITH_TIMEOUT(renamed.count(), 1, 15000);
        QCOMPARE(rename.error(), QString());
        ObjectAction restart(&manager);
        restart.prepare(info.id, pathOf(u"ticket_seq"_s).toVariant(), u"restart"_s);
        QCOMPARE(restart.lockReason(), QString());
        QCOMPARE(restart.statements(),
                 QStringList{u"ALTER SEQUENCE \"owl_seq\".\"ticket_seq\" RESTART"_s});
        restart.setValue(u"77"_s);
        QCOMPARE(restart.destructive().size(), 1);
        QSignalSpy restarted(&restart, &ObjectAction::done);
        restart.run();
        QTRY_COMPARE_WITH_TIMEOUT(restarted.count(), 1, 15000);
        QCOMPARE(restart.error(), QString());
        {
            std::unique_ptr<IConnection> check = driver->createConnection();
            QVERIFY(check->open(m_pg.params));
            Statement next;
            next.sql = u"SELECT nextval('owl_seq.ticket_seq')"_s;
            Result<std::unique_ptr<IResultCursor>> c = check->execute(next, {});
            QVERIFY(c);
            const Result<RowBatch> batch = (*c)->fetch(1);
            (*c)->close();
            QVERIFY(batch && batch->rowCount() == 1);
            QCOMPARE(batch->at(0, 0).toInt(), 77);
        }
        ObjectAction drop(&manager);
        drop.prepare(info.id, pathOf(u"ticket_seq"_s).toVariant(), u"drop"_s);
        QCOMPARE(drop.statements(), QStringList{u"DROP SEQUENCE \"owl_seq\".\"ticket_seq\""_s});
        QSignalSpy dropped(&drop, &ObjectAction::done);
        drop.run();
        QTRY_COMPARE_WITH_TIMEOUT(dropped.count(), 1, 15000);
        QCOMPARE(drop.error(), QString());
        manager.close(info.id);
        std::unique_ptr<IConnection> admin = driver->createConnection();
        QVERIFY(admin->open(m_pg.params));
        exec(*admin, u"DROP SCHEMA owl_seq CASCADE"_s);
    }

    // Types through the editor (decision 262): a new enum, its values renamed and added,
    // Rename… and Drop…; a domain's checks; a composite type's attributes; what uses them.
    void editsTypePostgres()
    {
        need(m_pg);
        auto driver = std::make_shared<postgres::PgDriver>();
        {
            std::unique_ptr<IConnection> admin = driver->createConnection();
            QVERIFY(admin->open(m_pg.params));
            exec(*admin, u"DROP SCHEMA IF EXISTS owl_typ CASCADE"_s);
            exec(*admin, u"CREATE SCHEMA owl_typ"_s);
            exec(*admin,
                 u"CREATE DOMAIN owl_typ.qty AS int CONSTRAINT qty_positive "
                 "CHECK (VALUE > 0)"_s);
        }
        QTemporaryDir dir;
        AppDatabase db(u"type-servers"_s);
        QString error;
        QVERIFY(db.open(dir.filePath(u"owlsql.db"_s), dir.filePath(u"backups"_s), &error));
        SessionStore store(db.database());
        DriverRegistry drivers;
        QVERIFY(drivers.add(driver));
        SessionManager manager(&store, &drivers, &m_secrets);
        const SessionInfo info = sessionFor(m_pg, {});
        m_secrets.write(info.id, secret::Password, m_pg.params.password);
        QVERIFY(store.saveSession(info));
        manager.open(info.id);
        QTRY_COMPARE_WITH_TIMEOUT(manager.state(info.id), u"connected"_s, 15000);
        const ObjectPath group
            = ObjectPath{}
                  .child({.kind = kind::Database, .name = m_pg.params.database, .oid = {}})
                  .child({.kind = kind::Schema, .name = u"owl_typ"_s, .oid = {}})
                  .child({.kind = kind::Group, .name = group::Types, .oid = {}});
        const auto pathOf = [&](const QString &name) {
            return group.child({.kind = kind::Type, .name = name, .oid = {}});
        };
        const auto value = [](const QString &name, const QString &origin = {}) {
            return QVariantMap{{u"name"_s, name}, {u"origin"_s, origin}};
        };

        // New: an enum (the kind is picked while creating) with two values.
        ObjectEditor created(&manager);
        created.setSessionId(info.id);
        created.setPath(pathOf({}).toVariant());
        created.componentComplete();
        QTRY_VERIFY(created.isLoaded());
        QCOMPARE(created.lockReason(), QString());
        QCOMPARE(created.values().value(u"variety"_s).toString(), u"enum"_s);
        QTRY_VERIFY(created.types().contains(u"integer"_s));
        QVERIFY(created.set(u"name"_s, u"status"_s));
        QVERIFY(created.set(u"values"_s, QVariantList{value(u"open"_s), value(u"closed"_s)}));
        QVERIFY(created.set(u"comment"_s, u"Ticket states"_s));
        QCOMPARE(created.statements(),
                 (QStringList{u"CREATE TYPE \"owl_typ\".\"status\" AS ENUM ('open', 'closed')"_s,
                              u"COMMENT ON TYPE \"owl_typ\".\"status\" IS 'Ticket states'"_s}));
        QSignalSpy createdSpy(&created, &ObjectEditor::applied);
        created.apply();
        QTRY_COMPARE_WITH_TIMEOUT(createdSpy.count(), 1, 15000);
        QVERIFY2(created.applyError().isEmpty(), qPrintable(created.applyError()));
        QVERIFY(!created.isCreating());
        QVERIFY(!created.set(u"variety"_s, u"domain"_s)); // only while creating

        // Open it: one value renamed, one added between; a table uses it.
        {
            std::unique_ptr<IConnection> admin = driver->createConnection();
            QVERIFY(admin->open(m_pg.params));
            exec(*admin,
                 u"CREATE TABLE owl_typ.ticket (id int, s owl_typ.status, "
                 "q owl_typ.qty)"_s);
        }
        ObjectEditor editor(&manager);
        editor.setSessionId(info.id);
        editor.setPath(pathOf(u"status"_s).toVariant());
        editor.componentComplete();
        QTRY_VERIFY_WITH_TIMEOUT(editor.isLoaded(), 15000);
        QCOMPARE(editor.original().value(u"values"_s).toList().size(), 2);
        QVERIFY(editor.ddl().startsWith(u"CREATE TYPE owl_typ.status AS ENUM ('open', "
                                        "'closed');"_s));
        QCOMPARE(editor.dependencies().size(), 1);
        QCOMPARE(editor.dependencies().first().toMap().value(u"name"_s).toString(), u"ticket"_s);
        QVERIFY(editor.set(u"values"_s,
                           QVariantList{value(u"new"_s, u"open"_s), value(u"in progress"_s),
                                        value(u"closed"_s, u"closed"_s)}));
        QCOMPARE(editor.statements(),
                 (QStringList{u"ALTER TYPE \"owl_typ\".\"status\" RENAME VALUE 'open' TO 'new'"_s,
                              u"ALTER TYPE \"owl_typ\".\"status\" ADD VALUE 'in progress' AFTER "
                              "'new'"_s}));
        // Removing one isn't possible: said so.
        QVERIFY(editor.set(u"values"_s, QVariantList{value(u"open"_s, u"open"_s)}));
        QVERIFY(editor.previewError().contains(u"remove"_s));
        QVERIFY(editor.set(u"values"_s,
                           QVariantList{value(u"new"_s, u"open"_s), value(u"in progress"_s),
                                        value(u"closed"_s, u"closed"_s)}));
        editor.apply();
        QTRY_VERIFY_WITH_TIMEOUT(!editor.isApplying(), 15000);
        QVERIFY2(editor.applyError().isEmpty(), qPrintable(editor.applyError()));
        QTRY_VERIFY_WITH_TIMEOUT(editor.original().value(u"values"_s).toList().size() == 3, 15000);
        QCOMPARE(editor.original()
                     .value(u"values"_s)
                     .toList()
                     .at(1)
                     .toMap()
                     .value(u"origin"_s)
                     .toString(),
                 u"in progress"_s);
        QCOMPARE(editor.changeCount(), 0);

        // A domain: its check changed and another added.
        ObjectEditor domain(&manager);
        domain.setSessionId(info.id);
        domain.setPath(pathOf(u"qty"_s).toVariant());
        domain.componentComplete();
        QTRY_VERIFY_WITH_TIMEOUT(domain.isLoaded(), 15000);
        QCOMPARE(domain.original().value(u"variety"_s).toString(), u"domain"_s);
        QVariantList checks = domain.original().value(u"checks"_s).toList();
        QCOMPARE(checks.size(), 1);
        QVariantMap check = checks.first().toMap();
        QCOMPARE(check.value(u"expression"_s).toString(), u"VALUE > 0"_s);
        check.insert(u"expression"_s, u"VALUE >= 0"_s);
        checks = {check,
                  QVariantMap{{u"name"_s, u"qty_small"_s},
                              {u"expression"_s, u"VALUE < 1000"_s},
                              {u"origin"_s, QString()}}};
        QVERIFY(domain.set(u"checks"_s, checks));
        QVERIFY(domain.set(u"defaultValue"_s, u"1"_s));
        QCOMPARE(domain.statements().size(), 4);
        domain.apply();
        QTRY_VERIFY_WITH_TIMEOUT(!domain.isApplying(), 15000);
        QVERIFY2(domain.applyError().isEmpty(), qPrintable(domain.applyError()));
        QTRY_VERIFY_WITH_TIMEOUT(domain.original().value(u"checks"_s).toList().size() == 2, 15000);
        QCOMPARE(domain.original().value(u"defaultValue"_s).toString(), u"1"_s);

        // Rename… (the OID stays) and Drop… (CASCADE: the table's column goes with it).
        ObjectAction rename(&manager);
        rename.prepare(info.id, pathOf(u"status"_s).toVariant(), u"rename"_s);
        QTRY_VERIFY_WITH_TIMEOUT(!rename.isLoading(), 15000);
        QCOMPARE(rename.lockReason(), QString());
        rename.setNewName(u"ticket_status"_s);
        QCOMPARE(rename.statements(),
                 QStringList{u"ALTER TYPE \"owl_typ\".\"status\" RENAME TO \"ticket_status\""_s});
        QSignalSpy renamed(&rename, &ObjectAction::done);
        rename.run();
        QTRY_COMPARE_WITH_TIMEOUT(renamed.count(), 1, 15000);
        QCOMPARE(rename.error(), QString());
        ObjectAction drop(&manager);
        drop.prepare(info.id, pathOf(u"ticket_status"_s).toVariant(), u"drop"_s);
        drop.setCascade(true);
        QCOMPARE(drop.statements(),
                 QStringList{u"DROP TYPE \"owl_typ\".\"ticket_status\" CASCADE"_s});
        QSignalSpy dropped(&drop, &ObjectAction::done);
        drop.run();
        QTRY_COMPARE_WITH_TIMEOUT(dropped.count(), 1, 15000);
        QCOMPARE(drop.error(), QString());
        manager.close(info.id);
        std::unique_ptr<IConnection> admin = driver->createConnection();
        QVERIFY(admin->open(m_pg.params));
        exec(*admin, u"DROP SCHEMA owl_typ CASCADE"_s);
    }

    // An extension (decision 263) through ObjectEditor and ObjectAction: New Extension… picks
    // citext at an old version (tst_pg_catalog uses hstore on the same server), updated, its member
    // functions opening read-only, Rename… refused, Drop….
    void editsExtensionPostgres()
    {
        need(m_pg);
        auto driver = std::make_shared<postgres::PgDriver>();
        {
            std::unique_ptr<IConnection> admin = driver->createConnection();
            QVERIFY(admin->open(m_pg.params));
            exec(*admin, u"DROP EXTENSION IF EXISTS citext CASCADE"_s);
        }
        QTemporaryDir dir;
        AppDatabase db(u"extension-servers"_s);
        QString error;
        QVERIFY(db.open(dir.filePath(u"owlsql.db"_s), dir.filePath(u"backups"_s), &error));
        SessionStore store(db.database());
        DriverRegistry drivers;
        QVERIFY(drivers.add(driver));
        SessionManager manager(&store, &drivers, &m_secrets);
        const SessionInfo info = sessionFor(m_pg, {});
        m_secrets.write(info.id, secret::Password, m_pg.params.password);
        QVERIFY(store.saveSession(info));
        manager.open(info.id);
        QTRY_COMPARE_WITH_TIMEOUT(manager.state(info.id), u"connected"_s, 15000);
        const ObjectPath group
            = ObjectPath{}
                  .child({.kind = kind::Database, .name = m_pg.params.database, .oid = {}})
                  .child({.kind = kind::Group, .name = group::Extensions, .oid = {}});
        const auto offered = [](const ObjectEditor &editor, const QString &name) {
            for (const QVariant &e : editor.extensions()) {
                if (e.toMap().value(u"name"_s).toString() == name)
                    return e.toMap();
            }
            return QVariantMap();
        };

        // New: picked from what the server offers, at an old version.
        ObjectEditor editor(&manager);
        editor.setSessionId(info.id);
        editor.setPath(
            group.child({.kind = kind::Extension, .name = {}, .oid = u"new-1"_s}).toVariant());
        editor.componentComplete();
        QTRY_VERIFY(editor.isLoaded());
        QVERIFY(editor.isCreating());
        QCOMPARE(editor.lockReason(), QString());
        QTRY_VERIFY_WITH_TIMEOUT(!offered(editor, u"citext"_s).isEmpty(), 15000);
        QVERIFY(
            offered(editor, u"citext"_s).value(u"versions"_s).toStringList().contains(u"1.4"_s));
        QVERIFY(editor.schemas().contains(u"public"_s));
        QVERIFY(editor.set(u"name"_s, u"citext"_s));
        QVERIFY(editor.set(u"version"_s, u"1.4"_s));
        QCOMPARE(editor.statements(), QStringList{u"CREATE EXTENSION \"citext\" VERSION '1.4'"_s});
        QSignalSpy applied(&editor, &ObjectEditor::applied);
        editor.apply();
        QTRY_COMPARE_WITH_TIMEOUT(applied.count(), 1, 15000);
        QVERIFY2(editor.applyError().isEmpty(), qPrintable(editor.applyError()));
        QVERIFY(!editor.isCreating());
        QVERIFY(!editor.set(u"name"_s, u"hstore"_s)); // only while creating
        QVERIFY(!editor.set(u"cascade"_s, true));
        QTRY_VERIFY_WITH_TIMEOUT(!editor.original().value(u"members"_s).toList().isEmpty(), 15000);
        QCOMPARE(editor.original().value(u"version"_s).toString(), u"1.4"_s);
        QCOMPARE(editor.original().value(u"schema"_s).toString(), u"public"_s);
        QVERIFY(editor.ddl().startsWith(u"CREATE EXTENSION citext WITH SCHEMA public"_s));

        // Updated to a version it has a path to.
        const QStringList updates = editor.original().value(u"updates"_s).toStringList();
        QVERIFY(!updates.isEmpty());
        QVERIFY(editor.set(u"version"_s, updates.first()));
        QCOMPARE(editor.statements(),
                 QStringList{u"ALTER EXTENSION \"citext\" UPDATE TO '%1'"_s.arg(updates.first())});
        editor.apply();
        QTRY_VERIFY_WITH_TIMEOUT(!editor.isApplying(), 15000);
        QVERIFY2(editor.applyError().isEmpty(), qPrintable(editor.applyError()));
        QTRY_COMPARE_WITH_TIMEOUT(editor.original().value(u"version"_s).toString(), updates.first(),
                                  15000);

        // A member function opens read-only, naming the extension.
        QVariantList memberPath;
        for (const QVariant &m : editor.original().value(u"members"_s).toList()) {
            if (m.toMap().value(u"kind"_s).toString() == u"function"_s) {
                memberPath = m.toMap().value(u"path"_s).toList();
                break;
            }
        }
        QVERIFY(!memberPath.isEmpty());
        ObjectEditor member(&manager);
        member.setSessionId(info.id);
        member.setPath(memberPath);
        member.componentComplete();
        QTRY_VERIFY_WITH_TIMEOUT(member.isLoaded(), 15000);
        QVERIFY2(member.lockReason().contains(u"citext"_s), qPrintable(member.lockReason()));
        QVERIFY(!member.set(u"comment"_s, u"x"_s));

        // Rename… refused; Drop… with its objects.
        ObjectAction rename(&manager);
        rename.prepare(info.id, editor.path(), u"rename"_s);
        QVERIFY(rename.lockReason().contains(u"rename"_s));
        ObjectAction drop(&manager);
        drop.prepare(info.id, editor.path(), u"drop"_s);
        QCOMPARE(drop.lockReason(), QString());
        QCOMPARE(drop.statements(), QStringList{u"DROP EXTENSION \"citext\""_s});
        QCOMPARE(drop.destructive(), QStringList{u"Drops extension citext with its objects"_s});
        QSignalSpy dropped(&drop, &ObjectAction::done);
        drop.run();
        QTRY_COMPARE_WITH_TIMEOUT(dropped.count(), 1, 15000);
        QCOMPARE(drop.error(), QString());
        manager.close(info.id);
    }

    // A role through the editor (decision 265): created with a password that logs in and never
    // shows (the Log gets it masked), changed without sending the password again, a hand-typed
    // DDL with the masked password refused, renamed, and dropped after giving its objects away.
    void editsRolePostgres()
    {
        need(m_pg);
        auto driver = std::make_shared<postgres::PgDriver>();
        std::unique_ptr<IConnection> admin = driver->createConnection();
        QVERIFY(admin->open(m_pg.params));
        exec(*admin, u"DROP TABLE IF EXISTS owl_ses_owned"_s);
        exec(*admin, u"DROP ROLE IF EXISTS owl_ses_role, owl_ses_role2"_s);
        QTemporaryDir dir;
        AppDatabase db(u"role-servers"_s);
        QString error;
        QVERIFY(db.open(dir.filePath(u"owlsql.db"_s), dir.filePath(u"backups"_s), &error));
        SessionStore store(db.database());
        DriverRegistry drivers;
        QVERIFY(drivers.add(driver));
        SessionManager manager(&store, &drivers, &m_secrets);
        QStringList logged;
        connect(&manager, &SessionManager::statementLogged, this,
                [&logged](const QString &, const QString &, const LogEvent &event) {
                    logged << event.sql;
                });
        const SessionInfo info = sessionFor(m_pg, {});
        m_secrets.write(info.id, secret::Password, m_pg.params.password);
        QVERIFY(store.saveSession(info));
        manager.open(info.id);
        QTRY_COMPARE_WITH_TIMEOUT(manager.state(info.id), u"connected"_s, 15000);
        const ObjectPath group
            = ObjectPath{}.child({.kind = kind::Group, .name = group::Roles, .oid = {}});
        const QString password = u"Owl-0wl secret"_s;

        // New: a login role with a password and a membership.
        ObjectEditor editor(&manager);
        editor.setSessionId(info.id);
        editor.setPath(
            group.child({.kind = kind::Role, .name = {}, .oid = u"new-1"_s}).toVariant());
        editor.componentComplete();
        QTRY_VERIFY(editor.isLoaded());
        QVERIFY(editor.isCreating());
        QCOMPARE(editor.lockReason(), QString());
        QVERIFY(editor.values().value(u"canLogin"_s).toBool());
        QTRY_VERIFY_WITH_TIMEOUT(editor.roles().contains(u"pg_monitor"_s), 15000);
        QVERIFY(editor.set(u"name"_s, u"owl_ses_role"_s));
        QVERIFY(editor.set(u"password"_s, password));
        QVERIFY(editor.set(
            u"memberOf"_s,
            QVariantList{QVariantMap{{u"role"_s, u"pg_monitor"_s}, {u"admin"_s, false}}}));
        QCOMPARE(editor.values().value(u"password"_s).toString(), u"•••"_s);
        QVERIFY(editor.hasSecret());
        QCOMPARE(editor.statements(),
                 (QStringList{u"CREATE ROLE \"owl_ses_role\" WITH LOGIN PASSWORD '•••'"_s,
                              u"GRANT \"pg_monitor\" TO \"owl_ses_role\""_s}));
        QVERIFY(!editor.ddl().contains(password));
        QSignalSpy applied(&editor, &ObjectEditor::applied);
        editor.apply();
        QTRY_COMPARE_WITH_TIMEOUT(applied.count(), 1, 15000);
        QVERIFY2(editor.applyError().isEmpty(), qPrintable(editor.applyError()));
        QVERIFY(!editor.isCreating());
        QCOMPARE(ObjectPath::fromVariant(editor.path()).last().name, u"owl_ses_role"_s);
        QTRY_VERIFY_WITH_TIMEOUT(!editor.original().value(u"memberOf"_s).toList().isEmpty(), 15000);
        QCOMPARE(editor.values().value(u"password"_s).toString(), QString());
        QCOMPARE(editor.changeCount(), 0);
        // The Log (and so history) has the statement masked; the password and its hash never.
        QTRY_VERIFY(logged.contains(u"CREATE ROLE \"owl_ses_role\" WITH LOGIN PASSWORD '•••'"_s));
        QVERIFY(std::ranges::none_of(logged, [&password](const QString &sql) {
            return sql.contains(password) || sql.contains(u"SCRAM-SHA-256"_s);
        }));
        {
            ConnectionParams params = m_pg.params;
            params.user = u"owl_ses_role"_s;
            params.password = password;
            std::unique_ptr<IConnection> as = driver->createConnection();
            const Result<void> opened = as->open(params);
            QVERIFY2(opened, qPrintable(opened ? QString() : opened.error().toString()));
        }

        // Another change doesn't send the password again.
        QVERIFY(editor.set(u"connectionLimit"_s, 2));
        QCOMPARE(editor.statements(),
                 QStringList{u"ALTER ROLE \"owl_ses_role\" WITH CONNECTION LIMIT 2"_s});
        QVERIFY(!editor.hasSecret());
        editor.discard();
        // The DDL tab typed into while it shows a masked password: Apply refuses.
        QVERIFY(editor.set(u"password"_s, u"other"_s));
        editor.setDdl(editor.ddl() + u"\n"_s);
        QVERIFY(editor.isHandEdited());
        editor.apply();
        QVERIFY2(editor.applyError().contains(u"masked"_s), qPrintable(editor.applyError()));
        editor.backToForm();
        editor.discard();

        // Renamed (the OID stays), then dropped with what it owns given to the session's user.
        ObjectAction rename(&manager);
        rename.prepare(info.id, editor.path(), u"rename"_s);
        QTRY_VERIFY_WITH_TIMEOUT(!rename.isLoading(), 15000);
        QCOMPARE(rename.lockReason(), QString());
        QVERIFY(!rename.canCascade());
        rename.setNewName(u"owl_ses_role2"_s);
        QCOMPARE(rename.statements(),
                 QStringList{u"ALTER ROLE \"owl_ses_role\" RENAME TO \"owl_ses_role2\""_s});
        QSignalSpy renamed(&rename, &ObjectAction::done);
        rename.run();
        QTRY_COMPARE_WITH_TIMEOUT(renamed.count(), 1, 15000);
        QCOMPARE(rename.error(), QString());
        const QVariantList renamedPath = renamed.first().first().toList();
        QCOMPARE(ObjectPath::fromVariant(renamedPath).last().name, u"owl_ses_role2"_s);

        exec(*admin, u"CREATE TABLE owl_ses_owned (id int)"_s);
        exec(*admin, u"ALTER TABLE owl_ses_owned OWNER TO owl_ses_role2"_s);
        ObjectAction drop(&manager);
        drop.prepare(info.id, renamedPath, u"drop"_s);
        QTRY_VERIFY_WITH_TIMEOUT(!drop.isLoading(), 15000);
        QCOMPARE(drop.lockReason(), QString());
        QVERIFY(drop.roles().contains(m_pg.params.user));
        QVERIFY(!drop.roles().contains(u"owl_ses_role2"_s));
        QVERIFY(std::ranges::none_of(drop.roles(),
                                     [](const QString &r) { return r.startsWith(u"pg_"_s); }));
        QCOMPARE(drop.statements(), QStringList{u"DROP ROLE \"owl_ses_role2\""_s});
        // Owning a table, it can't go as it is.
        QSignalSpy dropped(&drop, &ObjectAction::done);
        drop.run();
        QTRY_VERIFY_WITH_TIMEOUT(!drop.isRunning(), 15000);
        QVERIFY(!drop.error().isEmpty());
        QCOMPARE(dropped.count(), 0);
        drop.setReassignTo(m_pg.params.user);
        drop.setDropOwned(true);
        QCOMPARE(
            drop.statements(),
            (QStringList{u"REASSIGN OWNED BY \"owl_ses_role2\" TO \"%1\""_s.arg(m_pg.params.user),
                         u"DROP OWNED BY \"owl_ses_role2\""_s, u"DROP ROLE \"owl_ses_role2\""_s}));
        QCOMPARE(drop.destructive().size(), 3);
        drop.run();
        QTRY_COMPARE_WITH_TIMEOUT(dropped.count(), 1, 15000);
        QCOMPARE(drop.error(), QString());
        manager.close(info.id);
        exec(*admin, u"DROP TABLE IF EXISTS owl_ses_owned"_s);
    }

    // A MySQL user (decision 266) through ObjectEditor and ObjectAction: New User… from any host
    // with a password (sent as typed, logged masked), a role granted and made its default, which
    // goes with the role taken away; what runs as it listed for its drop; a role's rename
    // refused; renamed (RENAME USER) and dropped.
    void editsUserMySql()
    {
        need(m_mysql);
        auto driver = std::make_shared<mysql::MySqlDriver>();
        std::unique_ptr<IConnection> admin = driver->createConnection();
        QVERIFY(admin->open(m_mysql.params));
        if (admin->serverInfo().versionNumber < 80000)
            QSKIP("Roles need MySQL 8");
        const QString db = m_mysql.params.database;
        exec(*admin, u"DROP VIEW IF EXISTS `%1`.owl_ses_as_app"_s.arg(db));
        exec(*admin, u"DROP USER IF EXISTS 'owl_ses_app'@'%', 'owl_ses_app2'@'%'"_s);
        exec(*admin, u"DROP ROLE IF EXISTS 'owl_ses_reader'@'%'"_s);
        exec(*admin, u"CREATE ROLE 'owl_ses_reader'@'%'"_s);
        QTemporaryDir dir;
        AppDatabase appDb(u"user-servers"_s);
        QString error;
        QVERIFY(appDb.open(dir.filePath(u"owlsql.db"_s), dir.filePath(u"backups"_s), &error));
        SessionStore store(appDb.database());
        DriverRegistry drivers;
        QVERIFY(drivers.add(driver));
        SessionManager manager(&store, &drivers, &m_secrets);
        QStringList logged;
        connect(&manager, &SessionManager::statementLogged, this,
                [&logged](const QString &, const QString &, const LogEvent &event) {
                    logged << event.sql;
                });
        const SessionInfo info = sessionFor(m_mysql, {});
        m_secrets.write(info.id, secret::Password, m_mysql.params.password);
        QVERIFY(store.saveSession(info));
        manager.open(info.id);
        QTRY_COMPARE_WITH_TIMEOUT(manager.state(info.id), u"connected"_s, 15000);
        const ObjectPath users
            = ObjectPath{}.child({.kind = kind::Group, .name = group::Users, .oid = {}});
        const QString password = u"Owl-0wl secret"_s;

        ObjectEditor editor(&manager);
        editor.setSessionId(info.id);
        editor.setPath(
            users.child({.kind = kind::User, .name = {}, .oid = u"new-1"_s}).toVariant());
        editor.componentComplete();
        QTRY_VERIFY(editor.isLoaded());
        QVERIFY(editor.isCreating());
        QCOMPARE(editor.lockReason(), QString());
        QCOMPARE(editor.values().value(u"host"_s).toString(), u"%"_s);
        QTRY_VERIFY_WITH_TIMEOUT(editor.roles().contains(u"owl_ses_reader@%"_s), 15000);
        QVERIFY(editor.accounts().value(u"hosts"_s).toBool());
        QVERIFY(!editor.authPlugins().isEmpty());
        QVERIFY(editor.set(u"name"_s, u"owl_ses_app"_s));
        QVERIFY(editor.set(u"password"_s, password));
        QVERIFY(editor.set(u"maxUserConnections"_s, 2));
        QVERIFY(editor.set(
            u"memberOf"_s,
            QVariantList{QVariantMap{{u"role"_s, u"owl_ses_reader@%"_s}, {u"admin"_s, false}}}));
        QVERIFY(editor.set(u"defaultRoles"_s, QStringList{u"owl_ses_reader@%"_s}));
        QVERIFY(editor.hasSecret());
        QCOMPARE(editor.statements(),
                 (QStringList{u"CREATE USER 'owl_ses_app'@'%' IDENTIFIED BY '•••' WITH "
                              "MAX_USER_CONNECTIONS 2"_s,
                              u"GRANT 'owl_ses_reader'@'%' TO 'owl_ses_app'@'%'"_s,
                              u"SET DEFAULT ROLE 'owl_ses_reader'@'%' TO 'owl_ses_app'@'%'"_s}));
        QVERIFY(!editor.ddl().contains(password));
        QSignalSpy applied(&editor, &ObjectEditor::applied);
        editor.apply();
        QTRY_COMPARE_WITH_TIMEOUT(applied.count(), 1, 15000);
        QVERIFY2(editor.applyError().isEmpty(), qPrintable(editor.applyError()));
        QVERIFY(!editor.isCreating());
        QCOMPARE(ObjectPath::fromVariant(editor.path()).last().name, u"owl_ses_app@%"_s);
        QTRY_VERIFY_WITH_TIMEOUT(
            !editor.original().value(u"defaultRoles"_s).toStringList().isEmpty(), 15000);
        QCOMPARE(editor.values().value(u"password"_s).toString(), QString());
        QCOMPARE(editor.changeCount(), 0);
        QTRY_VERIFY(logged.contains(u"CREATE USER 'owl_ses_app'@'%' IDENTIFIED BY '•••' WITH "
                                    "MAX_USER_CONNECTIONS 2"_s));
        QVERIFY(std::ranges::none_of(
            logged, [&password](const QString &sql) { return sql.contains(password); }));
        {
            ConnectionParams params = m_mysql.params;
            params.user = u"owl_ses_app"_s;
            params.password = password;
            params.database.clear();
            std::unique_ptr<IConnection> as = driver->createConnection();
            const Result<void> opened = as->open(params);
            QVERIFY2(opened, qPrintable(opened ? QString() : opened.error().toString()));
        }

        // The role taken away takes its default status with it.
        QVERIFY(editor.set(u"memberOf"_s, QVariantList{}));
        QVERIFY(editor.values().value(u"defaultRoles"_s).toStringList().isEmpty());
        QCOMPARE(editor.statements(),
                 (QStringList{u"REVOKE 'owl_ses_reader'@'%' FROM 'owl_ses_app'@'%'"_s,
                              u"SET DEFAULT ROLE NONE TO 'owl_ses_app'@'%'"_s}));
        editor.discard();

        // What runs as it: its Dependencies, and the drop dialog's warning.
        exec(*admin,
             u"CREATE DEFINER = 'owl_ses_app'@'%' VIEW `%1`.owl_ses_as_app AS SELECT 1 AS "
             "one"_s.arg(db));
        editor.reload();
        QTRY_VERIFY_WITH_TIMEOUT(!editor.dependencies().isEmpty(), 15000);
        ObjectAction check(&manager);
        check.prepare(info.id, editor.path(), u"drop"_s);
        QTRY_VERIFY_WITH_TIMEOUT(!check.isLoading(), 15000);
        QCOMPARE(check.lockReason(), QString());
        QVERIFY(!check.canReassign() && !check.canCascade());
        QCOMPARE(check.definedObjects(), QStringList{u"%1.owl_ses_as_app (view)"_s.arg(db)});
        QCOMPARE(check.statements(), QStringList{u"DROP USER 'owl_ses_app'@'%'"_s});

        // Roles keep their names.
        ObjectAction roleRename(&manager);
        roleRename.prepare(
            info.id,
            ObjectPath{}
                .child({.kind = kind::Group, .name = group::Roles, .oid = {}})
                .child({.kind = kind::Role, .name = u"owl_ses_reader@%"_s, .oid = {}})
                .toVariant(),
            u"rename"_s);
        QTRY_VERIFY_WITH_TIMEOUT(!roleRename.isLoading(), 15000);
        QVERIFY(roleRename.lockReason().contains(u"can't rename"_s));

        // Renamed, then dropped.
        ObjectAction rename(&manager);
        rename.prepare(info.id, editor.path(), u"rename"_s);
        QTRY_VERIFY_WITH_TIMEOUT(!rename.isLoading(), 15000);
        QCOMPARE(rename.lockReason(), QString());
        rename.setNewName(u"owl_ses_app2@%"_s);
        QCOMPARE(rename.statements(),
                 QStringList{u"RENAME USER 'owl_ses_app'@'%' TO 'owl_ses_app2'@'%'"_s});
        QSignalSpy renamed(&rename, &ObjectAction::done);
        rename.run();
        QTRY_COMPARE_WITH_TIMEOUT(renamed.count(), 1, 15000);
        QCOMPARE(rename.error(), QString());
        const QVariantList renamedPath = renamed.first().first().toList();
        QCOMPARE(ObjectPath::fromVariant(renamedPath).last().name, u"owl_ses_app2@%"_s);

        ObjectAction drop(&manager);
        drop.prepare(info.id, renamedPath, u"drop"_s);
        QTRY_VERIFY_WITH_TIMEOUT(!drop.isLoading(), 15000);
        QCOMPARE(drop.statements(), QStringList{u"DROP USER 'owl_ses_app2'@'%'"_s});
        QSignalSpy dropped(&drop, &ObjectAction::done);
        drop.run();
        QTRY_COMPARE_WITH_TIMEOUT(dropped.count(), 1, 15000);
        QCOMPARE(drop.error(), QString());
        manager.close(info.id);
        exec(*admin, u"DROP VIEW IF EXISTS `%1`.owl_ses_as_app"_s.arg(db));
        exec(*admin, u"DROP ROLE IF EXISTS 'owl_ses_reader'@'%'"_s);
    }

    void importsPostgres()
    {
        need(m_pg);
        importsData(m_pg, std::make_shared<postgres::PgDriver>());
    }

    void importsMySql()
    {
        need(m_mysql);
        importsData(m_mysql, std::make_shared<mysql::MySqlDriver>());
    }

    void searchesPostgres()
    {
        need(m_pg);
        searchesDatabase(m_pg, std::make_shared<postgres::PgDriver>());
    }

    void searchesMySql()
    {
        need(m_mysql);
        searchesDatabase(m_mysql, std::make_shared<mysql::MySqlDriver>());
    }

    void completionFindsOtherSchemasPostgres()
    {
        need(m_pg);
        completesOtherSchemas(m_pg, m_pgDriver);
    }

    void completionFindsOtherDatabasesMySql()
    {
        need(m_mysql);
        completesOtherSchemas(m_mysql, m_mysqlDriver);
    }

    void objectTreeBrowsesPostgres()
    {
        need(m_pg);
        browseTree(m_pg, std::make_shared<postgres::PgDriver>());
    }

    void objectTreeBrowsesMySql()
    {
        need(m_mysql);
        browseTree(m_mysql, std::make_shared<mysql::MySqlDriver>());
    }

    void postgresDatabasesGetTheirOwnConnection()
    {
        need(m_pg);
        {
            std::unique_ptr<IConnection> admin = m_pgDriver.createConnection();
            QVERIFY(admin->open(m_pg.params));
            exec(*admin, u"DROP DATABASE IF EXISTS owl_session_db"_s);
            exec(*admin, u"CREATE DATABASE owl_session_db"_s);
        }
        const SessionInfo info = sessionFor(m_pg,
                                            u"SET search_path TO pg_catalog, public;"
                                            u"SET application_name = 'owl-startup'"_s);
        m_secrets.write(info.id, secret::Password, m_pg.params.password);
        Session session(info, &m_pgDriver, &m_secrets);
        QSignalSpy connected(&session, &Session::connected);
        session.connectToServer();
        QVERIFY(connected.wait(15000));
        QVERIFY(session.usesDatabaseConnections());
        QCOMPARE(firstValue(session.metaWorker(), u"SHOW application_name"_s).toText(),
                 u"owl-startup"_s);

        // The meta catalog cannot browse another database; the session routes it.
        CatalogCache *other = session.catalogFor(u"owl_session_db"_s);
        QVERIFY(other);
        QVERIFY(other != session.catalog());
        QCOMPARE(session.catalogFor(m_pg.params.database), session.catalog());
        const ObjectPath db
            = ObjectPath{}.child({.kind = kind::Database, .name = u"owl_session_db"_s, .oid = {}});
        QSignalSpy loaded(other, &CatalogCache::loaded);
        other->loadChildren(db);
        QVERIFY(loaded.wait(15000));
        bool hasPublic = false;
        for (const ObjectNode &n : other->children(db).value_or(QList<ObjectNode>{}))
            hasPublic = hasPublic || n.ref.name == u"public";
        QVERIFY(hasPublic);

        ConnectionWorker *worker = session.workerFor(u"owl_session_db"_s);
        QCOMPARE(firstValue(worker, u"SELECT current_database()"_s).toText(), u"owl_session_db"_s);
        QCOMPARE(firstValue(worker, u"SHOW application_name"_s).toText(), u"owl-startup"_s);

        session.disconnectFromServer();
        QTest::qWait(200); // let the servers see the connections close
        std::unique_ptr<IConnection> admin = m_pgDriver.createConnection();
        QVERIFY(admin->open(m_pg.params));
        exec(*admin, u"DROP DATABASE IF EXISTS owl_session_db"_s);
    }

    void postgresWrongPasswordFails()
    {
        need(m_pg);
        const SessionInfo info = sessionFor(m_pg, {});
        m_secrets.write(info.id, secret::Password, u"definitely-wrong"_s);
        Session session(info, &m_pgDriver, &m_secrets);
        QSignalSpy failed(&session, &Session::failed);
        session.connectToServer();
        QVERIFY(failed.wait(15000));
        QCOMPARE(session.lastError().category, DbError::Category::Auth);
    }

    void mysqlBrowsesEveryDatabaseThroughMeta()
    {
        need(m_mysql);
        const SessionInfo info = sessionFor(m_mysql, u"SET @owl_startup = 42"_s);
        m_secrets.write(info.id, secret::Password, m_mysql.params.password);
        Session session(info, &m_mysqlDriver, &m_secrets);
        QSignalSpy connected(&session, &Session::connected);
        session.connectToServer();
        QVERIFY(connected.wait(15000));
        QVERIFY(!session.usesDatabaseConnections());
        QCOMPARE(session.catalogFor(u"mysql"_s), session.catalog());
        QCOMPARE(firstValue(session.metaWorker(), u"SELECT @owl_startup"_s).toInt(), 42);
    }
};

QTEST_GUILESS_MAIN(TestSessionServers)
#include "tst_session_servers.moc"
