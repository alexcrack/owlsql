// SPDX-License-Identifier: GPL-3.0-or-later
#include "resultmodel.h"

#include "owl/core/dialect.h"

#include <QClipboard>
#include <QDateTime>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QLocale>
#include <QRegularExpression>
#include <QSet>
#include <QTimeZone>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>
#include <ranges>

using namespace Qt::StringLiterals;

namespace owl::app {

namespace {

QString category(ValueKind kind)
{
    switch (kind) {
    case ValueKind::Int:
    case ValueKind::UInt:
    case ValueKind::Double:
    case ValueKind::Decimal:
        return QStringLiteral("number");
    case ValueKind::Bool:
        return QStringLiteral("boolean");
    case ValueKind::Date:
    case ValueKind::Time:
    case ValueKind::TimeTz:
    case ValueKind::Timestamp:
    case ValueKind::TimestampTz:
    case ValueKind::Interval:
        return QStringLiteral("date");
    case ValueKind::Json:
    case ValueKind::Array:
        return QStringLiteral("json");
    case ValueKind::Bytes:
        return QStringLiteral("binary");
    default:
        return QStringLiteral("text");
    }
}

bool isNumber(ValueKind kind)
{
    return kind == ValueKind::Int || kind == ValueKind::UInt || kind == ValueKind::Double
        || kind == ValueKind::Decimal;
}

double numberOf(const Value &v)
{
    switch (v.kind()) {
    case ValueKind::Int:
        return static_cast<double>(v.toInt());
    case ValueKind::UInt:
        return static_cast<double>(v.toUInt());
    case ValueKind::Double:
        return v.toDouble();
    default:
        return v.toText().toDouble();
    }
}

} // namespace

ResultModel::ResultModel(QObject *parent)
    : QAbstractTableModel(parent)
{ }

int ResultModel::rowCount(const QModelIndex &parent) const
{
    if (parent.isValid() || m_columns.isEmpty())
        return 0;
    return static_cast<int>(m_cells.size() / m_columns.size());
}

int ResultModel::columnCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : static_cast<int>(m_view.size());
}

QString ResultModel::categoryOf(ValueKind kind)
{
    return category(kind);
}

QString ResultModel::familyOf(const ColumnInfo &column)
{
    // The native type first: spatial, network and UUID types come as text, bytes or "unknown".
    // "public.geometry(Point,4326)" -> "geometry".
    QString type = column.nativeType.toLower();
    type = type.left(type.indexOf(u'(')).trimmed();
    type = type.mid(type.lastIndexOf(u'.') + 1);
    if (type.startsWith(u'_'))
        type = type.mid(1); // PostgreSQL array type names are json-family anyway
    static const QSet<QString> spatial{
        u"geometry"_s,       u"geography"_s,
        u"point"_s,          u"line"_s,
        u"lseg"_s,           u"box"_s,
        u"path"_s,           u"polygon"_s,
        u"circle"_s,         u"linestring"_s,
        u"multipoint"_s,     u"multilinestring"_s,
        u"multipolygon"_s,   u"geometrycollection"_s,
        u"geomcollection"_s, u"box2d"_s,
        u"box3d"_s,
    };
    static const QSet<QString> network{u"inet"_s,     u"cidr"_s,  u"macaddr"_s,
                                       u"macaddr8"_s, u"inet4"_s, u"inet6"_s};
    if (column.kind != ValueKind::Array && column.kind != ValueKind::Json) {
        if (spatial.contains(type))
            return u"spatial"_s;
        if (network.contains(type))
            return u"network"_s;
        if (type == u"uuid")
            return u"uuid"_s;
    }
    switch (column.kind) {
    case ValueKind::Int:
    case ValueKind::UInt:
        return u"integer"_s;
    case ValueKind::Double:
    case ValueKind::Decimal:
        return u"real"_s;
    case ValueKind::Text:
        return u"text"_s;
    case ValueKind::Bytes:
        return u"binary"_s;
    case ValueKind::Date:
    case ValueKind::Time:
    case ValueKind::TimeTz:
    case ValueKind::Timestamp:
    case ValueKind::TimestampTz:
    case ValueKind::Interval:
        return u"datetime"_s;
    case ValueKind::Bool:
        return u"boolean"_s;
    case ValueKind::Json:
    case ValueKind::Array:
        return u"json"_s;
    case ValueKind::Uuid:
        return u"uuid"_s;
    default:
        return u"other"_s;
    }
}

const ColumnInfo &ResultModel::columnInfo(int column) const
{
    return m_columns.at(source(column));
}

const Value &ResultModel::value(int row, int column) const
{
    return sourceValue(row, source(column));
}

const Value &ResultModel::originalValue(int row, int src) const
{
    return m_cells.at((static_cast<qsizetype>(row) * m_columns.size()) + src);
}

const Value &ResultModel::sourceValue(int row, int src) const
{
    if (const auto it = m_edits.constFind(row); it != m_edits.cend()) {
        if (const auto v = it->values.constFind(src); v != it->values.cend())
            return *v;
    }
    return originalValue(row, src);
}

QString ResultModel::columnName(int column) const
{
    const int src = source(column);
    return src >= 0 ? m_columns.at(src).name : QString();
}

void ResultModel::copyColumnName(int column) const
{
    if (QClipboard *clipboard = QGuiApplication::clipboard(); clipboard && source(column) >= 0)
        clipboard->setText(columnName(column));
}

int ResultModel::columnOf(const QString &name) const
{
    for (int c = 0; c < m_view.size(); ++c) {
        if (m_columns.at(m_view.at(c)).name == name)
            return c;
    }
    return -1;
}

QVariant ResultModel::data(const QModelIndex &index, int role) const
{
    if (!checkIndex(index, CheckIndexOption::IndexIsValid))
        return {};
    const Value &v = value(index.row(), index.column());
    const int src = source(index.column());
    const auto edit = m_edits.constFind(index.row());
    const bool isDefault = isDefaultCell(index.row(), src);
    switch (role) {
    case Qt::DisplayRole:
        return isDefault ? u"DEFAULT"_s : displayText(v);
    case Qt::EditRole:
        return editText(index.row(), index.column());
    case EditStateRole:
        if (edit == m_edits.cend())
            return QString();
        if (edit->deleted)
            return u"deleted"_s;
        if (edit->inserted)
            return u"inserted"_s;
        return edit->values.contains(src) ? u"edited"_s : QString();
    case IsDefaultRole:
        return isDefault;
    case EditableRole:
        return sourceEditable(index.row(), src);
    case RowErrorRole:
        return m_rowErrors.value(index.row());
    case Qt::ToolTipRole:
        return v.isNull() ? QString() : plainText(v).left(500);
    case IsNullRole:
        return v.isNull() && !isDefault;
    case IsTruncatedRole:
        return v.isTruncated();
    case CategoryRole:
        return categoryOf(columnInfo(index.column()).kind);
    case AlignRightRole:
        return isNumber(columnInfo(index.column()).kind);
    case FamilyRole: {
        const QString &family = m_families.at(source(index.column()));
        // No declared type (SQLite expressions): each value's own kind.
        if (family == u"other" && columnInfo(index.column()).kind == ValueKind::Unknown
            && !v.isNull() && v.kind() != ValueKind::Unknown) {
            ColumnInfo c;
            c.kind = v.kind();
            return familyOf(c);
        }
        return family;
    }
    default:
        return {};
    }
}

