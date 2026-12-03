// SPDX-License-Identifier: GPL-3.0-or-later
#include "binaryvalue.h"

#include <QBuffer>
#include <QFile>
#include <QImageReader>
#include <QLocale>
#include <QSaveFile>
#include <QUtf8StringView>

#include <algorithm>

using namespace Qt::StringLiterals;

namespace owl::app {

BinaryValue::BinaryValue(QObject *parent)
    : QObject(parent)
{ }

void BinaryValue::setBytes(const QByteArray &bytes)
{
    m_bytes = bytes;
    m_imageFormat.clear();
    m_imageSize = {};
    if (!bytes.isEmpty()) {
        QBuffer buffer(&m_bytes);
        buffer.open(QIODevice::ReadOnly);
        QImageReader reader(&buffer);
        // The spec's formats (and BMP / ICO); content sniffing of others (TGA…) matches noise.
        static const QStringList shown{u"png"_s, u"jpeg"_s, u"gif"_s, u"webp"_s,
                                       u"svg"_s, u"bmp"_s,  u"ico"_s};
        if (reader.canRead() && shown.contains(QString::fromLatin1(reader.format()))) {
            m_imageFormat = QString::fromLatin1(reader.format());
            m_imageSize = reader.size();
        }
    }
    m_utf8 = QUtf8StringView(m_bytes).isValidUtf8();
    // Text: no control bytes but tab, line feed, form feed and carriage return.
    m_textLike
        = m_utf8 && std::ranges::none_of(m_bytes, [](char c) {
              const auto b = static_cast<uchar>(c);
              return (b < 0x20 && b != '\t' && b != '\n' && b != '\f' && b != '\r') || b == 0x7f;
          });
    setError({});
    emit bytesChanged();
}

int BinaryValue::lineCount() const
{
    return static_cast<int>((m_bytes.size() + BytesPerLine - 1) / BytesPerLine);
}

QUrl BinaryValue::imageSource() const
{
    if (m_imageFormat.isEmpty())
        return {};
    const QString mime = m_imageFormat == u"svg" ? u"image/svg+xml"_s : u"image/"_s + m_imageFormat;
    return QUrl(u"data:"_s + mime + u";base64,"_s + QString::fromLatin1(m_bytes.toBase64()));
}

QString BinaryValue::hexLine(int line) const
{
    const qsizetype start = static_cast<qsizetype>(line) * BytesPerLine;
    if (line < 0 || start >= m_bytes.size())
        return {};
    const qsizetype end = qMin(start + BytesPerLine, m_bytes.size());
    QString out = QString::number(start, 16).rightJustified(8, u'0') + u"  "_s;
    QString ascii;
    for (qsizetype i = start; i < start + BytesPerLine; ++i) {
        if (i == start + (BytesPerLine / 2))
            out += u' ';
        if (i < end) {
            const auto b = static_cast<uchar>(m_bytes.at(i));
            out += QString::number(b, 16).rightJustified(2, u'0') + u' ';
            ascii += b >= 0x20 && b < 0x7f ? QChar(b) : u'.';
        } else {
            out += u"   "_s;
        }
    }
    return out + u" |"_s + ascii + u'|';
}

QString BinaryValue::text() const
{
    const QByteArray head = m_bytes.left(MaxTextChars * 4);
    QString t = m_utf8 ? QString::fromUtf8(head) : QString::fromLatin1(head);
    if (t.size() > MaxTextChars)
        t.truncate(MaxTextChars);
    return t;
}

bool BinaryValue::loadFile(const QUrl &file)
{
    QFile f(file.toLocalFile());
    if (!f.open(QIODevice::ReadOnly)) {
        setError(tr("Can't open %1: %2").arg(f.fileName(), f.errorString()));
        return false;
    }
    if (f.size() > MaxFileSize) {
        setError(
            tr("%1 is larger than %2").arg(f.fileName(), QLocale().formattedDataSize(MaxFileSize)));
        return false;
    }
    const QByteArray contents = f.readAll();
    if (f.error() != QFileDevice::NoError) {
        setError(tr("Can't read %1: %2").arg(f.fileName(), f.errorString()));
        return false;
    }
    setBytes(contents);
    return true;
}

bool BinaryValue::saveFile(const QUrl &file)
{
    QSaveFile f(file.toLocalFile());
    if (!f.open(QIODevice::WriteOnly) || f.write(m_bytes) != m_bytes.size() || !f.commit()) {
        setError(tr("Can't write %1: %2").arg(f.fileName(), f.errorString()));
        return false;
    }
    setError({});
    return true;
}

QString BinaryValue::suggestedSuffix() const
{
    if (!m_imageFormat.isEmpty())
        return m_imageFormat == u"jpeg" ? u"jpg"_s : m_imageFormat;
    return m_textLike && !m_bytes.isEmpty() ? u"txt"_s : u"bin"_s;
}

void BinaryValue::setError(const QString &error)
{
    if (m_error == error)
        return;
    m_error = error;
    emit errorChanged();
}

} // namespace owl::app
