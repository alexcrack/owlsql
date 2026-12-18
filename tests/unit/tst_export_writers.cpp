// SPDX-License-Identifier: GPL-3.0-or-later
// The export writers (specs/export-import.md §2, decision 246): CSV, TSV, JSON, JSON Lines and
// SQL INSERT text from columns and rows.
#include "export/exportwriter.h"
#include "sqlitedialect.h"

#include <QDate>
#include <QJsonDocument>
#include <QTest>

using namespace owl;
using namespace owl::app;
using namespace Qt::StringLiterals;

class TestExportWriters : public QObject
{
    Q_OBJECT

    static QList<ExportColumn> columns()
    {
        return {{.name = u"id"_s, .kind = ValueKind::Int},
                {.name = u"name"_s, .kind = ValueKind::Text},
                {.name = u"price"_s, .kind = ValueKind::Decimal}};
    }

    static QList<QList<Value>> rows()
    {
        return {{Value::fromInt(1), Value::text(u"Alice"_s), Value::decimal(u"10.50"_s)},
                {Value::fromInt(2), Value::text(u"O\"Brien, Bob\nJr."_s), Value()}};
    }

    static QString all(ExportWriter &writer, const QList<ExportColumn> &cols,
                       const QList<QList<Value>> &data)
    {
        QString out = writer.begin(cols);
        for (const QList<Value> &row : data)
            out += writer.row(row);
        return out + writer.end();
    }

    sqlite::SqliteDialect m_dialect;

private slots:
    void csv()
    {
        CsvWriter writer;
        QCOMPARE(all(writer, columns(), rows()),
                 u"id,name,price\r\n1,Alice,10.50\r\n2,\"O\"\"Brien, Bob\nJr.\",\r\n"_s);
    }

    void csvOptions()
    {
        CsvWriter writer({.delimiter = u';',
                          .quote = u'\'',
                          .header = false,
                          .nullText = u"NULL"_s,
                          .lineEnd = u"\n"_s,
                          .quoting = true,
                          .escapeControls = true});
        QCOMPARE(all(writer, columns(),
                     {{Value::fromInt(1), Value::text(u"a;b"_s), Value()},
                      {Value::fromInt(2), Value::text(u"it's"_s), Value::text(u"x,y"_s)}}),
                 u"1;'a;b';NULL\n2;'it''s';x,y\n"_s);
    }

    void tsv()
    {
        CsvWriter writer(CsvWriter::tsv());
        QCOMPARE(
            all(writer, columns(), {{Value::fromInt(1), Value::text(u"a\tb\nc\\d"_s), Value()}}),
            u"id\tname\tprice\n1\ta\\tb\\nc\\\\d\t\n"_s);
    }

    void tsvAsCopy()
    {
        CsvOptions options = CsvWriter::tsv();
        options.escapeControls = false;
        CsvWriter writer(options);
        QCOMPARE(all(writer, columns(), {{Value::fromInt(1), Value::text(u"a\tb\nc"_s), Value()}}),
                 u"id\tname\tprice\n1\ta b c\t\n"_s);
    }

    void values()
    {
        const QList<ExportColumn> cols{{.name = u"v"_s, .kind = ValueKind::Unknown}};
        CsvWriter writer({.delimiter = u',',
                          .quote = u'"',
                          .header = false,
                          .nullText = {},
                          .lineEnd = u"\n"_s,
                          .quoting = true,
                          .escapeControls = true});
        QCOMPARE(all(writer, cols,
                     {{Value::fromBool(true)},
                      {Value::fromDouble(0.25)},
                      {Value::bytes(QByteArray::fromHex("cafe"))},
                      {Value::date(QDate(2026, 12, 18))},
                      {Value::text(u"żółw 🦉"_s)}}),
                 u"true\n0.25\n0xcafe\n2026-12-18\nżółw 🦉\n"_s);
    }

    void jsonPretty()
    {
        JsonWriter writer;
        const QString out = all(writer, columns(), rows());
        QCOMPARE(out,
                 u"[\n  {\"id\": 1, \"name\": \"Alice\", \"price\": \"10.50\"},\n"
                 u"  {\"id\": 2, \"name\": \"O\\\"Brien, Bob\\nJr.\", \"price\": null}\n]\n"_s);
        QVERIFY(QJsonDocument::fromJson(out.toUtf8()).isArray());
    }

    void jsonCompactAndLines()
    {
        JsonWriter compact(JsonWriter::Style::Compact);
        QCOMPARE(all(compact, columns(), rows().mid(0, 1)),
                 u"[{\"id\":1,\"name\":\"Alice\",\"price\":\"10.50\"}]\n"_s);
        JsonWriter lines(JsonWriter::Style::Lines);
        QCOMPARE(all(lines, columns(), rows()),
                 u"{\"id\":1,\"name\":\"Alice\",\"price\":\"10.50\"}\n"
                 u"{\"id\":2,\"name\":\"O\\\"Brien, Bob\\nJr.\",\"price\":null}\n"_s);
    }