QVariant ResultModel::headerData(int section, Qt::Orientation orientation, int role) const
{
    if (orientation == Qt::Vertical) {
        const auto edit = m_edits.constFind(section);
        switch (role) {
        case Qt::DisplayRole:
            return section >= baseRows() ? u"+"_s : QString::number(m_firstRowNumber + section);
        case EditStateRole:
            if (edit == m_edits.cend())
                return QString();
            return edit->deleted ? u"deleted"_s : edit->inserted ? u"inserted"_s : u"edited"_s;
        case RowErrorRole:
            return m_rowErrors.value(section);
        default:
            return {};
        }
    }
    if (section < 0 || section >= m_view.size())
        return {};
    const ColumnInfo &c = columnInfo(section);
    switch (role) {
    case Qt::DisplayRole:
        return c.name;
    case TypeRole:
        return c.nativeType.isEmpty() ? kindName(c.kind) : c.nativeType;
    case PrimaryKeyRole:
        return m_primaryKey.value(source(section));
    case LockReasonRole:
        return isEditable() ? m_lockReasons.value(source(section)) : QString();
    case Qt::ToolTipRole:
        return QString(c.name + u' ' + (c.nativeType.isEmpty() ? kindName(c.kind) : c.nativeType));
    default:
        return {};
    }
}

QHash<int, QByteArray> ResultModel::roleNames() const
{
    return {{Qt::DisplayRole, "display"},
            {Qt::ToolTipRole, "toolTip"},
            {IsNullRole, "isNull"},
            {IsTruncatedRole, "isTruncated"},
            {CategoryRole, "category"},
            {AlignRightRole, "alignRight"},
            {FamilyRole, "family"},
            {TypeRole, "typeName"},
            {PrimaryKeyRole, "isPrimaryKey"},
            {EditStateRole, "editState"},
            {IsDefaultRole, "isDefault"},
            {EditableRole, "editable"},
            {RowErrorRole, "rowError"},
            {LockReasonRole, "lockReason"},
            {Qt::EditRole, "edit"}};
}

void ResultModel::reset(const QList<ColumnInfo> &columns, const QStringList &primaryKey,
                        qint64 firstRowNumber)
{
    beginResetModel();
    m_columns = columns;
    m_families.clear();
    for (const ColumnInfo &c : columns)
        m_families << familyOf(c);
    m_primaryKey.clear();
    for (const ColumnInfo &c : columns)
        m_primaryKey << (c.isPrimaryKey || primaryKey.contains(c.name));
    m_cells.clear();
    m_firstRowNumber = firstRowNumber;
    const bool wasEditable = isEditable();
    const bool hadChanges = !m_edits.isEmpty() || !m_undo.isEmpty() || !m_redo.isEmpty();
    m_tables.clear();
    m_wholeTable = false;
    m_lockReasons.clear();
    m_editColumns.clear();
    m_edits.clear();
    m_inserted = 0;
    m_undo.clear();
    m_redo.clear();
    m_rowErrors.clear();
    applyColumnState();
    endResetModel();
    emit layoutReset();
    emit rowsChanged();
    if (wasEditable)
        emit editingChanged();
    if (hadChanges)
        emit changesChanged();
}

void ResultModel::append(const RowBatch &batch)
{
    if (m_columns.isEmpty() || batch.columnCount != m_columns.size() || batch.rowCount() == 0
        || m_inserted > 0) // rows come in before editing starts
        return;
    const int first = rowCount();
    beginInsertRows({}, first, first + static_cast<int>(batch.rowCount()) - 1);
    m_cells.append(batch.cells);
    endInsertRows();
    emit rowsChanged();
}

void ResultModel::truncateRows(int rows)
{
    const int count = rowCount();
    if (m_inserted > 0)
        return;
    if (rows < 0 || rows >= count)
        return;
    beginRemoveRows({}, rows, count - 1);
    m_cells.resize(static_cast<qsizetype>(rows) * m_columns.size());
    endRemoveRows();
    emit rowsChanged();
}

void ResultModel::setColumnOrigins(const QList<ColumnInfo> &columns)
{
    if (columns.size() != m_columns.size())
        return;
    for (qsizetype i = 0; i < columns.size(); ++i) {
        ColumnInfo &c = m_columns[i];
        c.schema = columns.at(i).schema;
        c.table = columns.at(i).table;
        c.tableColumn = columns.at(i).tableColumn;
    }
}

void ResultModel::clear()
{
    reset({});
}

// --- Editing (specs/data-grid.md §5) ---

void ResultModel::setEditing(const QList<int> &keyColumns, const QHash<int, EditColumn> &columns)
{
    QList<EditTable> tables;
    if (!keyColumns.isEmpty())
        tables << EditTable{.path = {}, .key = keyColumns, .columns = {}};
    setTables(tables, columns, {}, !tables.isEmpty());
}

void ResultModel::setEditTables(const QList<EditTable> &tables,
                                const QHash<int, EditColumn> &columns,
                                const QHash<int, QString> &lockReasons)
{
    setTables(tables, columns, lockReasons, false);
}

void ResultModel::setTables(const QList<EditTable> &tables, const QHash<int, EditColumn> &columns,
                            const QHash<int, QString> &lockReasons, bool wholeTable)
{
    m_tables = tables;
    m_wholeTable = wholeTable;
    m_editColumns = columns;
    m_lockReasons = lockReasons;
    if (rowCount() > 0 && columnCount() > 0)
        emit dataChanged(index(0, 0), index(rowCount() - 1, columnCount() - 1), {EditableRole});
    if (columnCount() > 0)
        emit headerDataChanged(Qt::Horizontal, 0, columnCount() - 1);
    emit editingChanged();
}

int ResultModel::tableOf(int src) const
{
    if (m_wholeTable)
        return 0;
    for (int t = 0; t < m_tables.size(); ++t) {
        if (m_tables.at(t).columns.contains(src))
            return t;
    }
    return -1;
}

QString ResultModel::tableColumnName(int src) const
{
    if (const int t = tableOf(src); t >= 0 && !m_wholeTable)
        return m_tables.at(t).columns.value(src);
    const ColumnInfo &c = m_columns.at(src);
    return c.tableColumn.isEmpty() ? c.name : c.tableColumn;
}

bool ResultModel::sourceEditable(int row, int src) const
{
    if (!isEditable() || src < 0 || row < 0 || row >= rowCount()
        || m_editColumns.value(src).readOnly || tableOf(src) < 0)
        return false;
    const auto edit = m_edits.constFind(row);
    if (edit != m_edits.cend() && edit->deleted)
        return false;
    const bool inserted = edit != m_edits.cend() && edit->inserted;
    // A value cut short for display would be saved cut short.
    return inserted || !originalValue(row, src).isTruncated();
}

bool ResultModel::isDefaultCell(int row, int src) const
{
    const auto edit = m_edits.constFind(row);
    return edit != m_edits.cend() && edit->inserted && !edit->values.contains(src);
}

bool ResultModel::isCellEditable(int row, int column) const
{
    return sourceEditable(row, source(column));
}

bool ResultModel::sourceNullable(int src) const
{
    return src >= 0 && src < m_columns.size() && m_columns.at(src).nullable
        && !m_editColumns.value(src).notNull;
}

