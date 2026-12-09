// SPDX-License-Identifier: GPL-3.0-or-later
// Query tabs (M1.12a): the editor's statement index and highlighting (EditorController,
// EditorHighlighter), running statements on a tab's own connection (QueryRunner over a real
// SQLite session), and autosaved buffers (BufferStore).
#include "appdatabase.h"
#include "bufferstore.h"
#include "editorcontroller.h"
#include "editorhighlighter.h"
#include "owl/core/driverregistry.h"
#include "queryrunner.h"
#include "resultmodel.h"
#include "secretstore.h"
#include "session.h"
#include "sessionmanager.h"
#include "sessionstore.h"
#include "sqlitedialect.h"
#include "sqlitedriver.h"

#include <QElapsedTimer>
#include <QFile>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QTextBlock>
#include <QTextCursor>
#include <QTextDocument>

using namespace Qt::StringLiterals;
using namespace owl;
using namespace owl::app;

class TestQueryEditor : public QObject
{
    Q_OBJECT

    QTemporaryDir m_dir;
    std::unique_ptr<AppDatabase> m_db;
    std::unique_ptr<SessionStore> m_store;
    DriverRegistry m_drivers;
    MemorySecretStore m_secrets;
    std::unique_ptr<SessionManager> m_manager;
    QString m_sessionId;
    sqlite::SqliteDialect m_dialect;

    static QString statementText(const QVariantList &statements, int i)
    {
        return statements.value(i).toMap().value(u"sql"_s).toString();
    }

    // Formats on a block whose text matches `word`, by their color.
    static QColor colorOf(QTextDocument &doc, const QString &word)
    {
        const int at = static_cast<int>(doc.toPlainText().indexOf(word));
        const QTextBlock block = doc.findBlock(at);
        const int offset = at - block.position();
        for (const QTextLayout::FormatRange &r : block.layout()->formats()) {
            if (r.start <= offset && offset < r.start + r.length)
                return r.format.foreground().color();
        }
        return {};
    }

    bool runAndWait(QueryRunner &runner, const QVariantList &statements)
    {
        QSignalSpy finished(&runner, &QueryRunner::finished);
        runner.run(statements);
        return !finished.isEmpty() || finished.wait(10000);
    }

    static QVariantList statements(const QStringList &sql)
    {
        QVariantList out;
        int start = 0;
        for (const QString &s : sql) {
            out << QVariantMap{{u"sql"_s, s}, {u"start"_s, start}};
            start += static_cast<int>(s.size()) + 2;
        }
        return out;
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_drivers.add(std::make_shared<sqlite::SqliteDriver>()));
        QFile target(m_dir.filePath(u"target.db"_s)); // an empty file is an empty database
        QVERIFY(target.open(QIODevice::WriteOnly));
        target.close();
        m_db = std::make_unique<AppDatabase>(u"editor"_s);
        QString error;
        QVERIFY(m_db->open(m_dir.filePath(u"owlsql.db"_s), m_dir.filePath(u"backups"_s), &error));
        m_store = std::make_unique<SessionStore>(m_db->database());
        m_manager = std::make_unique<SessionManager>(m_store.get(), &m_drivers, &m_secrets);
        QVariantMap d = m_manager->newDraft(u"sqlite"_s);
        d.insert(u"name"_s, u"scratch"_s);
        QVariantMap values = d.value(u"values"_s).toMap();
        values.insert(u"database"_s, m_dir.filePath(u"target.db"_s));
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

