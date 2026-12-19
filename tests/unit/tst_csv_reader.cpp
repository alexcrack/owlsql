// SPDX-License-Identifier: GPL-3.0-or-later
// The CSV reader (specs/export-import.md §4, slice b1): RFC 4180 records, line numbers,
// encodings, a stream larger than one chunk, and the detection of delimiter, encoding and header.
#include "import/csvreader.h"

#include <QBuffer>
#include <QStringEncoder>
#include <QTest>

using namespace Qt::StringLiterals;
using namespace owl::app;

namespace {

// Every record of `data`, with the line each started on, and the reader's error.
struct Read
{
    QList<QStringList> records;
    QList<qint64> lines;
    QString error;
};

Read readAll(const QByteArray &data, const CsvFormat &format = {})
{
    QByteArray copy = data;
    QBuffer buffer(&copy);
    buffer.open(QIODevice::ReadOnly);
    CsvReader reader(&buffer, format);
    Read out;
    QStringList fields;
    while (reader.next(fields)) {
        out.records << fields;
        out.lines << reader.line();
    }
    out.error = reader.error();
    return out;
}

} // namespace

class TestCsvReader : public QObject
{
    Q_OBJECT

private slots:
    void records()
    {
        const Read r = readAll("id,name,note\r\n"
                               "1,Alice,\"says \"\"hi\"\", often\"\r\n"
                               "2,\"Bob\r\nJr.\",\r\n"
                               "3,,\"\"\n"
                               "4,O\"Brien,x"); // a stray quote, no last line break
        QVERIFY2(r.error.isEmpty(), qPrintable(r.error));
        QCOMPARE(r.records.size(), 5);
        QCOMPARE(r.records.at(0), (QStringList{u"id"_s, u"name"_s, u"note"_s}));
        QCOMPARE(r.records.at(1), (QStringList{u"1"_s, u"Alice"_s, u"says \"hi\", often"_s}));
        QCOMPARE(r.records.at(2), (QStringList{u"2"_s, u"Bob\r\nJr."_s, QString()}));
        QCOMPARE(r.records.at(3), (QStringList{u"3"_s, QString(), QString()}));
        QCOMPARE(r.records.at(4), (QStringList{u"4"_s, u"O\"Brien"_s, u"x"_s}));
        // Lines: the quoted line break counts.
        QCOMPARE(r.lines, (QList<qint64>{1, 2, 3, 5, 6}));
    }

    void lineEndings()
    {
        const Read lf = readAll("a,b\n1,2\n");
        QCOMPARE(lf.records.size(), 2);
        const Read cr = readAll("a,b\r1,2\r");
        QCOMPARE(cr.records, (QList<QStringList>{{u"a"_s, u"b"_s}, {u"1"_s, u"2"_s}}));
        QCOMPARE(cr.lines, (QList<qint64>{1, 2}));
        // An empty line is a record of one empty field; the caller skips it.
        const Read blank = readAll("a\n\nb\n");
        QCOMPARE(blank.records, (QList<QStringList>{{u"a"_s}, {QString()}, {u"b"_s}}));
        QCOMPARE(readAll("").records.size(), 0);
    }

    void options()
    {
        CsvFormat f;
        f.delimiter = u';';
        f.quote = u'\'';
        f.skipLines = 2;
        const Read r = readAll("Report\n\"title\";x\nid;name\n1;'a;b'\n2;\"q\"\n", f);
        QCOMPARE(
            r.records,
            (QList<QStringList>{{u"id"_s, u"name"_s}, {u"1"_s, u"a;b"_s}, {u"2"_s, u"\"q\""_s}}));
        QCOMPARE(r.lines.first(), 3);
        f.delimiter = u'\t';
        f.quote = u'"';
        f.skipLines = 0;
        QCOMPARE(readAll("a\tb,c\n", f).records.first(), (QStringList{u"a"_s, u"b,c"_s}));
    }

    void unclosedQuote()
    {
        const Read r = readAll("id,name\n1,\"Alice\n2,Bob\n");
        QCOMPARE(r.records.size(), 1);
        QCOMPARE(r.error, u"Line 2: a quoted field isn't closed."_s);
    }

