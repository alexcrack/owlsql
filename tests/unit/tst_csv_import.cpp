// SPDX-License-Identifier: GPL-3.0-or-later
// Import CSV into an existing table (specs/export-import.md §4, §5, slice b1) over a real SQLite
// session: detection and preview, mapping by name and by position, Default and NULL, values
// converted by the column's type, more than one batch, a failing row rolling everything back with
// its line, Delete first, Cancel, and the connection released.
#include "appdatabase.h"
#include "import/csvimport.h"
#include "owl/core/driverregistry.h"
#include "secretstore.h"
#include "session.h"
#include "sessionmanager.h"
#include "sessionstore.h"
#include "sqlitedriver.h"

#include <QFile>
#include <QSignalSpy>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QSqlRecord>
#include <QTemporaryDir>
#include <QTest>

using namespace Qt::StringLiterals;
using namespace owl;
using namespace owl::app;

class TestCsvImport : public QObject
{
    Q_OBJECT

    QTemporaryDir m_dir;
    QString m_dbFile;
    std::unique_ptr<AppDatabase> m_db;
    std::unique_ptr<SessionStore> m_store;
    DriverRegistry m_drivers;
    MemorySecretStore m_secrets;
    std::unique_ptr<SessionManager> m_manager;
    QString m_sessionId;

    static QVariantList personPath()
    {
        return {QVariantMap{{u"kind"_s, u"database"_s}, {u"name"_s, u"main"_s}},
                QVariantMap{{u"kind"_s, u"table"_s}, {u"name"_s, u"person"_s}}};
    }

    QString write(const QString &name, const QByteArray &data) const
    {
        QString path = m_dir.filePath(name);
        QFile f(path);
        if (!f.open(QIODevice::WriteOnly) || f.write(data) != data.size())
            return {};
        return path;
    }

    std::unique_ptr<CsvImport> importer(const QString &file)
    {
        auto i = std::make_unique<CsvImport>(m_manager.get());
        i->setSessionId(m_sessionId);
        i->setTable(personPath());
        i->setFile(file);
        return i;
    }

    static bool done(const CsvImport &i)
    {
        return QTest::qWaitFor([&] { return !i.isRunning(); }, 30000);
    }

    // The query's rows, each as its columns joined with "|" (NULL as "∅").
    QStringList rows(const QString &sql) const
    {
        QStringList out;
        {
            QSqlDatabase db = QSqlDatabase::addDatabase(u"QSQLITE"_s, u"check"_s);
            db.setDatabaseName(m_dbFile);
            if (!db.open())
                return {u"cannot open"_s};
            QSqlQuery q(db);
            if (!q.exec(sql))
                return {q.lastError().text()};
            while (q.next()) {
                QStringList row;
                for (int c = 0; c < q.record().count(); ++c)
                    row << (q.value(c).isNull() ? u"∅"_s : q.value(c).toString());
                out << row.join(u'|');
            }
        }
        QSqlDatabase::removeDatabase(u"check"_s);
        return out;
    }

    void exec(const QString &sql)
    {
        {
            QSqlDatabase db = QSqlDatabase::addDatabase(u"QSQLITE"_s, u"exec"_s);
            db.setDatabaseName(m_dbFile);
            QVERIFY(db.open());
            QSqlQuery q(db);
            QVERIFY2(q.exec(sql), qPrintable(sql));
        }
        QSqlDatabase::removeDatabase(u"exec"_s);
    }