    // Which statement Ctrl+Enter runs (decision 092).
    void currentStatement()
    {
        QTextDocument doc;
        EditorController editor;
        editor.setDialect(&m_dialect);
        editor.setDocument(&doc);
        // Statements at [0, 8), [10, 18), [25, 35); lines 2 and 3 are empty.
        doc.setPlainText(u"SELECT 1;\nSELECT 2;   \n\n\nSELECT\n  3"_s);
        QSignalSpy changed(&editor, &EditorController::statementsChanged);
        QTRY_COMPARE(editor.statementCount(), 3);

        QCOMPARE(editor.statementIndexAt(0), 0);
        QCOMPARE(editor.statementIndexAt(8), 0); // just before ';'
        QCOMPARE(editor.statementIndexAt(9), 0); // after "SELECT 1;"
        QCOMPARE(editor.statementIndexAt(13), 1);
        QCOMPARE(editor.statementIndexAt(22), 1); // trailing blanks on its line
        QCOMPARE(editor.statementIndexAt(23), 1); // the empty line below it
        QCOMPARE(editor.statementIndexAt(24), 2); // the empty line above the next
        QCOMPARE(editor.statementIndexAt(30), 2);
        QCOMPARE(editor.statementIndexAt(static_cast<int>(doc.characterCount()) - 1), 2);

        editor.setCursorPosition(32);
        QCOMPARE(editor.statementStart(), 25);
        QCOMPARE(editor.statementEnd(), 35);
        QCOMPARE(editor.lineAt(editor.statementStart()), 4);

        const QVariantList current = editor.statementsFor(u"current"_s);
        QCOMPARE(current.size(), 1);
        QCOMPARE(statementText(current, 0), u"SELECT\n  3"_s);
        QCOMPARE(current.first().toMap().value(u"start"_s).toInt(), 25);

        // Far from any statement: none.
        QTextDocument apart;
        EditorController other;
        other.setDialect(&m_dialect);
        other.setDocument(&apart);
        apart.setPlainText(u"SELECT 1;\n\n\n\nSELECT 2"_s);
        QCOMPARE(other.statementsFor(u"all"_s).size(), 2);
        QCOMPARE(other.statementIndexAt(11), -1);
        other.setCursorPosition(11);
        QVERIFY(other.statementsFor(u"current"_s).isEmpty());
        const QVariantList all = editor.statementsFor(u"all"_s);
        QCOMPARE(all.size(), 3);
        QCOMPARE(statementText(all, 1), u"SELECT 2"_s);
        // A selection runs as selected, split on its own: "1;\nSELECT 2".
        const QVariantList selected = editor.statementsFor(u"selection"_s, 7, 18);
        QCOMPARE(selected.size(), 2);
        QCOMPARE(statementText(selected, 0), u"1"_s);
        QCOMPARE(selected.at(1).toMap().value(u"start"_s).toInt(), 10);

        // Editing re-indexes (debounced); a run indexes right away.
        QTextCursor cursor(&doc);
        cursor.movePosition(QTextCursor::End);
        cursor.insertText(u";\nSELECT 4"_s);
        QCOMPARE(editor.statementsFor(u"all"_s).size(), 4);
    }

    // The index is rebuilt on the main thread (debounced); 2 MB is the editor's target size.
    void indexLargeScript()
    {
        QString script;
        while (script.size() < qsizetype{2} * 1024 * 1024)
            script += u"SELECT id, 'text; not a split' AS s FROM t WHERE x = 1; -- c;\n"_s;
        QTextDocument doc;
        doc.setPlainText(script);
        EditorController editor;
        editor.setDialect(&m_dialect);
        QElapsedTimer timer;
        timer.start();
        editor.setDocument(&doc); // highlights nothing (no driver), indexes
        const qint64 ms = timer.elapsed();
        qInfo("Index of 2 MB: %lld statements in %lld ms", qint64(editor.statementCount()), ms);
        QVERIFY(editor.statementCount() > 30000);

        // Edits re-index in the background.
        const int before = editor.statementCount();
        QTextCursor(&doc).insertText(u"SELECT 0;\n"_s);
        QTRY_COMPARE(editor.statementCount(), before + 1);
    }

