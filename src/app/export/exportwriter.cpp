// SPDX-License-Identifier: GPL-3.0-or-later
#include "exportwriter.h"

#include "owl/core/dialect.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QVariantMap>

#include <algorithm>
#include <cmath>

using namespace Qt::StringLiterals;

namespace owl::app {

// --- CSV / TSV ---

CsvWriter::CsvWriter(CsvOptions options)
    : m_options(std::move(options))
{ }

CsvOptions CsvWriter::tsv()
{
    return {.delimiter = u'\t',
            .quote = u'"',
            .header = true,
            .nullText = {},
            .lineEnd = u"\n"_s,
            .quoting = false,
            .escapeControls = true};
}

QString CsvWriter::field(const QString &text) const
{
    if (!m_options.quoting) {
        QString out;
        out.reserve(text.size());
        for (const QChar c : text) {
            if (!m_options.escapeControls) {
                out += c == u'\t' || c == u'\n' || c == u'\r' ? u' ' : c;
                continue;
            }
            switch (c.unicode()) {
            case u'\\':
                out += u"\\\\"_s;
                break;
            case u'\t':
                out += u"\\t"_s;
                break;
            case u'\n':
                out += u"\\n"_s;
                break;
            case u'\r':
                out += u"\\r"_s;
                break;
            default:
                out += c;
            }
        }
        return out;
    }
    if (!text.contains(m_options.delimiter) && !text.contains(m_options.quote)
        && !text.contains(u'\n') && !text.contains(u'\r'))
        return text;
    const QString quote(m_options.quote);
    return quote + QString(text).replace(quote, quote + quote) + quote;
}

QString CsvWriter::begin(const QList<ExportColumn> &columns)
{
    if (!m_options.header)
        return {};
    QStringList names;
    names.reserve(columns.size());
    for (const ExportColumn &c : columns)
        names << field(c.name);
    return names.join(m_options.delimiter) + m_options.lineEnd;
}

QString CsvWriter::row(const QList<Value> &values)
{
    QStringList cells;
    cells.reserve(values.size());
    for (const Value &v : values) {
        noteTruncated(v);
        cells << (v.isNull() ? m_options.nullText : field(plainText(v)));
    }
    return cells.join(m_options.delimiter) + m_options.lineEnd;
}

// --- JSON ---

JsonWriter::JsonWriter(Style style)
    : m_style(style)
{ }

QString JsonWriter::string(const QString &text)
{
    const QByteArray array = QJsonDocument(QJsonArray{text}).toJson(QJsonDocument::Compact);
    return QString::fromUtf8(array.mid(1, array.size() - 2));
}

QString JsonWriter::value(const Value &v)
{
    switch (v.kind()) {
    case ValueKind::Null:
        return u"null"_s;
    case ValueKind::Bool:
    case ValueKind::Int:
    case ValueKind::UInt:
        return plainText(v);
    case ValueKind::Double:
        return std::isfinite(v.toDouble()) ? plainText(v) : string(plainText(v));
    case ValueKind::Json:
        if (!v.isTruncated() && !QJsonDocument::fromJson(v.toText().toUtf8()).isNull())
            return v.toText().trimmed();
        return string(plainText(v));
    default:
        return string(plainText(v));
    }
}

QString JsonWriter::begin(const QList<ExportColumn> &columns)
{
    m_names.clear();
    m_rows = 0;
    for (const ExportColumn &c : columns)
        m_names << string(c.name);
    return m_style == Style::Lines ? QString() : u"["_s;
}

QString JsonWriter::row(const QList<Value> &values)
{
    const bool pretty = m_style == Style::Pretty;
    QStringList fields;
    fields.reserve(values.size());
    for (qsizetype i = 0; i < values.size() && i < m_names.size(); ++i) {
        noteTruncated(values.at(i));
        fields << m_names.at(i) + (pretty ? u": "_s : u":"_s) + value(values.at(i));
    }
    QString object = u'{' + fields.join(pretty ? u", "_s : u","_s) + u'}';
    const qint64 before = m_rows++;
    switch (m_style) {
    case Style::Pretty:
        return (before > 0 ? u",\n  "_s : u"\n  "_s) + object;
    case Style::Compact:
        return (before > 0 ? u","_s : QString()) + object;
    case Style::Lines:
        return object + u'\n';
    }
    return object;
}

QString JsonWriter::end()
{
    switch (m_style) {
    case Style::Pretty:
        return m_rows > 0 ? u"\n]\n"_s : u"]\n"_s;
    case Style::Compact:
        return u"]\n"_s;
    case Style::Lines:
        break;
    }
    return {};
}

// --- SQL INSERT ---

SqlInsertWriter::SqlInsertWriter(const IDialect &dialect, SqlInsertOptions options)
    : m_dialect(dialect)
    , m_options(std::move(options))
{
    m_options.rowsPerStatement = std::clamp(m_options.rowsPerStatement, 1, 1000);
}

QString SqlInsertWriter::begin(const QList<ExportColumn> &columns)
{
    QStringList names;
    names.reserve(columns.size());
    for (const ExportColumn &c : columns)
        names << m_dialect.quoteIdentifier(c.name);
    m_head = u"INSERT INTO "_s + m_options.table + u" ("_s + names.join(u", "_s) + u") VALUES"_s;
    m_pending.clear();
    const QString prologue = m_options.prologue.trimmed();
    return prologue.isEmpty() ? QString() : prologue + u"\n\n"_s;
}

QString SqlInsertWriter::row(const QList<Value> &values)
{
    QStringList literals;
    literals.reserve(values.size());
    for (const Value &v : values) {
        noteTruncated(v);
        literals << m_dialect.quoteLiteral(v);
    }
    m_pending << u'(' + literals.join(u", "_s) + u')';
    return m_pending.size() >= m_options.rowsPerStatement ? flush() : QString();
}

QString SqlInsertWriter::end()
{
    return flush();
}

QString SqlInsertWriter::flush()
{
    if (m_pending.isEmpty())
        return {};
    QString out = m_options.rowsPerStatement == 1
        ? QString(m_head + u' ' + m_pending.first() + u";\n"_s)
        : QString(m_head + u"\n  "_s + m_pending.join(u",\n  "_s) + u";\n"_s);
    m_pending.clear();
    return out;
}

// --- by format ---

namespace {

QChar charOption(const QVariantMap &options, const QString &key, QChar fallback)
{
    const QString text = options.value(key).toString();
    if (text == u"tab" || text == u"\t")
        return u'\t';
    return text.isEmpty() ? fallback : text.front();
}

QString lineEndOption(const QVariantMap &options, const QString &fallback)
{
    const QString text = options.value(u"lineEnd"_s).toString();
    if (text == u"lf")
        return u"\n"_s;
    if (text == u"crlf")
        return u"\r\n"_s;
    return fallback;
}

} // namespace

std::unique_ptr<ExportWriter> makeExportWriter(const QString &format, const QVariantMap &options,
                                               const IDialect *dialect)
{
    if (format == u"csv" || format == u"tsv") {
        CsvOptions o = format == u"tsv" ? CsvWriter::tsv() : CsvOptions{};
        if (format == u"csv") {
            o.delimiter = charOption(options, u"delimiter"_s, o.delimiter);
            o.quote = charOption(options, u"quote"_s, o.quote);
        }
        o.header = options.value(u"header"_s, true).toBool();
        o.nullText = options.value(u"nullText"_s).toString();
        o.lineEnd = lineEndOption(options, o.lineEnd);
        return std::make_unique<CsvWriter>(std::move(o));
    }
    if (format == u"json")
        return std::make_unique<JsonWriter>(options.value(u"pretty"_s, true).toBool()
                                                ? JsonWriter::Style::Pretty
                                                : JsonWriter::Style::Compact);
    if (format == u"jsonl")
        return std::make_unique<JsonWriter>(JsonWriter::Style::Lines);
    if (format == u"sql" && dialect)
        return std::make_unique<SqlInsertWriter>(
            *dialect,
            SqlInsertOptions{.table = options.value(u"table"_s).toString(),
                             .rowsPerStatement = options.value(u"rowsPerStatement"_s, 100).toInt(),
                             .prologue = options.value(u"prologue"_s).toString()});
    return nullptr;
}

} // namespace owl::app