    // `count` people as CSV rows "Name;Age;Score;Active;Code" from id `from`.
    static QByteArray people(int from, int count)
    {
        QByteArray out;
        for (int i = from; i < from + count; ++i) {
            out += "Person " + QByteArray::number(i) + ';' + QByteArray::number(20 + i % 50) + ';'
                + QByteArray::number(i % 10) + ".5;" + (i % 2 ? "true" : "false") + ";C"
                + QByteArray::number(i) + '\n';
        }
        return out;
    }

private slots:
    void initTestCase()
    {
        QVERIFY(m_drivers.add(std::make_shared<sqlite::SqliteDriver>()));
        m_dbFile = m_dir.filePath(u"people.db"_s);
        m_db = std::make_unique<AppDatabase>(u"import"_s);
        QString error;
        QVERIFY(m_db->open(m_dir.filePath(u"owlsql.db"_s), m_dir.filePath(u"backups"_s), &error));
        m_store = std::make_unique<SessionStore>(m_db->database());
        m_manager = std::make_unique<SessionManager>(m_store.get(), &m_drivers, &m_secrets);
        QVariantMap d = m_manager->newDraft(u"sqlite"_s);
        d.insert(u"name"_s, u"people"_s);
        QVariantMap values = d.value(u"values"_s).toMap();
        values.insert(u"database"_s, m_dbFile);
        d.insert(u"values"_s, values);
        m_sessionId = m_manager->save(d).value(u"id"_s).toString();
        QVERIFY(!m_sessionId.isEmpty());
    }

    void init()
    {
        exec(u"DROP TABLE IF EXISTS person"_s);
        exec(u"CREATE TABLE person (id INTEGER PRIMARY KEY, full_name TEXT NOT NULL, age INTEGER, "
             u"score REAL, active BOOLEAN, code TEXT UNIQUE, note TEXT DEFAULT 'none')"_s);
        m_manager->open(m_sessionId);
        QTRY_COMPARE(m_manager->state(m_sessionId), u"connected"_s);
    }

    void detectPreviewAndMapping()
    {
        const QString file
            = write(u"people.csv"_s, "Full Name;AGE;Score;Active;Code\n" + people(1, 3));
        auto i = importer(file);
        const QVariantMap detected = i->detect();
        QCOMPARE(detected.value(u"delimiter"_s).toString(), u";"_s);
        QCOMPARE(detected.value(u"encoding"_s).toString(), u"UTF-8"_s);
        QVERIFY(detected.value(u"header"_s).toBool());
        i->setOptions(detected);
        const QVariantMap preview = i->preview(2);
        QCOMPARE(preview.value(u"columns"_s).toStringList(),
                 (QStringList{u"Full Name"_s, u"AGE"_s, u"Score"_s, u"Active"_s, u"Code"_s}));
        QCOMPARE(i->csvColumns(), preview.value(u"columns"_s).toStringList());
        const QVariantList previewRows = preview.value(u"rows"_s).toList();
        QCOMPARE(previewRows.size(), 2);
        QCOMPARE(previewRows.first().toStringList().first(), u"Person 1"_s);
        QCOMPARE(preview.value(u"lines"_s).toList().first().toInt(), 2);

        // The table's columns, and each matched by name (case, `_` and spaces ignored).
        i->loadTable();
        QTRY_COMPARE(i->columns().size(), 7);
        const QVariantMap fullName = i->columns().at(1).toMap();
        QCOMPARE(fullName.value(u"name"_s).toString(), u"full_name"_s);
        QVERIFY(fullName.value(u"required"_s).toBool());
        QVERIFY(!i->columns().at(6).toMap().value(u"required"_s).toBool()); // note: a default
        QTRY_VERIFY(!i->mapping().isEmpty());
        const QVariantMap mapping = i->mapping();
        QCOMPARE(mapping.value(u"id"_s).toInt(), int(CsvImport::Default));
        QCOMPARE(mapping.value(u"full_name"_s).toInt(), 0);
        QCOMPARE(mapping.value(u"age"_s).toInt(), 1);
        QCOMPARE(mapping.value(u"code"_s).toInt(), 4);
        QCOMPARE(mapping.value(u"note"_s).toInt(), int(CsvImport::Default));
        QVERIFY(i->problems().isEmpty());

        // A required column left out is a problem.
        QVariantMap without = mapping;
        without.insert(u"full_name"_s, int(CsvImport::Default));
        i->setMapping(without);
        QCOMPARE(i->problems(),
                 QStringList{u"full_name needs a value: it has no default and can't be NULL."_s});
        i->setMapping({});
        QCOMPARE(i->problems(),
                 QStringList{u"full_name needs a value: it has no default and "
                             u"can't be NULL."_s}
                     + QStringList{u"No column is imported."_s});
    }