bool ResultModel::sameValue(const Value &staged, const Value &original)
{
    if (staged == original && staged.kind() == original.kind())
        return true;
    // Typed text of a date, time, UUID… that prints the same as the loaded value.
    return !staged.isNull() && !original.isNull() && staged.kind() == ValueKind::Text
        && original.kind() != ValueKind::Text && original.kind() != ValueKind::Bytes
        && plainText(original) == staged.toText();
}

namespace {

// "0x48656c6c6f" or PostgreSQL's "\x48656c6c6f" (any case; "0x" alone is empty) as bytes.
std::optional<QByteArray> hexBytes(QStringView text)
{
    if (!text.startsWith(u"0x", Qt::CaseInsensitive) && !text.startsWith(u"\\x"))
        return std::nullopt;
    const QStringView digits = text.mid(2);
    if (digits.size() % 2 != 0)
        return std::nullopt;
    const auto isHex = [](QChar c) {
        return (c >= u'0' && c <= u'9') || (c >= u'a' && c <= u'f') || (c >= u'A' && c <= u'F');
    };
    if (!std::ranges::all_of(digits, isHex))
        return std::nullopt;
    return QByteArray::fromHex(digits.toLatin1());
}

// The kind cell editors go by: SQLite gives DATE / DATETIME / TIME columns NUMERIC affinity, so
// their declared type says what they hold.
ValueKind editKind(const ColumnInfo &c)
{
    if (c.kind != ValueKind::Decimal && c.kind != ValueKind::Unknown && c.kind != ValueKind::Text)
        return c.kind;
    const QString t = c.nativeType.trimmed().toUpper();
    if (t == u"DATE")
        return ValueKind::Date;
    if (t.startsWith(u"DATETIME") || t.startsWith(u"TIMESTAMP"))
        return t.contains(u"WITH TIME ZONE") || t.contains(u"TZ") ? ValueKind::TimestampTz
                                                                  : ValueKind::Timestamp;
    if (t == u"TIME")
        return ValueKind::Time;
    return c.kind;
}

bool isBoolColumn(const ColumnInfo &c)
{
    // MySQL has no boolean: BOOL is TINYINT(1).
    return c.kind == ValueKind::Bool
        || (c.kind == ValueKind::Int
            && c.nativeType.startsWith(u"tinyint(1)", Qt::CaseInsensitive));
}

const QRegularExpression &pattern(int which)
{
    static const std::array patterns = {
        // 0 date: 2026-12-03 (also 0000-00-00)
        QRegularExpression(uR"(^(\d{4,})-(\d{2})-(\d{2})$)"_s),
        // 1 time: 16:38[:12[.123456]], MySQL TIME up to ±838 hours, optional zone
        QRegularExpression(uR"(^-?(\d{1,3}):([0-5]\d)(:([0-5]\d)(\.\d{1,9})?)?$)"_s),
        // 2 zone: Z, +03, +0300, +03:00
        QRegularExpression(uR"(^(Z|[+-]\d{2}(:?\d{2})?)$)"_s,
                           QRegularExpression::CaseInsensitiveOption),
        // 3 UUID
        QRegularExpression(
            uR"(^\{?[0-9a-f]{8}-?[0-9a-f]{4}-?[0-9a-f]{4}-?[0-9a-f]{4}-?[0-9a-f]{12}\}?$)"_s,
            QRegularExpression::CaseInsensitiveOption),
        // 4 number
        QRegularExpression(uR"(^[+-]?(\d+\.?\d*|\.\d+)([eE][+-]?\d+)?$)"_s),
    };
    return patterns.at(static_cast<std::size_t>(which));
}

bool validDate(const QString &text)
{
    const QRegularExpressionMatch m = pattern(0).match(text);
    if (!m.hasMatch())
        return false;
    if (text == u"0000-00-00")
        return true; // MySQL zero date
    return QDate(m.captured(1).toInt(), m.captured(2).toInt(), m.captured(3).toInt()).isValid();
}

// "16:38:12.5+03:00" → time and zone parts.
bool validTime(const QString &text, bool zone)
{
    qsizetype split = -1;
    for (qsizetype i = 1; i < text.size(); ++i) {
        const QChar c = text.at(i);
        if (c == u'+' || c == u'-' || c == u'Z' || c == u'z') {
            split = i;
            break;
        }
    }
    const QString time = split < 0 ? text : text.left(split).trimmed();
    const QString tz = split < 0 ? QString() : text.mid(split).trimmed();
    const QRegularExpressionMatch m = pattern(1).match(time);
    if (!m.hasMatch())
        return false;
    if (!tz.isEmpty() && (!zone || !pattern(2).match(tz).hasMatch()))
        return false;
    return true;
}

bool isInfinity(const QString &text)
{
    return text.compare(u"infinity", Qt::CaseInsensitive) == 0
        || text.compare(u"-infinity", Qt::CaseInsensitive) == 0;
}

} // namespace

QVariantMap ResultModel::editorFor(int column) const
{
    const int src = source(column);
    if (src < 0)
        return {};
    const ColumnInfo &c = m_columns.at(src);
    const EditColumn e = m_editColumns.value(src);
    const ValueKind kind = editKind(c);
    QString type = u"text"_s;
    if (!e.choices.isEmpty())
        type = e.multiple ? u"set"_s : u"enum"_s;
    else if (isBoolColumn(c))
        type = u"bool"_s;
    else if (e.lookup)
        type = u"fk"_s;
    else if (kind == ValueKind::Bytes)
        type = u"binary"_s;
    else if (kind == ValueKind::Date)
        type = u"date"_s;
    else if (kind == ValueKind::Time || kind == ValueKind::TimeTz)
        type = u"time"_s;
    else if (kind == ValueKind::Timestamp || kind == ValueKind::TimestampTz)
        type = u"datetime"_s;
    return {{u"type"_s, type},
            {u"values"_s, e.choices},
            {u"nullable"_s, sourceNullable(src)},
            {u"timeZone"_s, kind == ValueKind::TimeTz || kind == ValueKind::TimestampTz}};
}

QString ResultModel::inputError(int column, const QString &text) const
{
    return sourceInputError(source(column), text);
}

