// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "owl/core/value.h"

#include <QList>
#include <QString>
#include <QVariantMap>

#include <memory>

namespace owl {
class IDialect;
} // namespace owl

namespace owl::app {

// A column as the export writes it: its name, and its kind for how values are shown.
struct ExportColumn
{
    QString name;
    ValueKind kind = ValueKind::Unknown;
};

// Turns rows into one export format's text (specs/export-import.md §2, decision 246): begin()
// once with the columns, row() per row in their order, end() once. Each returns the text to
// append, so a file is written as rows arrive. Copy As (decision 184) formats the selection with
// the same writers, so the clipboard and files agree.
class ExportWriter
{
public:
    virtual ~ExportWriter() = default;
    ExportWriter() = default;
    ExportWriter(const ExportWriter &) = delete;
    ExportWriter &operator=(const ExportWriter &) = delete;
    ExportWriter(ExportWriter &&) = delete;
    ExportWriter &operator=(ExportWriter &&) = delete;

    virtual QString begin(const QList<ExportColumn> &columns) = 0;
    virtual QString row(const QList<Value> &values) = 0;
    virtual QString end() = 0;

    // Values cut short for display that were written as they were (Copy As notes them).
    int truncatedValues() const { return m_truncated; }

protected:
    void noteTruncated(const Value &value)
    {
        if (value.isTruncated())
            ++m_truncated;
    }

private:
    int m_truncated = 0;
};

// CSV (RFC 4180) and TSV.
struct CsvOptions
{
    QChar delimiter = u',';
    QChar quote = u'"';
    bool header = true;
    QString nullText; // NULL is written as this
    QString lineEnd = QStringLiteral("\r\n");
    // TSV: no quoting; with escapeControls, tabs, line breaks and backslashes in values are
    // written as the escapes \t, \n, \r and a doubled backslash; without, controls as spaces
    // (Copy As).
    bool quoting = true;
    bool escapeControls = true;
};

class CsvWriter final : public ExportWriter
{
public:
    explicit CsvWriter(CsvOptions options = {});
    static CsvOptions tsv(); // a tab delimiter, LF, no quoting, controls escaped

    QString begin(const QList<ExportColumn> &columns) override;
    QString row(const QList<Value> &values) override;
    QString end() override { return {}; }

private:
    QString field(const QString &text) const;

    CsvOptions m_options;
};

// JSON: an array of objects, indented (one object per line) or compact; JSON Lines: one
// object per line. Integers, floats and booleans unquoted, decimals as strings (their digits
// kept), JSON values as JSON, NULL as null.
class JsonWriter final : public ExportWriter
{
public:
    enum class Style : quint8 { Pretty, Compact, Lines };

    explicit JsonWriter(Style style = Style::Pretty);

    QString begin(const QList<ExportColumn> &columns) override;
    QString row(const QList<Value> &values) override;
    QString end() override;

    static QString string(const QString &text); // a JSON string literal
    static QString value(const Value &value);

private:
    Style m_style;
    QStringList m_names; // JSON string literals
    qint64 m_rows = 0;
};

// SQL INSERT statements in a dialect: `rowsPerStatement` rows per statement (1: one INSERT per
// row, as Copy As), each ended with `;` and a line break.
struct SqlInsertOptions
{
    QString table; // as written in the statement: quoted and qualified
    int rowsPerStatement = 100; // 1–1000
    QString prologue; // written first (a CREATE TABLE), followed by a blank line
};

class SqlInsertWriter final : public ExportWriter
{
public:
    SqlInsertWriter(const IDialect &dialect, SqlInsertOptions options);

    QString begin(const QList<ExportColumn> &columns) override;
    QString row(const QList<Value> &values) override;
    QString end() override;

private:
    QString flush();

    const IDialect &m_dialect;
    SqlInsertOptions m_options;
    QString m_head; // INSERT INTO t (cols) VALUES
    QStringList m_pending; // rows of the statement being built
};

// A writer for an export format and its options (specs §2): "csv", "tsv", "json", "jsonl",
// "sql"; options as the Export dialog keeps them. Null for an unknown format, or "sql" without
// a dialect.
std::unique_ptr<ExportWriter> makeExportWriter(const QString &format, const QVariantMap &options,
                                               const IDialect *dialect);

} // namespace owl::app