    // More than two batches; values converted by type; empty and "\N" as NULL; defaults kept.
    void imports()
    {
        QByteArray data = "full_name,age,score,active,code\n";
        data += "Empty,,,,\n";
        data += "Marked,\\N,1.25,t,M\n";
        QByteArray more = people(1, 1200);
        more.replace(';', ',');
        data += more;
        auto i = importer(write(u"many.csv"_s, data));
        i->setOptions({{u"delimiter"_s, u","_s}, {u"header"_s, true}, {u"nullText"_s, u"\\N"_s}});
        i->preview(1);
        i->setMapping({{u"full_name"_s, 0},
                       {u"age"_s, 1},
                       {u"score"_s, 2},
                       {u"active"_s, 3},
                       {u"code"_s, 4}});
        QSignalSpy finished(i.get(), &CsvImport::finished);
        i->start();
        QVERIFY(i->isRunning());
        QVERIFY(!i->connectionId().isEmpty());
        const QString tab = i->connectionId();
        QVERIFY(done(*i));
        QCOMPARE(i->state(), CsvImport::State::Finished);
        QVERIFY2(i->error().isEmpty(), qPrintable(i->error()));
        QCOMPARE(finished.count(), 1);
        QCOMPARE(i->rows(), 1202);
        QCOMPARE(i->line(), 1203);
        QVERIFY(i->connectionId().isEmpty());
        QVERIFY(!m_manager->session(m_sessionId)->tabWorker(tab));

        QCOMPARE(rows(u"SELECT count(*) FROM person"_s), QStringList{u"1202"_s});
        QCOMPARE(rows(u"SELECT full_name, age, score, active, code, note FROM person "
                      u"WHERE id <= 3 ORDER BY id"_s),
                 (QStringList{u"Empty|∅|∅|∅|∅|none"_s, u"Marked|∅|1.25|1|M|none"_s,
                              u"Person 1|21|1.5|1|C1|none"_s}));
        // Stored with the column's types, not as text.
        QCOMPARE(rows(u"SELECT DISTINCT typeof(age), typeof(score) FROM person WHERE id > 2"_s),
                 QStringList{u"integer|real"_s});
    }

    // No header: by position; a column mapped to NULL; the empty-is-NULL option off.
    void byPositionAndNull()
    {
        auto i = importer(write(u"plain.csv"_s, "Ann\t30\t\tx\nBo\t40\t\ty\n"));
        i->setOptions(
            {{u"delimiter"_s, u"tab"_s}, {u"header"_s, false}, {u"emptyIsNull"_s, false}});
        i->preview();
        QCOMPARE(i->csvColumns(),
                 (QStringList{u"Column 1"_s, u"Column 2"_s, u"Column 3"_s, u"Column 4"_s}));
        i->loadTable();
        QTRY_VERIFY(!i->mapping().isEmpty());
        // By position from the first column: id ← 1, full_name ← 2…; put it right.
        QCOMPARE(i->mapping().value(u"id"_s).toInt(), 0);
        i->setMapping({{u"full_name"_s, 0},
                       {u"age"_s, 1},
                       {u"note"_s, 2},
                       {u"code"_s, int(CsvImport::Null)}});
        i->start();
        QVERIFY(done(*i));
        QVERIFY2(i->state() == CsvImport::State::Finished, qPrintable(i->error()));
        QCOMPARE(rows(u"SELECT full_name, age, note, code FROM person ORDER BY id"_s),
                 (QStringList{u"Ann|30||∅"_s, u"Bo|40||∅"_s}));
    }