QString ResultModel::sourceInputError(int src, const QString &text) const
{
    if (src < 0 || src >= m_columns.size())
        return {};
    const ColumnInfo &c = m_columns.at(src);
    const EditColumn e = m_editColumns.value(src);
    const QString t = text.trimmed();
    if (!e.choices.isEmpty()) {
        const QStringList shown = e.choices.mid(0, 8);
        const QString list = shown.join(u", "_s) + (e.choices.size() > 8 ? u", …"_s : QString());
        if (!e.multiple)
            return e.choices.contains(text) ? QString() : tr("Choose one of: %1").arg(list);
        if (text.isEmpty())
            return {}; // the empty set
        for (const QString &part : text.split(u',')) {
            if (!e.choices.contains(part))
                return tr("“%1” is not one of: %2").arg(part, list);
        }
        return {};
    }
    if (isBoolColumn(c)) {
        ColumnInfo b;
        b.kind = ValueKind::Bool;
        return parseInput(b, t).kind() == ValueKind::Bool ? QString()
                                                          : tr("Not a boolean: use true or false");
    }
    bool ok = false;
    switch (editKind(c)) {
    case ValueKind::Int:
        t.toLongLong(&ok);
        if (!ok)
            return pattern(4).match(t).hasMatch() && !t.contains(u'.')
                    && !t.contains(u'e', Qt::CaseInsensitive)
                ? tr("Out of range for a 64-bit integer")
                : tr("Not a whole number");
        return {};
    case ValueKind::UInt:
        t.toULongLong(&ok);
        return ok && !t.startsWith(u'-') ? QString() : tr("Not a whole number ≥ 0");
    case ValueKind::Double:
        if (t.compare(u"nan", Qt::CaseInsensitive) == 0 || isInfinity(t))
            return {}; // PostgreSQL floats take them
        [[fallthrough]];
    case ValueKind::Decimal:
        return pattern(4).match(t).hasMatch() ? QString() : tr("Not a number");
    case ValueKind::Date:
        return validDate(t) || isInfinity(t) ? QString() : tr("Not a valid date (YYYY-MM-DD)");
    case ValueKind::Time:
    case ValueKind::TimeTz:
        return validTime(t, editKind(c) == ValueKind::TimeTz) ? QString()
                                                              : tr("Not a valid time (HH:MM:SS)");
    case ValueKind::Timestamp:
    case ValueKind::TimestampTz: {
        if (isInfinity(t))
            return {};
        const qsizetype sep = t.indexOf(QRegularExpression(u"[ T]"_s));
        const QString date = sep < 0 ? t : t.left(sep);
        const QString time = sep < 0 ? QString() : t.mid(sep + 1).trimmed();
        if (validDate(date) && (time.isEmpty() || validTime(time, true)))
            return {};
        return tr("Not a valid date and time (YYYY-MM-DD HH:MM:SS)");
    }
    case ValueKind::Uuid:
        return pattern(3).match(t).hasMatch() ? QString() : tr("Not a UUID");
    case ValueKind::Bytes:
        return hexBytes(t) ? QString() : tr("Not binary: use 0x and hex digits, or load a file");
    case ValueKind::Json: {
        // Wrapped, so scalars ("a", 1, null) are accepted like the server does.
        QJsonParseError error{};
        QJsonDocument::fromJson((u"["_s + text + u"]"_s).toUtf8(), &error);
        if (t.isEmpty())
            return tr("Not JSON: empty");
        return error.error == QJsonParseError::NoError
            ? QString()
            : tr("Not JSON: %1").arg(error.errorString());
    }
    default:
        return {};
    }
}

QString ResultModel::nowText(int column) const
{
    const int src = source(column);
    if (src < 0)
        return {};
    const QDateTime now = QDateTime::currentDateTime();
    const QString zone = now.timeZone().displayName(now, QTimeZone::OffsetName); // UTC+03:00
    const QString offset = zone.startsWith(u"UTC"_s) ? zone.mid(3) : QString();
    switch (editKind(m_columns.at(src))) {
    case ValueKind::Date:
        return now.date().toString(Qt::ISODate);
    case ValueKind::Time:
        return now.time().toString(u"HH:mm:ss"_s);
    case ValueKind::TimeTz:
        return now.time().toString(u"HH:mm:ss"_s) + (offset.isEmpty() ? u"+00:00"_s : offset);
    case ValueKind::TimestampTz:
        return now.toString(u"yyyy-MM-dd HH:mm:ss"_s) + (offset.isEmpty() ? u"+00:00"_s : offset);
    default:
        return now.toString(u"yyyy-MM-dd HH:mm:ss"_s);
    }
}

QVariantMap ResultModel::cellState(int row, int column) const
{
    const int src = source(column);
    if (src < 0 || row < 0 || row >= rowCount())
        return {};
    const Value &v = value(row, column);
    const ColumnInfo &c = m_columns.at(src);
    QString language;
    if (c.kind == ValueKind::Json)
        language = u"json"_s;
    else if (c.nativeType.compare(u"xml", Qt::CaseInsensitive) == 0)
        language = u"xml"_s;
    return {{u"truncated"_s, v.isTruncated()},
            {u"fullSize"_s, v.fullSize()},
            {u"editable"_s, sourceEditable(row, src)},
            {u"nullable"_s, sourceNullable(src)},
            {u"language"_s, language},
            {u"binary"_s, c.kind == ValueKind::Bytes},
            {u"type"_s, c.nativeType}};
}

QString ResultModel::reformatJson(const QString &text, bool compact)
{
    QJsonParseError error{};
    QJsonDocument::fromJson((u"["_s + text + u"]"_s).toUtf8(), &error);
    if (error.error != QJsonParseError::NoError || text.trimmed().isEmpty())
        return text;
    // A token walk rather than QJsonDocument, which would sort object keys.
    QString out;
    out.reserve(text.size() * 2);
    int depth = 0;
    bool inString = false;
    const auto newline = [&out, &depth] {
        out += u'\n';
        out += QString(static_cast<qsizetype>(depth) * 2, u' ');
    };
    for (qsizetype i = 0; i < text.size(); ++i) {
        const QChar ch = text.at(i);
        if (inString) {
            out += ch;
            if (ch == u'\\' && i + 1 < text.size())
                out += text.at(++i);
            else if (ch == u'"')
                inString = false;
            continue;
        }
        if (ch.isSpace())
            continue;
        switch (ch.unicode()) {
        case u'"':
            inString = true;
            out += ch;
            break;
        case u'{':
        case u'[': {
            out += ch;
            // Empty {} / []: kept on one line.
            qsizetype next = i + 1;
            while (next < text.size() && text.at(next).isSpace())
                ++next;
            if (next < text.size() && (text.at(next) == u'}' || text.at(next) == u']')) {
                out += text.at(next);
                i = next;
                break;
            }
            ++depth;
            if (!compact)
                newline();
            break;
        }
        case u'}':
        case u']':
            --depth;
            if (!compact)
                newline();
            out += ch;
            break;
        case u',':
            out += ch;
            if (!compact)
                newline();
            break;
        case u':':
            out += compact ? u":"_s : u": "_s;
            break;
        default:
            out += ch;
        }
    }
    return out;
}

QList<RowChange::Column> ResultModel::keyOf(int row) const
{
    QList<RowChange::Column> out;
    if (row < 0 || row >= baseRows() || m_tables.isEmpty())
        return out;
    for (const int src : m_tables.first().key)
        out.append({tableColumnName(src), originalValue(row, src)});
    return out;
}

void ResultModel::setFullValue(int row, int column, const Value &value)
{
    const int src = source(column);
    if (src < 0 || row < 0 || row >= baseRows())
        return;
    m_cells[(static_cast<qsizetype>(row) * m_columns.size()) + src] = value;
    emit dataChanged(index(row, column), index(row, column));
}

void ResultModel::cycleBool(int row, int column)
{
    const int src = source(column);
    if (!sourceEditable(row, src) || !isBoolColumn(m_columns.at(src)))
        return;
    const Value &v = value(row, column);
    const bool mysqlInt = m_columns.at(src).kind == ValueKind::Int;
    // NULL / default → true → false → NULL (when allowed) → true.
    const bool isTrue = !v.isNull() && !isDefaultCell(row, src)
        && (v.kind() == ValueKind::Bool ? v.toBool() : v.toInt() != 0);
    const bool isFalse = !v.isNull() && !isDefaultCell(row, src) && !isTrue;
    Value next;
    if (isTrue)
        next = mysqlInt ? Value::fromInt(0) : Value::fromBool(false);
    else if (isFalse && sourceNullable(src))
        next = Value::null();
    else
        next = mysqlInt ? Value::fromInt(1) : Value::fromBool(true);
    snapshot();
    stageValue(row, src, next);
    changed(row, row);
}

