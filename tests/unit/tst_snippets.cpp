// SPDX-License-Identifier: GPL-3.0-or-later
// Snippets in owlsql.db (decision 224).
#include "appdatabase.h"
#include "snippetstore.h"

#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

using namespace Qt::StringLiterals;
using owl::app::AppDatabase;
using owl::app::SnippetStore;

class TestSnippets : public QObject
{
    Q_OBJECT

private slots:
    void storedAndReadBack()
    {
        QTemporaryDir dir;
        QString id;
        {
            AppDatabase db(u"t-snippets"_s);
            QString error;
            QVERIFY2(db.open(dir.filePath(u"owlsql.db"_s), dir.filePath(u"backups"_s), &error),
                     qPrintable(error));
            SnippetStore store(db.database());
            QSignalSpy changed(&store, &SnippetStore::changed);
            id = store.save({{u"name"_s, u"Locks"_s},
                             {u"body"_s, u"SELECT * FROM pg_locks;"_s},
                             {u"driverId"_s, u"postgres"_s}});
            QVERIFY(!id.isEmpty());
            QCOMPARE(changed.count(), 1);
            const QString other
                = store.save({{u"name"_s, u"active"_s}, {u"body"_s, u"SELECT 1"_s}});
            QVERIFY(!other.isEmpty());
            // By name, case ignored.
            QCOMPARE(store.snippets().first().name, u"active"_s);

            // Updating keeps the id.
            QCOMPARE(store.save({{u"id"_s, id},
                                 {u"name"_s, u"Locks held"_s},
                                 {u"body"_s, u"SELECT * FROM pg_locks WHERE granted;"_s},
                                 {u"driverId"_s, u"postgres"_s}}),
                     id);
            store.remove(other);
            QCOMPARE(store.snippets().size(), 1);
            QCOMPARE(changed.count(), 4);
        }
        AppDatabase db(u"t-snippets-2"_s);
        QString error;
        QVERIFY2(db.open(dir.filePath(u"owlsql.db"_s), dir.filePath(u"backups"_s), &error),
                 qPrintable(error));
        SnippetStore store(db.database());
        QCOMPARE(store.snippets().size(), 1);
        const QVariantMap s = store.get(id);
        QCOMPARE(s.value(u"name"_s).toString(), u"Locks held"_s);
        QCOMPARE(s.value(u"body"_s).toString(), u"SELECT * FROM pg_locks WHERE granted;"_s);
        QCOMPARE(s.value(u"driverId"_s).toString(), u"postgres"_s);
        QCOMPARE(store.all().size(), 1);
    }

    void needsANameAndSql()
    {
        SnippetStore store(QSqlDatabase{});
        QVERIFY(store.save({{u"name"_s, u" "_s}, {u"body"_s, u"SELECT 1"_s}}).isEmpty());
        QVERIFY(store.save({{u"name"_s, u"x"_s}, {u"body"_s, u"  \n"_s}}).isEmpty());
        QVERIFY(store.snippets().isEmpty());
        store.remove(u"no-such-id"_s); // nothing happens
    }

    void forAnEngine()
    {
        SnippetStore store(QSqlDatabase{});
        store.save({{u"name"_s, u"pg"_s}, {u"body"_s, u"1"_s}, {u"driverId"_s, u"postgres"_s}});
        store.save({{u"name"_s, u"my"_s}, {u"body"_s, u"2"_s}, {u"driverId"_s, u"mysql"_s}});
        store.save({{u"name"_s, u"any"_s}, {u"body"_s, u"3"_s}});
        const auto names = [&](const QString &driver) {
            QStringList out;
            for (const SnippetStore::Snippet &s : store.snippetsFor(driver))
                out << s.name;
            return out;
        };
        QCOMPARE(names(u"postgres"_s), (QStringList{u"any"_s, u"pg"_s}));
        QCOMPARE(names(u"sqlite"_s), QStringList{u"any"_s});
        QCOMPARE(names(QString()), (QStringList{u"any"_s, u"my"_s, u"pg"_s}));
    }

    void names()
    {
        SnippetStore store(QSqlDatabase{});
        QCOMPARE(store.uniqueName(u"Locks"_s), u"Locks"_s);
        store.save({{u"name"_s, u"Locks"_s}, {u"body"_s, u"1"_s}});
        QCOMPARE(store.uniqueName(u"locks"_s), u"locks 2"_s);
        store.save({{u"name"_s, u"Locks 2"_s}, {u"body"_s, u"1"_s}});
        QCOMPARE(store.uniqueName(u"Locks"_s), u"Locks 3"_s);

        QCOMPARE(SnippetStore::nameFor(u"\n  SELECT id, name FROM users WHERE active;"_s),
                 u"SELECT id, name FROM users WHERE"_s);
        QCOMPARE(SnippetStore::nameFor(u"-- Who holds locks\nSELECT * FROM pg_locks"_s),
                 u"SELECT * FROM pg_locks"_s);
        QCOMPARE(SnippetStore::nameFor(u"-- Who holds locks\n"_s), u"Who holds locks"_s);
        QCOMPARE(SnippetStore::nameFor(u"VACUUM;"_s), u"VACUUM"_s);
        QVERIFY(SnippetStore::nameFor(u"  "_s).isEmpty());
    }
};

QTEST_GUILESS_MAIN(TestSnippets)
#include "tst_snippets.moc"
