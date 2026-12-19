// SPDX-License-Identifier: GPL-3.0-or-later
#include "import/csvreader.h"

#include <QBuffer>
#include <QCoreApplication>
#include <QIODevice>
#include <QSet>

#include <algorithm>
#include <array>

using namespace Qt::StringLiterals;

namespace owl::app {

namespace {

constexpr qint64 Chunk = qint64{64} * 1024;
constexpr int DetectRecords = 20;

QStringDecoder decoderFor(const QString &encoding)
{
    if (encoding.compare(u"System"_s, Qt::CaseInsensitive) == 0)
        return QStringDecoder(QStringConverter::System);
    return QStringDecoder(encoding);
}

// The 8-bit encoding for files that aren't UTF-8: Windows-1252 where the converter knows it
// (ICU), else Latin-1 (its subset without the 0x80–0x9F punctuation).
QString legacyEncoding()
{
    return QStringDecoder(u"windows-1252"_s).isValid() ? u"windows-1252"_s : u"ISO-8859-1"_s;
}

bool isNumber(const QString &text)
{
    bool ok = false;
    text.trimmed().toDouble(&ok);
    return ok;
}

} // namespace

CsvReader::CsvReader(QIODevice *device, const CsvFormat &format)
    : m_device(device)
    , m_format(format)
    , m_decoder(decoderFor(format.encoding))
{ }

bool CsvReader::fill()
{
    if (!m_device || !m_device->isOpen())
        return false;
    if (m_pos > 0) {
        m_buffer.remove(0, m_pos);
        m_pos = 0;
    }
    while (true) {
        const QByteArray bytes = m_device->read(Chunk);
        if (bytes.isEmpty())
            return false;
        m_bytesRead += bytes.size();
        const QString text = m_decoder.decode(bytes);
        if (!text.isEmpty()) {
            m_buffer += text;
            return true;
        }
        // A chunk ending inside a multi-byte character decodes to nothing yet: read on.
    }
}

bool CsvReader::skipLine()
{
    while (true) {
        if (m_pos >= m_buffer.size() && !fill())
            return false;
        const QChar c = m_buffer.at(m_pos++);
        if (c == u'\n' || c == u'\r') {
            if (c == u'\r' && (m_pos < m_buffer.size() || fill()) && m_buffer.at(m_pos) == u'\n')
                ++m_pos;
            ++m_line;
            return true;
        }
    }
}

bool CsvReader::next(QStringList &fields)
{
    fields.clear();
    if (!m_error.isEmpty() || !isValid())
        return false;
    if (!m_skipped) {
        m_skipped = true;
        for (int i = 0; i < m_format.skipLines; ++i) {
            if (!skipLine())
                return false;
        }
    }
    if (m_pos >= m_buffer.size() && !fill())
        return false;

    m_recordLine = m_line;
    const QChar quote = m_format.quote;
    const QChar delimiter = m_format.delimiter;
    QString field;
    bool inQuotes = false;
    bool wasQuoted = false;
    const auto peek = [this](QChar &c) {
        if (m_pos >= m_buffer.size() && !fill())
            return false;
        c = m_buffer.at(m_pos);
        return true;
    };
    while (true) {
        if (m_pos >= m_buffer.size() && !fill()) {
            if (inQuotes) {
                m_error = QCoreApplication::translate("CsvReader",
                                                      "Line %1: a quoted field isn't closed.")
                              .arg(m_recordLine);
                return false;
            }
            fields << field; // the last record, without a line break
            return true;
        }
        const QChar c = m_buffer.at(m_pos++);
        if (inQuotes) {
            if (c == quote) {
                QChar after;
                if (peek(after) && after == quote) {
                    field += quote;
                    ++m_pos;
                } else {
                    inQuotes = false;
                }
            } else {
                field += c; // line breaks inside quotes are the field's
                if (c == u'\n')
                    ++m_line;
                else if (c == u'\r') {
                    QChar after;
                    if (!peek(after) || after != u'\n')
                        ++m_line;
                }
            }
            continue;
        }
        if (c == quote && field.isEmpty() && !wasQuoted && quote != QChar()) {
            inQuotes = true;
            wasQuoted = true;
        } else if (c == delimiter) {
            fields << field;
            field.clear();
            wasQuoted = false;
        } else if (c == u'\n' || c == u'\r') {
            QChar after;
            if (c == u'\r' && peek(after) && after == u'\n')
                ++m_pos;
            ++m_line;
            fields << field;
            return true;
        } else {
            field += c;
        }
    }
}

CsvFormat CsvReader::detect(const QByteArray &sample)
{
    CsvFormat format;
    if (const std::optional<QStringConverter::Encoding> bom
        = QStringConverter::encodingForData(sample)) {
        format.encoding = QString::fromLatin1(QStringConverter::nameForEncoding(*bom));
    } else {
        QStringDecoder utf8(QStringConverter::Utf8);
        const QString decoded = utf8.decode(sample); // decode() is lazy: convert it
        Q_UNUSED(decoded);
        format.encoding = utf8.hasError() ? legacyEncoding() : u"UTF-8"_s;
    }

    // The records of the sample with a delimiter; the last one is dropped when the sample was
    // cut short (it may be cut too).
    const bool cut = sample.size() >= Chunk;
    const auto records = [&](QChar delimiter) {
        QByteArray copy = sample;
        QBuffer buffer(&copy);
        buffer.open(QIODevice::ReadOnly);
        CsvFormat f = format;
        f.delimiter = delimiter;
        CsvReader reader(&buffer, f);
        QList<QStringList> out;
        QStringList fields;
        while (out.size() < DetectRecords + 1 && reader.next(fields)) {
            if (fields.size() == 1 && fields.first().isEmpty())
                continue; // an empty line
            out << fields;
        }
        if (cut && out.size() <= DetectRecords && !out.isEmpty())
            out.removeLast();
        return out.mid(0, DetectRecords);
    };

    // The delimiter splitting every record into the same number of fields, the most of them;
    // else the one with the most fields on the first record.
    constexpr std::array<QChar, 4> candidates{u',', u';', u'\t', u'|'};
    qsizetype best = 1;
    bool bestConsistent = false;
    QList<QStringList> bestRecords = records(u',');
    for (const QChar delimiter : candidates) {
        const QList<QStringList> found = records(delimiter);
        if (found.isEmpty())
            continue;
        const qsizetype count = found.first().size();
        const bool consistent = std::ranges::all_of(
            found, [count](const QStringList &r) { return r.size() == count; });
        if (count <= 1)
            continue;
        if ((consistent && !bestConsistent) || (consistent == bestConsistent && count > best)) {
            best = count;
            bestConsistent = consistent;
            format.delimiter = delimiter;
            bestRecords = found;
        }
    }

    // A header: distinct, non-empty names, none of them a number.
    if (!bestRecords.isEmpty()) {
        const QStringList &first = bestRecords.first();
        QSet<QString> names;
        bool header = true;
        for (const QString &name : first) {
            const QString n = name.trimmed();
            if (n.isEmpty() || isNumber(n) || names.contains(n)) {
                header = false;
                break;
            }
            names.insert(n);
        }
        format.header = header;
    }
    return format;
}

QStringList CsvReader::encodings()
{
    QStringList out = QStringConverter::availableCodecs();
    out.removeAll(u"UTF-8"_s);
    std::ranges::sort(out, [](const QString &a, const QString &b) {
        return a.compare(b, Qt::CaseInsensitive) < 0;
    });
    out.prepend(u"UTF-8"_s);
    return out;
}

} // namespace owl::app