QList<QStringList> ResultModel::parseTsv(const QString &text)
{
    QList<QStringList> rows;
    QStringList row;
    QString field;
    bool quoted = false;
    bool fieldStarted = false;
    const auto endField = [&] {
        row << std::exchange(field, {});
        fieldStarted = false;
    };
    for (qsizetype i = 0; i < text.size(); ++i) {
        const QChar ch = text.at(i);
        if (quoted) {
            if (ch == u'"' && i + 1 < text.size() && text.at(i + 1) == u'"') {
                field += u'"';
                ++i;
            } else if (ch == u'"') {
                quoted = false;
            } else {
                field += ch;
            }
        } else if (ch == u'"' && !fieldStarted) {
            quoted = true;
            fieldStarted = true;
        } else if (ch == u'\t') {
            endField();
        } else if (ch == u'\n' || ch == u'\r') {
            if (ch == u'\r' && i + 1 < text.size() && text.at(i + 1) == u'\n')
                ++i;
            endField();
            rows << std::exchange(row, {});
        } else {
            field += ch;
            fieldStarted = true;
        }
    }
    if (fieldStarted || !field.isEmpty() || !row.isEmpty()) {
        endField();
        rows << row;
    }
    return rows;
}

QVariantMap ResultModel::paste(const QModelIndexList &selection)
{
    return pasteText(selection, QGuiApplication::clipboard()->text());
}

QVariantMap ResultModel::pasteText(const QModelIndexList &selection, const QString &text)
{
    QList<int> rows;
    QList<int> columns;
    QSet<std::pair<int, int>> chosen;
    bounds(selection, &rows, &columns, &chosen);
    const QList<QStringList> block = parseTsv(text);
    int cells = 0;
    int skipped = 0;
    if (!isEditable() || rows.isEmpty() || block.isEmpty())
        return {{u"cells"_s, 0}, {u"skipped"_s, 0}};
    // The cells to write: one value into every selected cell, else the block from the top-left.
    QList<std::tuple<int, int, QString>> writes;
    if (block.size() == 1 && block.first().size() == 1 && chosen.size() > 1) {
        for (const auto &[r, c] : std::as_const(chosen))
            writes.append({r, c, block.first().first()});
    } else {
        for (qsizetype i = 0; i < block.size(); ++i) {
            const int r = rows.first() + static_cast<int>(i);
            if (r >= rowCount()) {
                skipped
                    += static_cast<int>(block.size() - i) * static_cast<int>(block.first().size());
                break;
            }
            for (qsizetype j = 0; j < block.at(i).size(); ++j) {
                const int c = columns.first() + static_cast<int>(j);
                if (c >= columnCount()) {
                    skipped += static_cast<int>(block.at(i).size() - j);
                    break;
                }
                writes.append({r, c, block.at(i).at(j)});
            }
        }
    }
    bool snapshotTaken = false;
    int first = rowCount();
    int last = -1;
    for (const auto &[r, c, value] : std::as_const(writes)) {
        const int src = source(c);
        Value v;
        bool ok = sourceEditable(r, src);
        if (ok && value.isEmpty() && sourceNullable(src))
            v = Value::null();
        else if (ok && sourceInputError(src, value).isEmpty())
            v = parseInput(m_columns.at(src), value);
        else
            ok = false;
        if (!ok) {
            ++skipped;
            continue;
        }
        if (!snapshotTaken) {
            snapshot();
            snapshotTaken = true;
        }
        stageValue(r, src, v);
        ++cells;
        first = qMin(first, r);
        last = qMax(last, r);
    }
    if (cells > 0)
        changed(first, last);
    return {{u"cells"_s, cells}, {u"skipped"_s, skipped}};
}

Qt::ItemFlags ResultModel::flags(const QModelIndex &index) const
{
    Qt::ItemFlags f = QAbstractTableModel::flags(index);
    if (index.isValid() && sourceEditable(index.row(), source(index.column())))
        f |= Qt::ItemIsEditable;
    return f;
}

int ResultModel::changeCount() const
{
    return static_cast<int>(m_edits.size());
}

QString ResultModel::editText(int row, int column) const
{
    if (row < 0 || row >= rowCount() || source(column) < 0)
        return {};
    const Value &v = value(row, column);
    return v.isNull() ? QString() : plainText(v);
}

bool ResultModel::isNullAt(int row, int column) const
{
    return row >= 0 && row < rowCount() && source(column) >= 0 && value(row, column).isNull()
        && !isDefaultCell(row, source(column));
}

Value ResultModel::parseInput(const ColumnInfo &column, const QString &text)
{
    const QString t = text.trimmed();
    bool ok = false;
    switch (column.kind) {
    case ValueKind::Int:
        if (const qint64 n = t.toLongLong(&ok); ok)
            return Value::fromInt(n);
        break;
    case ValueKind::UInt:
        if (const quint64 n = t.toULongLong(&ok); ok)
            return Value::fromUInt(n);
        break;
    case ValueKind::Double:
    case ValueKind::Decimal:
        t.toDouble(&ok);
        if (ok && !t.contains(u"inf", Qt::CaseInsensitive)
            && !t.contains(u"nan", Qt::CaseInsensitive))
            return Value::decimal(t);
        break;
    case ValueKind::Bool: {
        const QString l = t.toLower();
        if (l == u"true" || l == u"t" || l == u"1" || l == u"yes" || l == u"y" || l == u"on")
            return Value::fromBool(true);
        if (l == u"false" || l == u"f" || l == u"0" || l == u"no" || l == u"n" || l == u"off")
            return Value::fromBool(false);
        break;
    }
    case ValueKind::Bytes:
        if (const std::optional<QByteArray> bytes = hexBytes(t))
            return Value::bytes(*bytes);
        break;
    default:
        break;
    }
    return Value::text(text);
}

void ResultModel::snapshot()
{
    m_undo.append({.rows = m_edits, .inserted = m_inserted});
    if (m_undo.size() > 200)
        m_undo.removeFirst();
    m_redo.clear();
    m_rowErrors.clear();
}

void ResultModel::changed(int firstRow, int lastRow)
{
    if (firstRow <= lastRow && columnCount() > 0) {
        emit dataChanged(index(firstRow, 0), index(lastRow, columnCount() - 1));
        emit headerDataChanged(Qt::Vertical, firstRow, lastRow);
    }
    emit changesChanged();
}

void ResultModel::stageValue(int row, int src, const Value &value)
{
    RowEdit &edit = m_edits[row];
    if (!edit.inserted && sameValue(value, originalValue(row, src)))
        edit.values.remove(src);
    else
        edit.values.insert(src, value);
    if (edit == RowEdit())
        m_edits.remove(row);
}

QByteArray ResultModel::bytesAt(int row, int column) const
{
    if (row < 0 || row >= rowCount() || source(column) < 0)
        return {};
    const Value &v = value(row, column);
    return v.kind() == ValueKind::Bytes ? v.toBytes() : plainText(v).toUtf8();
}

Value ResultModel::valueOf(int row, const QString &columnName) const
{
    if (row < 0 || row >= rowCount())
        return Value::null();
    for (int src = 0; src < m_columns.size(); ++src) {
        if (m_columns.at(src).name == columnName)
            return sourceValue(row, src);
    }
    return Value::null();
}