    void jsonValues()
    {
        QCOMPARE(JsonWriter::value(Value::json(u"{\"a\": [1, 2]}"_s)), u"{\"a\": [1, 2]}"_s);
        QCOMPARE(JsonWriter::value(Value::json(u"not json"_s)), u"\"not json\""_s);
        QCOMPARE(JsonWriter::value(Value::fromDouble(std::numeric_limits<double>::infinity())),
                 u"\"inf\""_s);
        QCOMPARE(JsonWriter::value(Value::fromBool(false)), u"false"_s);
    }

    void emptyResults()
    {
        JsonWriter pretty;
        QCOMPARE(all(pretty, columns(), {}), u"[]\n"_s);
        QVERIFY(QJsonDocument::fromJson(u"[]"_s.toUtf8()).isArray());
        CsvWriter csv;
        QCOMPARE(all(csv, columns(), {}), u"id,name,price\r\n"_s);
        SqlInsertWriter sql(m_dialect, {.table = u"t"_s, .rowsPerStatement = 10, .prologue = {}});
        QCOMPARE(all(sql, columns(), {}), QString());
    }

    void sqlOnePerRow()
    {
        SqlInsertWriter writer(
            m_dialect, {.table = u"\"main\".\"t\""_s, .rowsPerStatement = 1, .prologue = {}});
        QCOMPARE(
            all(writer, columns(), rows()),
            u"INSERT INTO \"main\".\"t\" (\"id\", \"name\", \"price\") VALUES (1, 'Alice', "
            u"10.50);\n"
            u"INSERT INTO \"main\".\"t\" (\"id\", \"name\", \"price\") VALUES (2, 'O\"Brien, Bob\nJr.', NULL);\n"_s);
    }

    void sqlBatched()
    {
        SqlInsertWriter writer(m_dialect,
                               {.table = u"t"_s,
                                .rowsPerStatement = 2,
                                .prologue = u"CREATE TABLE t (id INTEGER);"_s});
        QList<QList<Value>> data;
        for (int i = 1; i <= 3; ++i)
            data << QList<Value>{Value::fromInt(i)};
        QCOMPARE(all(writer, {{.name = u"id"_s, .kind = ValueKind::Int}}, data),
                 u"CREATE TABLE t (id INTEGER);\n\n"
                 u"INSERT INTO t (\"id\") VALUES\n  (1),\n  (2);\n"
                 u"INSERT INTO t (\"id\") VALUES\n  (3);\n"_s);
    }

    void truncatedCounted()
    {
        Value cut = Value::text(u"abc"_s);
        cut.setTruncated(100000);
        CsvWriter writer;
        all(writer, columns(), {{Value::fromInt(1), cut, Value()}});
        QCOMPARE(writer.truncatedValues(), 1);
    }

    void byFormat()
    {
        QVERIFY(dynamic_cast<CsvWriter *>(makeExportWriter(u"csv"_s, {}, nullptr).get()));
        QVERIFY(dynamic_cast<CsvWriter *>(makeExportWriter(u"tsv"_s, {}, nullptr).get()));
        QVERIFY(dynamic_cast<JsonWriter *>(makeExportWriter(u"json"_s, {}, nullptr).get()));
        QVERIFY(dynamic_cast<JsonWriter *>(makeExportWriter(u"jsonl"_s, {}, nullptr).get()));
        QVERIFY(!makeExportWriter(u"sql"_s, {}, nullptr)); // needs a dialect
        QVERIFY(dynamic_cast<SqlInsertWriter *>(
            makeExportWriter(u"sql"_s, {{u"table"_s, u"t"_s}}, &m_dialect).get()));
        QVERIFY(!makeExportWriter(u"xlsx"_s, {}, &m_dialect));

        // Options as the dialog keeps them.
        const auto csv = makeExportWriter(u"csv"_s,
                                          {{u"delimiter"_s, u"tab"_s},
                                           {u"header"_s, false},
                                           {u"nullText"_s, u"\\N"_s},
                                           {u"lineEnd"_s, u"lf"_s}},
                                          nullptr);
        QCOMPARE(all(*csv, columns(), {{Value::fromInt(1), Value::text(u"a b"_s), Value()}}),
                 u"1\ta b\t\\N\n"_s);
        const auto json = makeExportWriter(u"json"_s, {{u"pretty"_s, false}}, nullptr);
        QCOMPARE(all(*json, columns(), {}), u"[]\n"_s);
    }
};

QTEST_GUILESS_MAIN(TestExportWriters)
#include "tst_export_writers.moc"