    // A row the table refuses, in the third batch: nothing is kept, and its line is named.
    void failureRollsBack()
    {
        exec(u"INSERT INTO person (full_name, code) VALUES ('Kept', 'K')"_s);
        QByteArray data = "full_name;age;score;active;code\n" + people(1, 1100);
        data.replace("C1050\n", "C7\n"); // a duplicate of line 8's code, on line 1051
        auto i = importer(write(u"dup.csv"_s, data));
        i->setOptions({{u"delimiter"_s, u";"_s}});
        i->preview(1);
        i->loadTable();
        QTRY_VERIFY(!i->mapping().isEmpty());
        i->setDeleteFirst(true);
        i->start();
        QVERIFY(done(*i));
        QCOMPARE(i->state(), CsvImport::State::Failed);
        QCOMPARE(i->errorLine(), 1051);
        QVERIFY2(i->error().startsWith(u"Line 1051: "_s), qPrintable(i->error()));
        QVERIFY2(i->error().contains(u"UNIQUE"_s), qPrintable(i->error()));
        QCOMPARE(i->rows(), 0);
        // Rolled back, the DELETE too.
        QCOMPARE(rows(u"SELECT full_name FROM person"_s), QStringList{u"Kept"_s});
    }

    void deleteFirst()
    {
        exec(u"INSERT INTO person (full_name, code) VALUES ('Old', 'O')"_s);
        auto i = importer(write(u"new.csv"_s, "full_name,code\nNew,N\n"));
        i->preview();
        i->loadTable();
        QTRY_VERIFY(!i->mapping().isEmpty());
        i->setDeleteFirst(true);
        i->start();
        QVERIFY(done(*i));
        QVERIFY2(i->state() == CsvImport::State::Finished, qPrintable(i->error()));
        QCOMPARE(rows(u"SELECT full_name FROM person"_s), QStringList{u"New"_s});
    }

    void cancel()
    {
        auto i
            = importer(write(u"big.csv"_s, "full_name;age;score;active;code\n" + people(1, 20000)));
        i->setOptions({{u"delimiter"_s, u";"_s}});
        i->preview(1);
        i->loadTable();
        QTRY_VERIFY(!i->mapping().isEmpty());
        i->start();
        i->cancel();
        QVERIFY(done(*i));
        QCOMPARE(i->state(), CsvImport::State::Cancelled);
        QCOMPARE(i->rows(), 0);
        QVERIFY(i->connectionId().isEmpty());
        QCOMPARE(rows(u"SELECT count(*) FROM person"_s), QStringList{u"0"_s});
    }

    void failures()
    {
        // A line with too few fields.
        auto shortLine = importer(write(u"short.csv"_s, "full_name,age\nA,1\nB\n"));
        shortLine->setMapping({{u"full_name"_s, 0}, {u"age"_s, 1}});
        shortLine->start();
        QVERIFY(done(*shortLine));
        QCOMPARE(shortLine->state(), CsvImport::State::Failed);
        QCOMPARE(shortLine->errorLine(), 3);
        QCOMPARE(shortLine->error(), u"Line 3 has 1 field(s); age is read from field 2."_s);
        QCOMPARE(rows(u"SELECT count(*) FROM person"_s), QStringList{u"0"_s});

        // An unclosed quote.
        auto quote = importer(write(u"quote.csv"_s, "full_name\n\"A\n"));
        quote->setMapping({{u"full_name"_s, 0}});
        quote->start();
        QVERIFY(done(*quote));
        QCOMPARE(quote->error(), u"Line 2: a quoted field isn't closed."_s);

        // A required column left out: refused before anything is written.
        auto required = importer(write(u"req.csv"_s, "age\n1\n"));
        required->setMapping({{u"age"_s, 0}});
        required->start();
        QVERIFY(done(*required));
        QCOMPARE(required->error(),
                 u"full_name needs a value: it has no default and can't be NULL."_s);

        auto noFile = importer(QString());
        noFile->start();
        QCOMPARE(noFile->error(), u"Choose a file to import."_s);
        auto missing = importer(m_dir.filePath(u"missing.csv"_s));
        missing->setMapping({{u"full_name"_s, 0}});
        missing->start();
        QVERIFY(done(*missing));
        QVERIFY(missing->error().startsWith(u"Can't read "_s));
        auto encoding = importer(write(u"enc.csv"_s, "a\n"));
        encoding->setOptions({{u"encoding"_s, u"no-such"_s}});
        encoding->start();
        QCOMPARE(encoding->error(), u"Unknown encoding: no-such"_s);

        m_manager->close(m_sessionId);
        QTRY_VERIFY(m_manager->state(m_sessionId) != u"connected"_s);
        auto closed = importer(write(u"x.csv"_s, "full_name\nA\n"));
        closed->start();
        QCOMPARE(closed->state(), CsvImport::State::Failed);
        QCOMPARE(closed->error(), u"Not connected."_s);
    }