bool ResultModel::setBytes(int row, int column, const QByteArray &bytes)
{
    const int src = source(column);
    if (!sourceEditable(row, src))
        return false;
    const Value v = Value::bytes(bytes);
    if (sameValue(v, value(row, column)) && !isDefaultCell(row, src))
        return true;
    snapshot();
    stageValue(row, src, v);
    changed(row, row);
    return true;
}

bool ResultModel::setText(int row, int column, const QString &text)
{
    const int src = source(column);
    if (!sourceEditable(row, src))
        return false;
    if (!sourceInputError(src, text).isEmpty())
        return false;
    const Value v = parseInput(m_columns.at(src), text);
    if (sameValue(v, value(row, column)) && !isDefaultCell(row, src))
        return true; // nothing changes
    snapshot();
    stageValue(row, src, v);
    changed(row, row);
    return true;
}

void ResultModel::setNull(const QModelIndexList &indexes)
{
    bool any = false;
    int first = rowCount();
    int last = -1;
    for (const QModelIndex &i : indexes) {
        const int src = source(i.column());
        if (!sourceEditable(i.row(), src) || !sourceNullable(src))
            continue;
        if (!any)
            snapshot();
        any = true;
        stageValue(i.row(), src, Value::null());
        first = qMin(first, i.row());
        last = qMax(last, i.row());
    }
    if (any)
        changed(first, last);
}

int ResultModel::insertRow()
{
    if (!canInsert())
        return -1;
    snapshot();
    const int row = rowCount();
    beginInsertRows({}, row, row);
    m_cells.resize(m_cells.size() + m_columns.size());
    m_edits.insert(row, RowEdit{.values = {}, .inserted = true, .deleted = false});
    ++m_inserted;
    endInsertRows();
    emit rowsChanged();
    emit changesChanged();
    return row;
}

int ResultModel::duplicateRows(const QModelIndexList &indexes)
{
    const QList<int> rows = rowsOf(indexes);
    if (!canInsert() || rows.isEmpty())
        return -1;
    snapshot();
    const int first = rowCount();
    beginInsertRows({}, first, first + static_cast<int>(rows.size()) - 1);
    for (const int from : rows) {
        RowEdit edit{.values = {}, .inserted = true, .deleted = false};
        for (int src = 0; src < m_columns.size(); ++src) {
            if (!m_editColumns.value(src).noCopy && !m_editColumns.value(src).readOnly
                && !isDefaultCell(from, src))
                edit.values.insert(src, sourceValue(from, src));
        }
        m_cells.resize(m_cells.size() + m_columns.size());
        m_edits.insert(static_cast<int>(m_cells.size() / m_columns.size()) - 1, edit);
        ++m_inserted;
    }
    endInsertRows();
    emit rowsChanged();
    emit changesChanged();
    return first;
}

void ResultModel::removeInsertedRow(int row)
{
    beginRemoveRows({}, row, row);
    const qsizetype at = static_cast<qsizetype>(row) * m_columns.size();
    m_cells.remove(at, m_columns.size());
    QMap<int, RowEdit> edits;
    for (auto it = m_edits.cbegin(); it != m_edits.cend(); ++it) {
        if (it.key() != row)
            edits.insert(it.key() > row ? it.key() - 1 : it.key(), it.value());
    }
    m_edits = edits;
    --m_inserted;
    endRemoveRows();
}

void ResultModel::deleteRows(const QModelIndexList &indexes)
{
    const QList<int> rows = rowsOf(indexes);
    if (!canDelete() || rows.isEmpty())
        return;
    snapshot();
    const bool allMarked = std::ranges::all_of(
        rows, [this](int r) { return r < baseRows() && m_edits.value(r).deleted; });
    for (const int row : std::views::reverse(rows)) {
        if (row >= baseRows()) {
            removeInsertedRow(row);
            continue;
        }
        RowEdit &edit = m_edits[row];
        edit.deleted = !allMarked;
        if (edit == RowEdit())
            m_edits.remove(row);
    }
    emit rowsChanged();
    changed(rows.first(), qMin(rows.last(), rowCount() - 1));
}

void ResultModel::revertRows(const QModelIndexList &indexes)
{
    const QList<int> rows = rowsOf(indexes);
    if (rows.isEmpty() || std::ranges::none_of(rows, [this](int r) { return m_edits.contains(r); }))
        return;
    snapshot();
    for (const int row : std::views::reverse(rows)) {
        if (row >= baseRows())
            removeInsertedRow(row);
        else
            m_edits.remove(row);
    }
    emit rowsChanged();
    changed(rows.first(), qMin(rows.last(), rowCount() - 1));
}

void ResultModel::discardChanges()
{
    if (m_edits.isEmpty() && m_undo.isEmpty() && m_redo.isEmpty())
        return;
    restore({});
    m_undo.clear();
    m_redo.clear();
    m_rowErrors.clear();
    emit changesChanged();
}

void ResultModel::restore(const EditState &state)
{
    const int base = baseRows();
    const int target = base + state.inserted;
    if (target > rowCount()) {
        beginInsertRows({}, rowCount(), target - 1);
        m_cells.resize(static_cast<qsizetype>(target) * m_columns.size());
        m_inserted = state.inserted;
        endInsertRows();
    } else if (target < rowCount()) {
        beginRemoveRows({}, target, rowCount() - 1);
        m_cells.resize(static_cast<qsizetype>(target) * m_columns.size());
        m_inserted = state.inserted;
        endRemoveRows();
    }
    m_edits = state.rows;
    emit rowsChanged();
    changed(0, rowCount() - 1);
}

void ResultModel::undo()
{
    if (m_undo.isEmpty())
        return;
    m_redo.append({.rows = m_edits, .inserted = m_inserted});
    m_rowErrors.clear();
    restore(m_undo.takeLast());
}

void ResultModel::redo()
{
    if (m_redo.isEmpty())
        return;
    m_undo.append({.rows = m_edits, .inserted = m_inserted});
    m_rowErrors.clear();
    restore(m_redo.takeLast());
}

QList<int> ResultModel::rowsOf(const QModelIndexList &indexes) const
{
    QList<int> rows;
    for (const QModelIndex &i : indexes) {
        if (i.isValid() && i.row() < rowCount() && !rows.contains(i.row()))
            rows << i.row();
    }
    std::ranges::sort(rows);
    return rows;
}

QList<RowChange> ResultModel::changes(const ObjectPath &table, QList<int> *rows) const
{
    QList<RowChange> out;
    const auto pathOf = [&](int t) {
        return m_tables.at(t).path.isRoot() ? table : m_tables.at(t).path;
    };
    // A row's values in table `t` (all of them with -1), in column order.
    const auto valuesOf = [this](const RowEdit &edit, int t) {
        QList<int> columns = edit.values.keys();
        std::ranges::sort(columns);
        QList<RowChange::Column> values;
        for (const int src : std::as_const(columns)) {
            if (t < 0 || tableOf(src) == t)
                values.append({tableColumnName(src), edit.values.value(src)});
        }
        return values;
    };
    const auto keyOf = [this](int row, int t) {
        QList<RowChange::Column> key;
        for (const int src : m_tables.at(t).key)
            key.append({tableColumnName(src), originalValue(row, src)});
        return key;
    };
    for (auto it = m_edits.cbegin(); it != m_edits.cend(); ++it) {
        const int row = it.key();
        const RowEdit &edit = it.value();
        if (m_tables.isEmpty())
            break;
        if (edit.inserted) {
            out << RowChange{.kind = RowChange::Kind::Insert,
                             .table = pathOf(0),
                             .key = {},
                             .values = valuesOf(edit, -1)};
            if (rows)
                *rows << row;
            continue;
        }
        if (edit.deleted) {
            out << RowChange{.kind = RowChange::Kind::Delete,
                             .table = pathOf(0),
                             .key = keyOf(row, 0),
                             .values = {}};
            if (rows)
                *rows << row;
            continue;
        }
        for (int t = 0; t < m_tables.size(); ++t) {
            QList<RowChange::Column> values = valuesOf(edit, t);
            if (values.isEmpty())
                continue;
            out << RowChange{.kind = RowChange::Kind::Update,
                             .table = pathOf(t),
                             .key = keyOf(row, t),
                             .values = std::move(values)};
            if (rows)
                *rows << row;
        }
    }
    return out;
}