    void encodings()
    {
        // A BOM is skipped; UTF-16 and Latin-1 decode.
        QCOMPARE(readAll("\xEF\xBB\xBFid,name\n").records.first().first(), u"id"_s);
        QStringEncoder utf16(QStringEncoder::Utf16LE, QStringEncoder::Flag::WriteBom);
        CsvFormat f16;
        f16.encoding = u"UTF-16LE"_s;
        QCOMPARE(readAll(utf16.encode(u"é,ü\n"_s), f16).records.first(),
                 (QStringList{u"é"_s, u"ü"_s}));
        CsvFormat latin;
        latin.encoding = u"ISO-8859-1"_s;
        QCOMPARE(readAll("caf\xE9\n", latin).records.first().first(), u"café"_s);
        CsvFormat unknown;
        unknown.encoding = u"no-such-encoding"_s;
        QBuffer none;
        QVERIFY(!CsvReader(&none, unknown).isValid());
    }

    // More than one 64 KB chunk: a multi-byte character and a quoted field across the seams.
    void stream()
    {
        QByteArray data = "id,text\n";
        QStringList expected;
        for (int i = 1; i <= 20000; ++i) {
            const QString text
                = i % 7 == 0 ? u"é \"q\", line\nbreak %1"_s.arg(i) : u"value é %1"_s.arg(i);
            expected << text;
            QString quoted = text;
            quoted.replace(u"\""_s, u"\"\""_s);
            data += QByteArray::number(i) + ",\"" + quoted.toUtf8() + "\"\n";
        }
        QVERIFY(data.size() > qsizetype{4} * 64 * 1024);
        const Read r = readAll(data);
        QVERIFY2(r.error.isEmpty(), qPrintable(r.error));
        QCOMPARE(r.records.size(), 20001);
        for (int i = 1; i <= 20000; ++i)
            QCOMPARE(r.records.at(i).at(1), expected.at(i - 1));
        // Line breaks inside fields count: record i starts after i - 1 + the earlier breaks.
        QCOMPARE(r.lines.at(14), 14 + 14 / 7 - 1 + 1);
    }

    void detect_data()
    {
        QTest::addColumn<QByteArray>("sample");
        QTest::addColumn<QChar>("delimiter");
        QTest::addColumn<QString>("encoding");
        QTest::addColumn<bool>("header");
        QTest::addRow("comma") << QByteArray("id,name\n1,Alice\n2,Bob\n") << QChar(u',')
                               << u"UTF-8"_s << true;
        // Commas inside the values: the semicolon splits every line the same way.
        QTest::addRow("semicolon")
            << QByteArray("id;price\n1;10,50\n2;3,25\n") << QChar(u';') << u"UTF-8"_s << true;
        QTest::addRow("tab") << QByteArray("a\tb\tc\n1\t2\t3\n") << QChar(u'\t') << u"UTF-8"_s
                             << true;
        QTest::addRow("pipe") << QByteArray("x|y\n1|2\n") << QChar(u'|') << u"UTF-8"_s << true;
        QTest::addRow("no header")
            << QByteArray("1,Alice\n2,Bob\n") << QChar(u',') << u"UTF-8"_s << false;
        QTest::addRow("repeated names")
            << QByteArray("a,a\n1,2\n") << QChar(u',') << u"UTF-8"_s << false;
        QTest::addRow("quoted delimiters") << QByteArray("name,note\n\"a;b;c\",x\n\"d;e\",y\n")
                                           << QChar(u',') << u"UTF-8"_s << true;
        QTest::addRow("bom") << QByteArray("\xEF\xBB\xBFid,name\n1,x\n") << QChar(u',')
                             << u"UTF-8"_s << true;
        QTest::addRow("latin") << QByteArray("id;caf\xE9\n1;x\n") << QChar(u';')
                               << (QStringDecoder(u"windows-1252"_s).isValid() ? u"windows-1252"_s
                                                                               : u"ISO-8859-1"_s)
                               << true;
    }

    void detect()
    {
        QFETCH(QByteArray, sample);
        QFETCH(QChar, delimiter);
        QFETCH(QString, encoding);
        QFETCH(bool, header);
        const CsvFormat f = CsvReader::detect(sample);
        QCOMPARE(f.delimiter, delimiter);
        QCOMPARE(f.encoding, encoding);
        QCOMPARE(f.header, header);
        QCOMPARE(f.quote, QChar(u'"'));
    }

    void detectUtf16()
    {
        QStringEncoder utf16(QStringEncoder::Utf16LE, QStringEncoder::Flag::WriteBom);
        const CsvFormat f = CsvReader::detect(utf16.encode(u"id;name\n1;x\n"_s));
        QCOMPARE(f.encoding, u"UTF-16LE"_s);
        QCOMPARE(f.delimiter, QChar(u';'));
    }
};

QTEST_GUILESS_MAIN(TestCsvReader)
#include "tst_csv_reader.moc"