    void highlighting()
    {
        QTextDocument doc;
        EditorController editor;
        editor.setDialect(&m_dialect);
        editor.setDriverId(u"postgres"_s);
        editor.setDocument(&doc);
        QString text = u"SELECT 'text', 42 FROM t; -- note\n"_s;
        for (int i = 0; i < 200; ++i)
            text += u"SELECT %1 FROM t;\n"_s.arg(i);
        doc.setPlainText(text);
        EditorHighlighter *h = editor.highlighter();
        QVERIFY(h->isDark());
        const QColor keyword = colorOf(doc, u"SELECT"_s);
        QVERIFY(keyword.isValid());
        QVERIFY(colorOf(doc, u"'text'"_s).isValid());
        QVERIFY(colorOf(doc, u"42"_s).isValid());
        QVERIFY(colorOf(doc, u"-- note"_s).isValid());
        QVERIFY(colorOf(doc, u"'text'"_s) != keyword);

        // Typing on a line re-highlights that line only.
        QTextCursor cursor(doc.findBlockByNumber(100));
        cursor.insertText(u"x"_s);
        QCOMPARE(h->lastPassBlocks(), 1);
        // Opening a comment re-highlights everything below it.
        QTextCursor open(doc.findBlockByNumber(10));
        open.insertText(u"/* "_s);
        QVERIFY(h->lastPassBlocks() > 190);
        QCOMPARE(colorOf(doc, u"SELECT 150"_s), colorOf(doc, u"-- note"_s));
        open.movePosition(QTextCursor::StartOfBlock);
        open.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor, 3);
        open.removeSelectedText();
        QCOMPARE(colorOf(doc, u"SELECT 150"_s), keyword);

        editor.setDark(false);
        QVERIFY(colorOf(doc, u"SELECT"_s) != keyword);