    // For the dialog: which preview cells convert, and the statement the prod confirmation shows.
    void convertibleAndStatement()
    {
        auto i = importer(write(u"conv.csv"_s, "full_name,age,score,active\nA,1,2.5,yes\n"));
        i->setOptions({{u"nullText"_s, u"NA"_s}});
        i->loadTable();
        QTRY_COMPARE(i->columns().size(), 7);
        QVERIFY(i->convertible(u"age"_s, u"42"_s));
        QVERIFY(!i->convertible(u"age"_s, u"abc"_s));
        QVERIFY(i->convertible(u"age"_s, QString())); // empty is NULL
        QVERIFY(i->convertible(u"age"_s, u"NA"_s)); // the NULL text
        QVERIFY(!i->convertible(u"score"_s, u"2,5"_s));
        QVERIFY(i->convertible(u"active"_s, u"yes"_s));
        QVERIFY(!i->convertible(u"active"_s, u"maybe"_s));
        QVERIFY(i->convertible(u"full_name"_s, u"anything"_s));
        i->setOptions({{u"emptyIsNull"_s, false}});
        QVERIFY(!i->convertible(u"age"_s, QString()));

        i->setMapping({{u"full_name"_s, 0}, {u"age"_s, int(CsvImport::Null)}});
        QCOMPARE(i->statementPreview(),
                 u"INSERT INTO \"main\".\"person\" (\"full_name\", \"age\") VALUES (?, ?)"_s);
        i->setMapping({});
        QCOMPARE(i->statementPreview(), QString());
    }

    // §4.1: a new table's types from its values, on each engine.
    void inferType_data()
    {
        QTest::addColumn<QStringList>("values");
        QTest::addColumn<QString>("postgres");
        QTest::addColumn<QString>("mysql");
        QTest::addColumn<QString>("sqlite");
        const auto row = [](const char *name, const QStringList &values, const QString &pg,
                            const QString &my, const QString &lite) {
            QTest::newRow(name) << values << pg << my << lite;
        };
        row("none", {}, u"text"_s, u"varchar(255)"_s, u"TEXT"_s);
        row("integer", {u"1"_s, u"-20"_s, u"0"_s, u"+3"_s}, u"integer"_s, u"int"_s, u"INTEGER"_s);
        row("bigint", {u"1"_s, u"3000000000"_s}, u"bigint"_s, u"bigint"_s, u"INTEGER"_s);
        row("too big", {u"99999999999999999999"_s}, u"numeric"_s, u"decimal(20,0)"_s, u"NUMERIC"_s);
        row("decimal", {u"1"_s, u"-12.5"_s, u"0.125"_s}, u"numeric"_s, u"decimal(5,3)"_s,
            u"NUMERIC"_s);
        row("leading zeros", {u"007"_s, u"12"_s}, u"text"_s, u"varchar(255)"_s, u"TEXT"_s);
        row("exponent", {u"1e5"_s}, u"text"_s, u"varchar(255)"_s, u"TEXT"_s);
        row("no digits after the point", {u"1."_s}, u"text"_s, u"varchar(255)"_s, u"TEXT"_s);
        row("boolean", {u"true"_s, u"F"_s, u"yes"_s, u"No"_s}, u"boolean"_s, u"boolean"_s,
            u"BOOLEAN"_s);
        row("0 and 1", {u"0"_s, u"1"_s}, u"integer"_s, u"int"_s, u"INTEGER"_s);
        row("date", {u"2024-02-29"_s}, u"date"_s, u"date"_s, u"DATE"_s);
        row("not a date", {u"2023-02-29"_s}, u"text"_s, u"varchar(255)"_s, u"TEXT"_s);
        row("timestamp", {u"2024-05-01 10:30"_s, u"2024-05-02T08:00:00"_s, u"2024-05-03"_s},
            u"timestamp"_s, u"datetime"_s, u"DATETIME"_s);
        row("fractions", {u"2024-05-01 10:30:00.250"_s}, u"timestamp"_s, u"datetime(6)"_s,
            u"DATETIME"_s);
        row("with an offset", {u"2024-05-01T10:30:00+02:00"_s}, u"text"_s, u"varchar(255)"_s,
            u"TEXT"_s);
        row("long text", {QString(300, u'x')}, u"text"_s, u"text"_s, u"TEXT"_s);
    }