void ResultModel::acceptChanges()
{
    if (m_edits.isEmpty())
        return;
    const auto width = m_columns.size();
    QList<int> deleted;
    for (auto it = m_edits.cbegin(); it != m_edits.cend(); ++it) {
        const int row = it.key();
        if (it->deleted) {
            deleted << row;
            continue;
        }
        for (auto v = it->values.cbegin(); v != it->values.cend(); ++v)
            m_cells[(qsizetype(row) * width) + v.key()] = v.value();
    }
    m_edits.clear();
    m_inserted = 0; // the inserted rows' cells now hold their values
    m_undo.clear();
    m_redo.clear();
    m_rowErrors.clear();
    for (const int row : std::views::reverse(deleted)) {
        beginRemoveRows({}, row, row);
        m_cells.remove(qsizetype(row) * width, width);
        endRemoveRows();
    }
    if (rowCount() > 0 && columnCount() > 0) {
        emit dataChanged(index(0, 0), index(rowCount() - 1, columnCount() - 1));
        emit headerDataChanged(Qt::Vertical, 0, rowCount() - 1);
    }
    emit rowsChanged();
    emit changesChanged();
}

void ResultModel::setRowError(int row, const QString &message)
{
    if (message.isEmpty())
        m_rowErrors.remove(row);
    else
        m_rowErrors.insert(row, message);
    if (row >= 0 && row < rowCount())
        changed(row, row);
}

void ResultModel::applyColumnState()
{
    // The full order: known names first (as remembered), then new ones in result order.
    QStringList order;
    QStringList names;
    for (const ColumnInfo &c : std::as_const(m_columns))
        names << c.name;
    for (const QString &n : std::as_const(m_order)) {
        if (names.contains(n) && !order.contains(n))
            order << n;
    }
    for (const QString &n : std::as_const(names)) {
        if (!order.contains(n))
            order << n;
    }
    // Names absent from this result keep their place for the next one.
    for (const QString &n : std::as_const(m_order)) {
        if (!order.contains(n))
            order << n;
    }
    m_order = order;
    m_view.clear();
    for (const QString &n : std::as_const(m_order)) {
        if (m_hidden.contains(n))
            continue;
        const qsizetype src = names.indexOf(n);
        if (src >= 0)
            m_view << static_cast<int>(src);
    }
    if (m_view.isEmpty()) { // never hide everything
        for (int c = 0; c < m_columns.size(); ++c)
            m_view << c;
    }
}

QVariantMap ResultModel::columnState() const
{
    QStringList hidden(m_hidden.cbegin(), m_hidden.cend());
    hidden.sort();
    return {{QStringLiteral("order"), m_order}, {QStringLiteral("hidden"), hidden}};
}

void ResultModel::setColumnState(const QVariantMap &state)
{
    const QStringList order = state.value(QStringLiteral("order")).toStringList();
    const QStringList hidden = state.value(QStringLiteral("hidden")).toStringList();
    if (order == m_order && QSet<QString>(hidden.cbegin(), hidden.cend()) == m_hidden)
        return;
    beginResetModel();
    m_order = order;
    m_hidden = QSet<QString>(hidden.cbegin(), hidden.cend());
    applyColumnState();
    endResetModel();
    emit layoutReset();
    emit columnStateChanged();
}

QVariantList ResultModel::allColumns() const
{
    QVariantList out;
    for (const QString &n : std::as_const(m_order)) {
        for (const ColumnInfo &c : std::as_const(m_columns)) {
            if (c.name != n)
                continue;
            out << QVariantMap{
                {QStringLiteral("name"), n},
                {QStringLiteral("type"), c.nativeType.isEmpty() ? kindName(c.kind) : c.nativeType},
                {QStringLiteral("visible"), !m_hidden.contains(n)}};
            break;
        }
    }
    return out;
}

void ResultModel::setColumnVisible(const QString &name, bool visible)
{
    QVariantMap state = columnState();
    QStringList hidden = state.value(QStringLiteral("hidden")).toStringList();
    if (visible)
        hidden.removeAll(name);
    else if (!hidden.contains(name))
        hidden << name;
    state.insert(QStringLiteral("hidden"), hidden);
    setColumnState(state);
}

void ResultModel::moveColumn(const QString &name, int delta)
{
    QStringList order = m_order;
    const qsizetype from = order.indexOf(name);
    if (from < 0)
        return;
    const qsizetype to = qBound<qsizetype>(0, from + delta, order.size() - 1);
    if (to == from)
        return;
    order.move(from, to);
    QVariantMap state = columnState();
    state.insert(QStringLiteral("order"), order);
    setColumnState(state);
}

void ResultModel::moveShownColumn(int from, int to)
{
    if (from == to || from < 0 || to < 0 || from >= m_view.size() || to >= m_view.size())
        return;
    const QString name = columnName(from);
    moveColumn(name, static_cast<int>(m_order.indexOf(columnName(to)) - m_order.indexOf(name)));
}

void ResultModel::resetColumns()
{
    QStringList order;
    for (const ColumnInfo &c : std::as_const(m_columns))
        order << c.name;
    setColumnState({{QStringLiteral("order"), order}, {QStringLiteral("hidden"), QStringList()}});
}

void ResultModel::bounds(const QModelIndexList &indexes, QList<int> *rows, QList<int> *columns,
                         QSet<std::pair<int, int>> *chosen) const
{
    int top = std::numeric_limits<int>::max();
    int left = top;
    int bottom = -1;
    int right = -1;
    for (const QModelIndex &i : indexes) {
        if (!checkIndex(i, CheckIndexOption::IndexIsValid))
            continue;
        top = qMin(top, i.row());
        bottom = qMax(bottom, i.row());
        left = qMin(left, i.column());
        right = qMax(right, i.column());
        chosen->insert({i.row(), i.column()});
    }
    for (int r = top; r <= bottom; ++r)
        *rows << r;
    for (int c = left; c <= right; ++c)
        *columns << c;
}

QString ResultModel::copyText(const QModelIndexList &indexes) const
{
    QList<int> rows;
    QList<int> columns;
    QSet<std::pair<int, int>> chosen;
    bounds(indexes, &rows, &columns, &chosen);
    QStringList lines;
    for (const int r : std::as_const(rows)) {
        QStringList cells;
        for (const int c : std::as_const(columns)) {
            QString text = chosen.contains({r, c}) ? plainText(value(r, c)) : QString();
            text.replace(u'\t', u' ').replace(u'\n', u' ').replace(u'\r', u' ');
            cells << text;
        }
        lines << cells.join(u'\t');
    }
    return lines.join(u'\n');
}