        QCOMPARE(EditorHighlighter::definitionForDriver(u"mysql"_s), u"SQL (MySQL)"_s);
        QCOMPARE(EditorHighlighter::definitionForDriver(u"sqlite"_s), u"SQL"_s);
    }

    void runStatements()
    {
        QueryRunner runner(m_manager.get());
        runner.setSessionId(m_sessionId);
        runner.setTabId(u"tab-1"_s);
        QVERIFY(runAndWait(
            runner,
            statements({u"CREATE TABLE IF NOT EXISTS t (id INTEGER, name TEXT)"_s,
                        u"DELETE FROM t"_s, u"INSERT INTO t VALUES (1, 'a'), (2, 'b'), (3, NULL)"_s,
                        u"SELECT * FROM t ORDER BY id"_s, u"UPDATE t SET id = id"_s})));
        QVERIFY(!runner.isRunning());
        const QVariantList results = runner.results();
        QCOMPARE(results.size(), 5);
        for (const QVariant &r : results)
            QCOMPARE(r.toMap().value(u"state"_s).toString(), u"done"_s);
        QCOMPARE(results.at(2).toMap().value(u"affected"_s).toLongLong(), 3);
        QCOMPARE(results.at(3).toMap().value(u"rows"_s).toLongLong(), 3);
        QVERIFY(results.at(3).toMap().value(u"hasRows"_s).toBool());
        QCOMPARE(runner.lastResult(), 3); // the last statement with rows
        QCOMPARE(runner.resultModel(runner.lastResult())->rowCount(), 3);
        QCOMPARE(runner.resultModel(runner.lastResult())->columnCount(), 2);
        QCOMPARE(runner.resultModel(runner.lastResult())->index(2, 1).data().toString(), u"NULL"_s);

        // A failure stops the run, with the error's place in the document.
        QVERIFY(runAndWait(runner,
                           {QVariantMap{{u"sql"_s, u"SELECT 1"_s}, {u"start"_s, 0}},
                            QVariantMap{{u"sql"_s, u"SELECT * FROM missing"_s}, {u"start"_s, 10}},
                            QVariantMap{{u"sql"_s, u"SELECT 2"_s}, {u"start"_s, 32}}}));
        QVariantList failed = runner.results();
        QCOMPARE(failed.at(1).toMap().value(u"state"_s).toString(), u"failed"_s);
        QVERIFY(failed.at(1).toMap().value(u"error"_s).toString().contains(u"missing"_s));
        QCOMPARE(failed.at(2).toMap().value(u"state"_s).toString(), u"skipped"_s);
        QCOMPARE(runner.lastResult(), 0);

        runner.setStopOnError(false);
        QVERIFY(runAndWait(runner, statements({u"SELECT * FROM missing"_s, u"SELECT 2 AS two"_s})));
        failed = runner.results();
        QCOMPARE(failed.at(0).toMap().value(u"state"_s).toString(), u"failed"_s);
        QCOMPARE(failed.at(1).toMap().value(u"state"_s).toString(), u"done"_s);
        QCOMPARE(runner.resultModel(runner.lastResult())->columnName(0), u"two"_s);
    }

    // Each tab has its own connection: SQLite temp tables are per connection.
    void tabsHaveTheirOwnConnection()
    {
        QueryRunner one(m_manager.get());
        one.setSessionId(m_sessionId);
        one.setTabId(u"tab-a"_s);
        QueryRunner two(m_manager.get());
        two.setSessionId(m_sessionId);
        two.setTabId(u"tab-b"_s);
        QVERIFY(runAndWait(
            one, statements({u"CREATE TEMP TABLE mine (x)"_s, u"INSERT INTO mine VALUES (1)"_s})));
        QVERIFY(runAndWait(one, statements({u"SELECT * FROM mine"_s})));
        QCOMPARE(one.results().at(0).toMap().value(u"state"_s).toString(), u"done"_s);
        QVERIFY(runAndWait(two, statements({u"SELECT * FROM mine"_s})));
        QCOMPARE(two.results().at(0).toMap().value(u"state"_s).toString(), u"failed"_s);

        one.release(); // a new connection: the temp table is gone
        QVERIFY(runAndWait(one, statements({u"SELECT * FROM mine"_s})));
        QCOMPARE(one.results().at(0).toMap().value(u"state"_s).toString(), u"failed"_s);

        // Not connected: the run fails at once.
        m_manager->close(m_sessionId);
        QVERIFY(runAndWait(one, statements({u"SELECT 1"_s, u"SELECT 2"_s})));
        QCOMPARE(one.results().at(0).toMap().value(u"error"_s).toString(), u"Not connected"_s);
        QCOMPARE(one.results().at(1).toMap().value(u"state"_s).toString(), u"skipped"_s);
    }

    // Manual commit (decision 211): the tab's transaction stays open; disconnecting asks first.
    void manualCommitGuardsClose()
    {
        QueryRunner runner(m_manager.get());
        runner.setSessionId(m_sessionId);
        runner.setTabId(u"tab-tx"_s);
        QVERIFY(runAndWait(runner, statements({u"CREATE TABLE IF NOT EXISTS tx (x INTEGER)"_s})));
        QCOMPARE(runner.txState(), u"idle"_s);
        runner.setAutocommit(false);
        QVERIFY(!runner.autocommit());
        QVERIFY(runAndWait(runner, statements({u"INSERT INTO tx VALUES (1)"_s})));
        QTRY_COMPARE(runner.txState(), u"open"_s);
        QCOMPARE(runner.txStatements(), 1);
        QVERIFY(runner.txActivity().isValid());
        QCOMPARE(m_manager->openTransactions(m_sessionId), 1);
        QCOMPARE(m_manager->openTransactions(), 1);

        QSignalSpy ask(m_manager.get(), &SessionManager::closeConfirmationNeeded);
        m_manager->requestClose(m_sessionId);
        QCOMPARE(ask.size(), 1);
        QCOMPARE(ask.at(0).at(1).toInt(), 1);
        QCOMPARE(m_manager->state(m_sessionId), u"connected"_s);

        runner.rollback();
        QTRY_COMPARE(runner.txState(), u"idle"_s);
        QCOMPARE(m_manager->openTransactions(m_sessionId), 0);
        m_manager->requestClose(m_sessionId);
        QCOMPARE(ask.size(), 1);
        QCOMPARE(m_manager->state(m_sessionId), u""_s);
    }

    // Rows past the session's fetch size stay on the server until fetchMore().
    void fetchMore()
    {
        const std::optional<SessionInfo> stored = m_store->session(m_sessionId);
        QVERIFY(stored);
        SessionInfo info = stored.value_or(SessionInfo{});
        info.id.clear();
        info.name = u"small fetch"_s;
        info.options.fetchSize = 2;
        const Result<SessionInfo> saved = m_store->saveSession(info);
        QVERIFY(saved);
        const QString id = saved->id;
        m_manager->open(id);
        QTRY_COMPARE(m_manager->state(id), u"connected"_s);

        QueryRunner runner(m_manager.get());
        runner.setSessionId(id);
        runner.setTabId(u"tab-fetch"_s);
        QVERIFY(runAndWait(runner,
                           statements({u"WITH RECURSIVE n(i) AS (SELECT 1 UNION ALL "
                                       u"SELECT i + 1 FROM n WHERE i < 5) SELECT i FROM n"_s})));
        QCOMPARE(runner.resultModel(runner.lastResult())->rowCount(), 2);
        QVERIFY(runner.hasMore());
        QSignalSpy changed(&runner, &QueryRunner::resultsChanged);
        QSignalSpy finished(&runner, &QueryRunner::finished);
        runner.fetchMore();
        QVERIFY(!runner.hasMore());
        QTRY_COMPARE(runner.resultModel(runner.lastResult())->rowCount(), 5);
        QTRY_VERIFY(changed.count() >= 2);
        QVERIFY(!runner.hasMore());
        QCOMPARE(finished.count(), 0); // fetching more is not another run
        QCOMPARE(runner.results().at(0).toMap().value(u"rows"_s).toLongLong(), 5);
        m_manager->close(id);
    }

    void buffers()
    {
        BufferStore store(m_db->database());
        QCOMPARE(store.nextTitle(u"Query"_s), u"Query 1"_s);
        const QString id = store.create(m_sessionId, u"Query 1"_s);
        QVERIFY(!id.isEmpty());
        QCOMPARE(store.nextTitle(u"Query"_s), u"Query 2"_s);
        QVERIFY(store.save(id, {{u"content"_s, u"SELECT 1;"_s}, {u"cursorPos"_s, 7}}));
        QVariantMap loaded = store.load(id);
        QCOMPARE(loaded.value(u"content"_s).toString(), u"SELECT 1;"_s);
        QCOMPARE(loaded.value(u"cursorPos"_s).toInt(), 7);
        QCOMPARE(loaded.value(u"sessionId"_s).toString(), m_sessionId);
        QCOMPARE(loaded.value(u"title"_s).toString(), u"Query 1"_s);
        store.remove(id);
        QVERIFY(store.load(id).isEmpty());
        QVERIFY(!store.save(id, {{u"content"_s, u"x"_s}}));

        BufferStore memory{QSqlDatabase()}; // without owlsql.db
        const QString m = memory.create({}, u"Query 1"_s);
        QVERIFY(memory.save(m, {{u"content"_s, u"SELECT 2"_s}}));
        QCOMPARE(memory.load(m).value(u"content"_s).toString(), u"SELECT 2"_s);
    }

    void errorMarks()
    {
        QTextDocument doc;
        EditorController editor;
        editor.setDialect(&m_dialect);
        editor.setDocument(&doc);
        doc.setPlainText(u"SELECT 1;\nSELECT nope FROM t;\nSELECT 3;"_s);
        QSignalSpy changed(&editor, &EditorController::errorChanged);
        editor.markError(17, 10, 28, u"no such column: nope"_s); // at "nope"
        QVERIFY(editor.hasError());
        QCOMPARE(editor.errorStart(), 17);
        QCOMPARE(editor.errorEnd(), 21);
        QCOMPARE(editor.errorLine(), 1);
        QCOMPARE(editor.errorMessage(), u"no such column: nope"_s);

        // Edits before it move it; edits in its statement clear it.
        QTextCursor(&doc).insertText(u"-- x\n"_s);
        QCOMPARE(editor.errorStart(), 22);
        QCOMPARE(editor.errorLine(), 2);
        QTextCursor end(&doc);
        end.movePosition(QTextCursor::End);
        end.insertText(u" "_s);
        QVERIFY(editor.hasError());
        QTextCursor inside(&doc);
        inside.setPosition(24);
        inside.insertText(u"x"_s);
        QVERIFY(!editor.hasError());

        // Without a position: the statement's first line, nothing underlined; at the end of
        // the statement: its last character.
        editor.markError(-1, 15, 32, u"failed"_s);
        QCOMPARE(editor.errorStart(), -1);
        QCOMPARE(editor.errorLine(), 2);
        editor.clearError();
        doc.setPlainText(u"SELECT (1"_s);
        editor.markError(9, 0, 9, u"syntax error at end of input"_s);
        QCOMPARE(editor.errorStart(), 8);
        QCOMPARE(editor.errorEnd(), 9);
        editor.clearError();
        QVERIFY(!editor.hasError());
        QVERIFY(changed.count() >= 4);
    }

    void placeholdersAndGuards()
    {
        QueryRunner runner(m_manager.get());
        runner.setSessionId(m_sessionId);
        runner.setTabId(u"tab-params"_s);
        const QVariantList script
            = statements({u"SELECT :name AS a, ?, :name AS b, ?3 AS c"_s, u"SELECT ?, :name"_s});
        const QVariantList found = runner.placeholders(script);
        QStringList keys;
        for (const QVariant &p : found)
            keys << p.toMap().value(u"key"_s).toString();
        QCOMPARE(keys, (QStringList{u":name"_s, u"?0.1"_s, u"?3"_s, u"?1.1"_s}));
        QCOMPARE(found.at(1).toMap().value(u"label"_s).toString(), u"? #1 in statement 1"_s);

        const QVariantMap values{
            {u":name"_s, QVariantMap{{u"value"_s, u"owl"_s}}},
            {u"?0.1"_s, QVariantMap{{u"value"_s, u"x"_s}, {u"isNull"_s, true}}},
            {u"?3"_s, QVariantMap{{u"value"_s, u"42"_s}}},
            {u"?1.1"_s, QVariantMap{{u"value"_s, u"second"_s}}}};
        const QVariantList bound = runner.bind(script, values);
        // SQLite numbering: :name → 1, ? → 2, ?3 → 3.
        const QVariantList params = bound.at(0).toMap().value(u"params"_s).toList();
        QCOMPARE(params.size(), 3);
        QCOMPARE(params.at(0).toMap().value(u"value"_s).toString(), u"owl"_s);
        QVERIFY(params.at(1).toMap().value(u"isNull"_s).toBool());
        QCOMPARE(params.at(2).toMap().value(u"value"_s).toString(), u"42"_s);
        QVERIFY(runAndWait(runner, bound));
        const QVariantList results = runner.results();
        QCOMPARE(results.at(0).toMap().value(u"state"_s).toString(), u"done"_s);
        const ResultModel *first = runner.resultModel(0);
        QVERIFY(first);
        QCOMPARE(first->index(0, 0).data().toString(), u"owl"_s);
        QCOMPARE(first->index(0, 1).data().toString(), u"NULL"_s);
        QCOMPARE(first->index(0, 2).data().toString(), u"owl"_s);
        QCOMPARE(first->index(0, 3).data().toString(), u"42"_s);
        QCOMPARE(runner.resultModel(1)->index(0, 0).data().toString(), u"second"_s);
        QCOMPARE(runner.lastResult(), 1);
        QVERIFY(!runner.resultModel(2));

        // Guards: dev confirms unbounded writes only.
        const QVariantList risky
            = statements({u"SELECT 1"_s, u"DELETE FROM t"_s, u"UPDATE t SET id = 1 WHERE id = 2"_s,
                          u"DROP TABLE t"_s});
        QVariantMap review = runner.review(risky);
        QCOMPARE(review.value(u"level"_s).toString(), u"dev"_s);
        QVERIFY(review.value(u"confirm"_s).toBool());
        QVERIFY(!review.value(u"blocked"_s).toBool());
        QCOMPARE(review.value(u"items"_s).toList().size(), 1);
        QCOMPARE(review.value(u"items"_s).toList().first().toMap().value(u"kind"_s).toString(),
                 u"unbounded"_s);
        QVERIFY(!runner.review(statements({u"SELECT 1"_s})).value(u"confirm"_s).toBool());

        // Prod confirms writes and DDL too, and blocks unbounded writes.
        QVariantMap draft = m_manager->draft(m_sessionId);
        draft.insert(u"level"_s, u"prod"_s);
        draft.insert(u"id"_s, QString());
        draft.insert(u"name"_s, u"prod copy"_s);
        const QString prodId = m_manager->save(draft).value(u"id"_s).toString();
        QVERIFY(!prodId.isEmpty());
        QueryRunner prod(m_manager.get());
        prod.setSessionId(prodId);
        review = prod.review(risky);
        QCOMPARE(review.value(u"level"_s).toString(), u"prod"_s);
        QVERIFY(review.value(u"blocked"_s).toBool());
        QStringList kinds;
        for (const QVariant &item : review.value(u"items"_s).toList())
            kinds << item.toMap().value(u"kind"_s).toString();
        QCOMPARE(kinds, (QStringList{u"unbounded"_s, u"write"_s, u"ddl"_s}));
        QVERIFY(!prod.review(statements({u"SELECT 1"_s})).value(u"confirm"_s).toBool());
    }

    void copyQueryResults()
    {
        QueryRunner runner(m_manager.get());
        runner.setSessionId(m_sessionId);
        runner.setTabId(u"tab-copy"_s);
        QVERIFY(runAndWait(runner,
                           statements({u"CREATE TABLE IF NOT EXISTS c (id INTEGER, "
                                       u"name TEXT)"_s,
                                       u"DELETE FROM c"_s, u"INSERT INTO c VALUES (1, 'a')"_s,
                                       u"SELECT id, name FROM c"_s, u"SELECT 1 AS one"_s})));
        ResultModel *table = runner.resultModel(3);
        QVERIFY(table);
        const QModelIndexList row{table->index(0, 0), table->index(0, 1)};
        const QString insert = runner.formatAs(table, row, u"insert"_s);
        QVERIFY2(insert.startsWith(u"INSERT INTO "_s), qPrintable(insert));
        QVERIFY2(insert.endsWith(u"(\"id\", \"name\") VALUES (1, 'a');"_s), qPrintable(insert));
        ResultModel *computed = runner.resultModel(4);
        QCOMPARE(runner.formatAs(computed, {computed->index(0, 0)}, u"insert"_s),
                 u"INSERT INTO table_name (\"one\") VALUES (1);"_s);
        QCOMPARE(runner.formatAs(computed, {computed->index(0, 0)}, u"csv"_s), u"one\r\n1"_s);
        QVERIFY(runner.copyAs(computed, {computed->index(0, 0)}, u"json"_s));
    }

    // SQLite query results are edited like PostgreSQL and MySQL ones (decisions 210, 219): the
    // driver reports each column's base table and column (aliases and joins included), a join
    // edits each table by its own key, and expressions stay read-only.
    void editQueryResults()
    {
        QueryRunner runner(m_manager.get());
        runner.setSessionId(m_sessionId);
        runner.setTabId(u"tab-edit"_s);
        QVERIFY(
            runAndWait(runner,
                       statements({u"CREATE TABLE IF NOT EXISTS ep (id INTEGER PRIMARY KEY, "
                                   u"name TEXT NOT NULL)"_s,
                                   u"CREATE TABLE IF NOT EXISTS ec (id INTEGER PRIMARY KEY, "
                                   u"parent_id INTEGER REFERENCES ep (id), note TEXT)"_s,
                                   u"DELETE FROM ec"_s, u"DELETE FROM ep"_s,
                                   u"INSERT INTO ep VALUES (1, 'one'), (2, 'two'), (3, 'three')"_s,
                                   u"INSERT INTO ec VALUES (10, 1, 'a'), (11, 2, 'b')"_s})));

        QVERIFY(
            runAndWait(runner,
                       statements({u"SELECT c.id, c.parent_id, p.id AS pid, p.name AS title, "
                                   u"upper(p.name) AS up FROM ec c JOIN ep p ON p.id = c.parent_id "
                                   u"ORDER BY c.id"_s})));
        ResultModel *rows = runner.resultModel(0);
        QVERIFY(rows);
        const QList<ColumnInfo> &columns = rows->columnInfos();
        QCOMPARE(columns.at(3).schema, u"main"_s);
        QCOMPARE(columns.at(3).table, u"ep"_s);
        QCOMPARE(columns.at(3).tableColumn, u"name"_s); // through the alias
        QVERIFY(!columns.at(3).nullable);
        QVERIFY(columns.at(2).isPrimaryKey);
        QVERIFY(columns.at(4).table.isEmpty()); // an expression
        QTRY_VERIFY(rows->isEditable());
        QVERIFY(rows->isCellEditable(0, 1));
        QVERIFY(rows->isCellEditable(0, 3));
        QVERIFY(!rows->isCellEditable(0, 4));
        QVERIFY(!rows->canDelete()); // two tables
        QVERIFY(rows->setText(0, 1, u"3"_s));
        QVERIFY(rows->setText(1, 3, u"deux"_s));
        const QStringList sql = runner.changeSql(0);
        QCOMPARE(sql.size(), 2);
        QVERIFY2(sql.at(0).contains(u"\"ec\""_s), qPrintable(sql.join(u'\n')));
        QVERIFY2(sql.at(1).contains(u"\"ep\""_s), qPrintable(sql.join(u'\n')));
        runner.apply(0);
        QTRY_VERIFY(!runner.isApplying());
        QVERIFY2(runner.applyError().isEmpty(), qPrintable(runner.applyError()));
        QCOMPARE(rows->changeCount(), 0);
        QCOMPARE(rows->index(1, 3).data().toString(), u"deux"_s); // in place, not re-run

        // One table: rows can be deleted too.
        QVERIFY(runAndWait(runner, statements({u"SELECT id, name FROM ep ORDER BY id"_s})));
        rows = runner.resultModel(0);
        QTRY_VERIFY(rows->isEditable());
        QVERIFY(rows->canDelete());
        rows->deleteRows({rows->index(2, 0)});
        runner.apply(0);
        QTRY_VERIFY(!runner.isApplying());
        QVERIFY2(runner.applyError().isEmpty(), qPrintable(runner.applyError()));

        QVERIFY(runAndWait(runner,
                           statements({u"SELECT (SELECT parent_id FROM ec WHERE id = 10) || ',' || "
                                       u"(SELECT name FROM ep WHERE id = 2) || ',' || "
                                       u"(SELECT count(*) FROM ep)"_s})));
        QCOMPARE(runner.resultModel(0)->index(0, 0).data().toString(), u"3,deux,2"_s);

        // Through a view, a column's origin is its base table.
        QVERIFY(runAndWait(
            runner,
            statements({u"CREATE VIEW IF NOT EXISTS ev AS SELECT id AS key, name FROM ep"_s,
                        u"SELECT key, name FROM ev"_s})));
        const ColumnInfo &viewKey = runner.resultModel(1)->columnInfos().at(0);
        QCOMPARE(viewKey.table, u"ep"_s);
        QCOMPARE(viewKey.tableColumn, u"id"_s);
    }

    void cleanupTestCase()
    {
        m_manager.reset();
        m_store.reset();
        m_db.reset();
    }
};

QTEST_MAIN(TestQueryEditor)
#include "tst_query_editor.moc"