    void inferType()
    {
        QFETCH(QStringList, values);
        QFETCH(QString, postgres);
        QFETCH(QString, mysql);
        QFETCH(QString, sqlite);
        QCOMPARE(CsvImport::inferType(u"postgres"_s, values), postgres);
        QCOMPARE(CsvImport::inferType(u"mysql"_s, values), mysql);
        QCOMPARE(CsvImport::inferType(u"sqlite"_s, values), sqlite);
    }

    void identifier()
    {
        QCOMPARE(CsvImport::identifier(u" Full Name "_s, u"x"_s), u"full_name"_s);
        QCOMPARE(CsvImport::identifier(u"E-mail (work)"_s, u"x"_s), u"e_mail_work"_s);
        QCOMPARE(CsvImport::identifier(u"Цена, ₽"_s, u"x"_s), u"цена"_s);
        QCOMPARE(CsvImport::identifier(u"--"_s, u"column_2"_s), u"column_2"_s);
    }

    // §4.1: the columns from the file, the CREATE TABLE, the rows in, the tree told.
    void intoNewTable()
    {
        exec(u"DROP TABLE IF EXISTS sales_2024"_s);
        const QString file = write(u"Sales 2024.csv"_s,
                                   "Id,Full Name,Amount,Paid,Day,Full name\n"
                                   "1,Ann,12.50,yes,2024-01-02,a\n"
                                   "2,Bo,,no,2024-01-03,b\n"
                                   "3,Cy,7,,2024-01-04,\n");
        auto i = importer(file);
        i->setOptions(i->detect());
        QCOMPARE(i->tableNameFromFile(), u"sales_2024"_s);
        QVariantList path = personPath().mid(0, 1);
        path << QVariantMap{{u"kind"_s, u"table"_s}, {u"name"_s, u"sales_2024"_s}};
        i->setTable(path);
        i->setCreateTable(true);
        QCOMPARE(i->problems(), QStringList{u"No column is imported."_s});

        const QVariantList columns = i->inferColumns(i->preview().value(u"rows"_s).toList());
        QStringList described;
        for (const QVariant &v : columns) {
            const QVariantMap c = v.toMap();
            described << u"%1 %2 %3"_s.arg(c.value(u"name"_s).toString(),
                                           c.value(u"type"_s).toString(),
                                           c.value(u"source"_s).toString());
        }
        QCOMPARE(described,
                 (QStringList{u"id INTEGER 0"_s, u"full_name TEXT 1"_s, u"amount NUMERIC 2"_s,
                              u"paid BOOLEAN 3"_s, u"day DATE 4"_s, u"full_name_2 TEXT 5"_s}));
        i->setNewColumns(columns);
        i->setPrimaryKey(u"id"_s);
        QVERIFY(i->problems().isEmpty());
        QVERIFY(!i->convertible(u"amount"_s, u"1,5"_s));
        QVERIFY(i->convertible(u"amount"_s, u"1.5"_s));
        const QString sql = i->createPlan().value(u"sql"_s).toString();
        QVERIFY2(sql.startsWith(u"CREATE TABLE \"main\".\"sales_2024\""_s), qPrintable(sql));
        QVERIFY2(sql.contains(u"PRIMARY KEY"_s), qPrintable(sql));
        QCOMPARE(
            i->statementPreview(),
            u"INSERT INTO \"main\".\"sales_2024\" (\"id\", \"full_name\", \"amount\", \"paid\", "
            u"\"day\", \"full_name_2\") VALUES (?, ?, ?, ?, ?, ?)"_s);

        // Duplicate names are the dialect's to refuse.
        QVariantList twice = columns;
        QVariantMap second = twice.at(1).toMap();
        second.insert(u"name"_s, u"id"_s);
        twice[1] = second;
        i->setNewColumns(twice);
        QCOMPARE(i->problems().size(), 1);
        i->setNewColumns(columns);
        i->loadTypes();
        QTRY_VERIFY(i->typeChoices().contains(u"INTEGER"_s));

        i->start();
        QVERIFY(done(*i));
        QVERIFY2(i->error().isEmpty(), qPrintable(i->error()));
        QCOMPARE(i->state(), CsvImport::State::Finished);
        QCOMPARE(i->rows(), 3);
        QCOMPARE(rows(u"SELECT id, full_name, amount, paid, day, full_name_2 FROM sales_2024 "
                      u"ORDER BY id"_s),
                 (QStringList{u"1|Ann|12.5|1|2024-01-02|a"_s, u"2|Bo|∅|0|2024-01-03|b"_s,
                              u"3|Cy|7|∅|2024-01-04|∅"_s}));
        QCOMPARE(rows(u"SELECT pk FROM pragma_table_info('sales_2024') WHERE name = 'id'"_s),
                 QStringList{u"1"_s});

        // A failure takes the table with it: one transaction (a duplicate key on line 3).
        exec(u"DROP TABLE sales_2024"_s);
        auto failing = importer(write(u"dup.csv"_s, "id,name\n1,a\n1,b\n"));
        failing->setOptions(failing->detect());
        failing->setTable(path);
        failing->setCreateTable(true);
        failing->setNewColumns(failing->inferColumns(failing->preview().value(u"rows"_s).toList()));
        failing->setPrimaryKey(u"id"_s);
        failing->start();
        QVERIFY(done(*failing));
        QCOMPARE(failing->state(), CsvImport::State::Failed);
        QCOMPARE(failing->errorLine(), 3);
        QCOMPARE(rows(u"SELECT count(*) FROM sqlite_master WHERE name = 'sales_2024'"_s),
                 QStringList{u"0"_s});

        // An existing table of that name: the server's error, nothing changed.
        auto exists = importer(write(u"person.csv"_s, "a\n1\n"));
        exists->setOptions(exists->detect());
        QVariantList personTable = personPath();
        exists->setTable(personTable);
        exists->setCreateTable(true);
        exists->setNewColumns(exists->inferColumns(exists->preview().value(u"rows"_s).toList()));
        exists->start();
        QVERIFY(done(*exists));
        QCOMPARE(exists->state(), CsvImport::State::Failed);
        QVERIFY2(exists->error().contains(u"already exists"_s), qPrintable(exists->error()));
    }

    void rowsPerStatement()
    {
        QCOMPARE(CsvImport::rowsPerStatement(u"postgres"_s, 5), 500);
        QCOMPARE(CsvImport::rowsPerStatement(u"sqlite"_s, 100), 327);
        QCOMPARE(CsvImport::rowsPerStatement(u"mysql"_s, 1000), 65);
        QCOMPARE(CsvImport::rowsPerStatement(u"mysql"_s, 100000), 1);
    }
};

QTEST_GUILESS_MAIN(TestCsvImport)
#include "tst_csv_import.moc"
