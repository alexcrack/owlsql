// SPDX-License-Identifier: GPL-3.0-or-later
// The SQL editor's completion over a real SQLite session (specs/sql-editor.md §4): names loaded
// from the session's catalog on demand, the popup's rows filling in as they arrive, opening while
// typing, accepting, closing, and new tables after DDL.
#include "appdatabase.h"
#include "editorcontroller.h"
#include "owl/core/driverregistry.h"
#include "secretstore.h"
#include "session.h"
#include "sessionmanager.h"
#include "sessionstore.h"
#include "sqlcompleter.h"
#include "sqlitedialect.h"
#include "sqlitedriver.h"

#include <QSignalSpy>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QTest>
#include <QTextCursor>
#include <QTextDocument>

using namespace Qt::StringLiterals;
using namespace owl;
using namespace owl::app;

class TestCompletion : public QObject
{
    Q_OBJECT

    QTemporaryDir m_dir;
    QString m_dbFile;
    std::unique_ptr<AppDatabase> m_db;
    std::unique_ptr<SessionStore> m_store;
    DriverRegistry m_drivers;
    MemorySecretStore m_secrets;
    std::unique_ptr<SessionManager> m_manager;
    sqlite::SqliteDialect m_dialect;
    QString m_sessionId;

    void execInTarget(const QString &sql)
    {
        {
            QSqlDatabase db = QSqlDatabase::addDatabase(u"QSQLITE"_s, u"target"_s);
            db.setDatabaseName(m_dbFile);
            QVERIFY(db.open());
            QSqlQuery q(db);
            QVERIFY2(q.exec(sql), qPrintable(sql));
        }
        QSqlDatabase::removeDatabase(u"target"_s);
    }

    struct Editor
    {
        QTextDocument document;
        EditorController controller;
    };

    std::unique_ptr<Editor> editor(const QString &text)
    {
        auto e = std::make_unique<Editor>();
        e->controller.setDialect(&m_dialect);
        e->controller.setDocument(&e->document);
        e->controller.completer()->setSessionManager(m_manager.get());
        e->controller.completer()->setAutoComplete(true);
        e->controller.setSessionId(m_sessionId);
        e->document.setPlainText(text);
        e->controller.setCursorPosition(int(text.size()));
        return e;
    }

    // Types `text` at the cursor one character at a time, as the editor would.
    static void type(Editor &e, const QString &text)
    {
        for (const QChar c : text) {
            QTextCursor cursor(&e.document);
            cursor.setPosition(e.controller.cursorPosition());
            cursor.insertText(QString(c));
            e.controller.setCursorPosition(cursor.position());
            QCoreApplication::processEvents();
        }
    }

    static QStringList labels(const SqlCompleter *completer)
    {
        QStringList out;
        for (int r = 0; r < completer->rowCount(); ++r)
            out << completer->index(r).data(SqlCompleter::LabelRole).toString();
        return out;
    }

    static int rowOf(const SqlCompleter *completer, const QString &label)
    {
        return int(labels(completer).indexOf(label));
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_drivers.add(std::make_shared<sqlite::SqliteDriver>()));
        m_dbFile = m_dir.filePath(u"shop.db"_s);
        execInTarget(u"CREATE TABLE customer (id INTEGER PRIMARY KEY, email TEXT)"_s);
        execInTarget(u"CREATE TABLE orders (id INTEGER PRIMARY KEY, "
                     u"customer_id INTEGER REFERENCES customer (id), total NUMERIC)"_s);
        execInTarget(u"CREATE VIEW recent_orders AS SELECT * FROM orders"_s);

