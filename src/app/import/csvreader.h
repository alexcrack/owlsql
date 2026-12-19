// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QChar>
#include <QString>
#include <QStringDecoder>
#include <QStringList>

class QIODevice;

namespace owl::app {

// How a CSV file is read (specs/export-import.md §4): detected by CsvReader::detect(), changed
// in the Import dialog.
struct CsvFormat
{
    QChar delimiter = u',';
    QChar quote = u'"';
    // A name QStringDecoder knows, or "System" (the system's 8-bit encoding).
    QString encoding = QStringLiteral("UTF-8");
    bool header = true; // the first record names the columns
    int skipLines = 0; // lines skipped before the first record (a title, comments)
};

// Reads CSV records from a device (RFC 4180): fields separated by the delimiter, quoted fields
// with the quote doubled inside and line breaks kept, records ending at CRLF, LF or CR. Text is
// decoded in a stream (64 KB at a time), so memory stays at one record and one chunk. A byte
// order mark is skipped. A stray quote inside an unquoted field is kept as text.
class CsvReader
{
public:
    CsvReader(QIODevice *device, const CsvFormat &format);
    CsvReader(const CsvReader &) = delete;
    CsvReader &operator=(const CsvReader &) = delete;

    // The encoding was understood.
    bool isValid() const { return m_decoder.isValid(); }
    // The next record into `fields`; false at the end of the data or on an error (error()).
    // An empty line is a record of one empty field.
    bool next(QStringList &fields);
    // The line the last record started on, from 1 (skipped lines counted).
    qint64 line() const { return m_recordLine; }
    QString error() const { return m_error; }
    qint64 bytesRead() const { return m_bytesRead; }

    // The format of the data `sample` starts (the file's first 64 KB): the encoding (a BOM, else
    // UTF-8 when it decodes as UTF-8, else Windows-1252 / Latin-1), the delimiter (`,` `;` tab
    // `|`: the one giving the most fields, the same number on each of the first lines) and
    // whether the first record is a header (distinct, non-empty names, none a number). The quote
    // stays `"`.
    static CsvFormat detect(const QByteArray &sample);
    // Encoding names for the dialog, UTF-8 first.
    static QStringList encodings();

private:
    bool fill(); // decodes more of the device into m_buffer; false at its end
    bool skipLine();

    QIODevice *m_device = nullptr;
    CsvFormat m_format;
    QStringDecoder m_decoder;
    QString m_buffer;
    qsizetype m_pos = 0;
    qint64 m_line = 1; // the line m_pos is on
    qint64 m_recordLine = 0;
    qint64 m_bytesRead = 0;
    bool m_skipped = false;
    QString m_error;
};

} // namespace owl::app