namespace {

QString csvField(const QString &text)
{
    if (!text.contains(u',') && !text.contains(u'"') && !text.contains(u'\n')
        && !text.contains(u'\r'))
        return text;
    return u'"' + QString(text).replace(u'"', u"\"\""_s) + u'"';
}

QString jsonString(const QString &text)
{
    const QByteArray array = QJsonDocument(QJsonArray{text}).toJson(QJsonDocument::Compact);
    return QString::fromUtf8(array.mid(1, array.size() - 2));
}

QString jsonValue(const Value &v)
{
    switch (v.kind()) {
    case ValueKind::Null:
        return QStringLiteral("null");
    case ValueKind::Bool:
    case ValueKind::Int:
    case ValueKind::UInt:
        return plainText(v);
    case ValueKind::Double:
        return std::isfinite(v.toDouble()) ? plainText(v) : jsonString(plainText(v));
    case ValueKind::Json:
        if (!v.isTruncated() && !QJsonDocument::fromJson(v.toText().toUtf8()).isNull())
            return v.toText().trimmed();
        return jsonString(plainText(v));
    default:
        return jsonString(plainText(v));
    }
}

QString markdownCell(QString text)
{
    return text.replace(u'|', u"\\|"_s).replace(u'\n', u' ').replace(u'\r', u' ');
}

} // namespace

QString ResultModel::formatAs(const QModelIndexList &indexes, const QString &format,
                              const IDialect *dialect, const QString &table) const
{
    QList<int> rows;
    QList<int> columns;
    QSet<std::pair<int, int>> chosen;
    bounds(indexes, &rows, &columns, &chosen);
    if (rows.isEmpty())
        return {};
    const auto cell = [&](int r, int c) -> const Value & {
        static const Value null;
        return chosen.contains({r, c}) ? value(r, c) : null;
    };
    QStringList lines;
    if (format == u"tsvHeader" || format == u"csv") {
        const bool csv = format == u"csv";
        QStringList header;
        for (const int c : std::as_const(columns))
            header << (csv ? csvField(columnName(c)) : columnName(c));
        lines << header.join(csv ? u',' : u'\t');
        for (const int r : std::as_const(rows)) {
            QStringList cells;
            for (const int c : std::as_const(columns)) {
                QString text = plainText(cell(r, c));
                if (!csv)
                    text.replace(u'\t', u' ').replace(u'\n', u' ').replace(u'\r', u' ');
                cells << (csv ? csvField(text) : text);
            }
            lines << cells.join(csv ? u',' : u'\t');
        }
        return lines.join(csv ? u"\r\n"_s : u"\n"_s);
    }
    if (format == u"json") {
        for (const int r : std::as_const(rows)) {
            QStringList fields;
            for (const int c : std::as_const(columns))
                fields << jsonString(columnName(c)) + u": "_s + jsonValue(cell(r, c));
            lines << u"  {"_s + fields.join(u", ") + u'}';
        }
        return u"[\n"_s + lines.join(u",\n") + u"\n]"_s;
    }
    if (format == u"markdown") {
        QStringList header;
        QStringList rule;
        for (const int c : std::as_const(columns)) {
            header << markdownCell(columnName(c));
            rule << (isNumber(columnInfo(c).kind) ? u"---:"_s : u"---"_s);
        }
        lines << u"| "_s + header.join(u" | ") + u" |"_s;
        lines << u"| "_s + rule.join(u" | ") + u" |"_s;
        for (const int r : std::as_const(rows)) {
            QStringList cells;
            for (const int c : std::as_const(columns)) {
                const Value &v = cell(r, c);
                cells << (v.isNull() ? u"NULL"_s : markdownCell(plainText(v)));
            }
            lines << u"| "_s + cells.join(u" | ") + u" |"_s;
        }
        return lines.join(u'\n');
    }
    if (!dialect)
        return {};
    int truncated = 0;
    if (format == u"insert") {
        QStringList names;
        for (const int c : std::as_const(columns))
            names << dialect->quoteIdentifier(columnName(c));
        for (const int r : std::as_const(rows)) {
            QStringList values;
            for (const int c : std::as_const(columns)) {
                const Value &v = cell(r, c);
                truncated += v.isTruncated() ? 1 : 0;
                values << dialect->quoteLiteral(v);
            }
            lines << u"INSERT INTO "_s + table + u" ("_s + names.join(u", ") + u") VALUES ("_s
                    + values.join(u", ") + u");"_s;
        }
    } else if (format == u"inList") {
        const int c = columns.first();
        QStringList values;
        for (const int r : std::as_const(rows)) {
            const Value &v = cell(r, c);
            if (!chosen.contains({r, c}) || v.isNull())
                continue;
            truncated += v.isTruncated() ? 1 : 0;
            const QString literal = dialect->quoteLiteral(v);
            if (!values.contains(literal))
                values << literal;
        }
        lines << dialect->quoteIdentifier(columnName(c)) + u" IN ("_s + values.join(u", ") + u')';
    } else {
        return {};
    }
    if (truncated > 0)
        lines.prepend(u"-- %1 value(s) were cut short for the preview"_s.arg(truncated));
    return lines.join(u'\n');
}

void ResultModel::copy(const QModelIndexList &indexes) const
{
    if (QClipboard *clipboard = QGuiApplication::clipboard())
        clipboard->setText(copyText(indexes));
}

QVariantMap ResultModel::stats(const QModelIndexList &indexes) const
{
    int count = 0;
    int numbers = 0;
    bool numeric = true;
    double sum = 0;
    double min = std::numeric_limits<double>::max();
    double max = std::numeric_limits<double>::lowest();
    for (const QModelIndex &i : indexes) {
        if (!checkIndex(i, CheckIndexOption::IndexIsValid))
            continue;
        ++count;
        const Value &v = value(i.row(), i.column());
        if (v.isNull())
            continue;
        if (!isNumber(v.kind())) {
            numeric = false;
            continue;
        }
        const double d = numberOf(v);
        ++numbers;
        sum += d;
        min = qMin(min, d);
        max = qMax(max, d);
    }
    QVariantMap out{{QStringLiteral("count"), count}};
    if (numeric && numbers > 0) {
        const auto fmt = [](double d) {
            return QString::number(d, 'g', QLocale::FloatingPointShortest);
        };
        out.insert(QStringLiteral("numeric"), true);
        out.insert(QStringLiteral("sum"), fmt(sum));
        out.insert(QStringLiteral("avg"), fmt(sum / numbers));
        out.insert(QStringLiteral("min"), fmt(min));
        out.insert(QStringLiteral("max"), fmt(max));
    } else {
        out.insert(QStringLiteral("numeric"), false);
    }
    return out;
}

int ResultModel::widthHint(int column) const
{
    if (column < 0 || column >= m_view.size())
        return 0;
    const ColumnInfo &c = columnInfo(column);
    qsizetype chars = qMax(c.name.size() + 3, // sort / key marks
                           (c.nativeType.isEmpty() ? kindName(c.kind) : c.nativeType).size());
    const int rows = qMin(rowCount(), 100);
    for (int r = 0; r < rows; ++r)
        chars = qMax(chars, displayText(value(r, column), 60).size());
    return static_cast<int>(qMin<qsizetype>(chars, 60));
}

} // namespace owl::app