        m_db = std::make_unique<AppDatabase>(u"completion"_s);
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
        m_manager->open(m_sessionId);
        QTRY_COMPARE(m_manager->state(m_sessionId), u"connected"_s);
    }

    // Ctrl+Space after FROM: the tables and views arrive from the catalog, loaded on demand.
    void tablesLoadOnDemand()
    {
        auto e = editor(u"SELECT * FROM "_s);
        SqlCompleter *completer = e->controller.completer();
        completer->complete();
        QVERIFY(completer->isActive());
        QCOMPARE(completer->position(), 14);
        QTRY_VERIFY2(labels(completer).contains(u"customer"_s),
                     qPrintable(labels(completer).join(u", ")));
        QVERIFY(labels(completer).contains(u"orders"_s));
        QVERIFY(labels(completer).contains(u"recent_orders"_s));
        QVERIFY(labels(completer).contains(u"main"_s)); // the database qualifies names
        const QModelIndex view = completer->index(rowOf(completer, u"recent_orders"_s));
        QCOMPARE(view.data(SqlCompleter::KindRole).toString(), u"view"_s);
        QCOMPARE(view.data(SqlCompleter::IconRole).toString(), u"eye"_s);
        QCOMPARE(view.data(SqlCompleter::DetailRole).toString(), u"main"_s);

        // Accepting replaces the word and says where the cursor goes.
        const int at = completer->accept(rowOf(completer, u"orders"_s));
        QCOMPARE(e->document.toPlainText(), u"SELECT * FROM orders"_s);
        QCOMPARE(at, 20);
        QVERIFY(!completer->isActive());
    }

    // Columns of the tables in scope arrive once their structure is loaded.
    void columnsInScope()
    {
        auto e = editor(u"SELECT  FROM orders o JOIN customer c ON c.id = o.customer_id"_s);
        e->controller.setCursorPosition(7);
        SqlCompleter *completer = e->controller.completer();
        completer->complete();
        QTRY_VERIFY2(labels(completer).contains(u"total"_s)
                         && labels(completer).contains(u"email"_s),
                     qPrintable(labels(completer).join(u", ")));
        // id is in both tables: inserted with the alias.
        const int id = rowOf(completer, u"id"_s);
        QVERIFY(id >= 0);
        completer->accept(id);
        QVERIFY2(e->document.toPlainText().startsWith(u"SELECT o.id FROM"_s)
                     || e->document.toPlainText().startsWith(u"SELECT c.id FROM"_s),
                 qPrintable(e->document.toPlainText()));
    }

    // Typing opens the popup after "." and after two letters of a name, and keeps filtering;
    // leaving the word closes it.
    void openWhileTyping()
    {
        auto e = editor(u"SELECT * FROM orders o WHERE "_s);
        SqlCompleter *completer = e->controller.completer();
        type(*e, u"o"_s);
        QVERIFY(!completer->isActive()); // one letter: not yet
        type(*e, u"."_s);
        QTRY_VERIFY(completer->isActive());
        QTRY_VERIFY(labels(completer).contains(u"customer_id"_s));
        QVERIFY(!labels(completer).contains(u"email"_s));
        type(*e, u"to"_s);
        QTRY_COMPARE(labels(completer).value(0), u"total"_s);
        QCOMPARE(completer->position(), 31);
        // Back out of the word: closed.
        e->controller.setCursorPosition(10);
        QVERIFY(!completer->isActive());

        // Keywords only open by Ctrl+Space.
        auto k = editor(u""_s);
        type(*k, u"sel"_s);
        QTest::qWait(20);
        QVERIFY(!k->controller.completer()->isActive());
        k->controller.completer()->complete();
        QCOMPARE(labels(k->controller.completer()).value(0), u"select"_s);
    }

    // Nothing to complete in a string or comment; and without a session, keywords only.
    void nothingOrKeywordsOnly()
    {
        auto e = editor(u"SELECT 'FROM "_s);
        e->controller.completer()->complete();
        QVERIFY(!e->controller.completer()->isActive());

        auto bare = editor(u"SELECT * FROM orders "_s);
        bare->controller.setSessionId({});
        bare->controller.completer()->complete();
        QVERIFY(labels(bare->controller.completer()).contains(u"WHERE"_s));
        bare->controller.setCursorPosition(14);
        bare->controller.completer()->complete();
        QVERIFY(!labels(bare->controller.completer()).contains(u"orders"_s));
    }

    // A table created later shows up once the cache is cleared (DDL run by OwlSql, decision 162).
    void newTablesAfterDdl()
    {
        auto e = editor(u"SELECT * FROM "_s);
        SqlCompleter *completer = e->controller.completer();
        completer->complete();
        QTRY_VERIFY(labels(completer).contains(u"customer"_s));
        completer->close();
        execInTarget(u"CREATE TABLE invoice (id INTEGER PRIMARY KEY)"_s);
        m_manager->session(m_sessionId)->catalog()->noteExecuted(StatementClass::Ddl);
        completer->complete();
        QTRY_VERIFY2(labels(completer).contains(u"invoice"_s),
                     qPrintable(labels(completer).join(u", ")));
    }

    // JOIN … ON: the foreign key's condition first, once the tables' structure is loaded.
    void joinConditionFromForeignKey()
    {
        auto e = editor(u"SELECT * FROM customer c JOIN orders o ON "_s);
        SqlCompleter *completer = e->controller.completer();
        completer->complete();
        QTRY_COMPARE(labels(completer).value(0), u"o.customer_id = c.id"_s);
        const QModelIndex join = completer->index(0);
        QCOMPARE(join.data(SqlCompleter::KindRole).toString(), u"join"_s);
        QCOMPARE(join.data(SqlCompleter::SignatureRole).toString(),
                 u"orders(customer_id) → customer(id)"_s);
        QVERIFY(completer->hasDetails());
        completer->accept(0);
        QCOMPARE(e->document.toPlainText(),
                 u"SELECT * FROM customer c JOIN orders o ON o.customer_id = c.id"_s);
    }

    // SQLite's built-in functions, the cursor left between the parentheses.
    void builtInFunctions()
    {
        auto e = editor(u"SELECT upp"_s);
        SqlCompleter *completer = e->controller.completer();
        completer->complete();
        const int row = rowOf(completer, u"upper"_s);
        QVERIFY2(row >= 0, qPrintable(labels(completer).join(u", ")));
        QCOMPARE(completer->index(row).data(SqlCompleter::SignatureRole).toString(),
                 u"upper(X) → text"_s);
        QCOMPARE(completer->accept(row), 13);
        QCOMPARE(e->document.toPlainText(), u"SELECT upper()"_s);
    }

    // What was accepted lately comes first next time.
    void recentPicksFirst()
    {
        auto e = editor(u"SELECT  FROM customer"_s);
        e->controller.setCursorPosition(7);
        SqlCompleter *completer = e->controller.completer();
        completer->complete();
        QTRY_VERIFY(labels(completer).contains(u"id"_s));
        // Picks are kept per session: earlier tests' too. Take the column that isn't first.
        const QString other = labels(completer).value(0) == u"id" ? u"email"_s : u"id"_s;
        completer->accept(rowOf(completer, other));
        auto again = editor(u"SELECT  FROM customer"_s);
        again->controller.setCursorPosition(7);
        again->controller.completer()->complete();
        QTRY_COMPARE(labels(again->controller.completer()).value(0), other);
    }

    // A CTE selecting * from a table: the table's columns, loaded on demand.
    void cteColumns()
    {
        auto e = editor(u"WITH big AS (SELECT * FROM orders WHERE total > 10) SELECT  FROM big"_s);
        e->controller.setCursorPosition(59);
        SqlCompleter *completer = e->controller.completer();
        completer->complete();
        QTRY_VERIFY2(labels(completer).contains(u"customer_id"_s),
                     qPrintable(labels(completer).join(u", ")));
        QCOMPARE(completer->index(rowOf(completer, u"total"_s))
                     .data(SqlCompleter::SignatureRole)
                     .toString(),
                 u"big.total  NUMERIC"_s);
    }

    void cleanupTestCase() { m_manager->close(m_sessionId); }
};

QTEST_MAIN(TestCompletion)
#include "tst_completion.moc"
