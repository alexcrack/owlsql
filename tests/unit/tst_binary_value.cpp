// SPDX-License-Identifier: GPL-3.0-or-later
// The binary value editor (M2.1b-4): hex lines, text, image detection, files.
#include "binaryvalue.h"

#include <QBuffer>
#include <QImage>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>

using namespace Qt::StringLiterals;
using owl::app::BinaryValue;

class TestBinaryValue : public QObject
{
    Q_OBJECT

    static QByteArray png(int width, int height)
    {
        QImage image(width, height, QImage::Format_ARGB32);
        image.fill(Qt::red);
        QByteArray out;
        QBuffer buffer(&out);
        buffer.open(QIODevice::WriteOnly);
        image.save(&buffer, "PNG");
        return out;
    }

private slots:
    void hexLines()
    {
        BinaryValue v;
        QCOMPARE(v.lineCount(), 0);
        QCOMPARE(v.hexLine(0), QString());
        v.setBytes(QByteArray("Hello, world!\n\x00\x01\x7f\xff", 18));
        QCOMPARE(v.size(), 18);
        QCOMPARE(v.lineCount(), 2);
        QCOMPARE(
            v.hexLine(0),
            u"00000000  48 65 6c 6c 6f 2c 20 77  6f 72 6c 64 21 0a 00 01  |Hello, world!...|"_s);
        QCOMPARE(v.hexLine(1),
                 u"00000010  7f ff                                             |..|"_s);
        QCOMPARE(v.hexLine(2), QString());
        QCOMPARE(v.hexLine(-1), QString());
    }

    void text()
    {
        BinaryValue v;
        v.setBytes(u"Grüße 🦉"_s.toUtf8());
        QVERIFY(v.isUtf8());
        QVERIFY(v.isTextLike());
        QCOMPARE(v.text(), u"Grüße 🦉"_s);
        QCOMPARE(v.suggestedSuffix(), u"txt"_s);
        v.setBytes(QByteArray("caf\xe9", 4)); // Latin-1
        QVERIFY(!v.isUtf8());
        QVERIFY(!v.isTextLike());
        QCOMPARE(v.text(), u"café"_s);
        v.setBytes(QByteArray("a\x00b", 3)); // valid UTF-8, but not text
        QVERIFY(v.isUtf8());
        QVERIFY(!v.isTextLike());
        v.setBytes(QByteArray(qsizetype(3) * 1024 * 1024, 'a'));
        QCOMPARE(v.text().size(), BinaryValue::MaxTextChars);
        v.setBytes({});
        QCOMPARE(v.suggestedSuffix(), u"bin"_s);
    }

    void images()
    {
        BinaryValue v;
        QSignalSpy changed(&v, &BinaryValue::bytesChanged);
        v.setBytes(png(7, 5));
        QCOMPARE(changed.count(), 1);
        QCOMPARE(v.imageFormat(), u"png"_s);
        QCOMPARE(v.imageSize(), QSize(7, 5));
        QCOMPARE(v.suggestedSuffix(), u"png"_s);
        QVERIFY(v.imageSource().toString().startsWith(u"data:image/png;base64,iVBOR"_s));
        // Noise is not a picture, even where a lenient format plugin would take it.
        v.setBytes(QByteArray::fromHex("000a0b0c0d0e0f1011121314"));
        QCOMPARE(v.imageFormat(), QString());
        QVERIFY(v.imageSource().isEmpty());
        QCOMPARE(v.suggestedSuffix(), u"bin"_s);
    }

    void files()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QUrl file = QUrl::fromLocalFile(dir.filePath(u"value.bin"_s));
        BinaryValue v;
        v.setBytes(QByteArray("\x00\x01\x02", 3));
        QVERIFY(v.saveFile(file));
        BinaryValue w;
        QVERIFY(w.loadFile(file));
        QCOMPARE(w.bytes(), QByteArray("\x00\x01\x02", 3));
        QVERIFY(w.error().isEmpty());

        QVERIFY(!w.loadFile(QUrl::fromLocalFile(dir.filePath(u"missing"_s))));
        QVERIFY(w.error().contains(u"missing"_s));
        QCOMPARE(w.size(), 3); // kept
        QVERIFY(!w.saveFile(QUrl::fromLocalFile(dir.filePath(u"no/such/dir/x"_s))));
        QVERIFY(!w.error().isEmpty());
    }
};

QTEST_GUILESS_MAIN(TestBinaryValue)
#include "tst_binary_value.moc"
