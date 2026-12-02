// SPDX-License-Identifier: GPL-3.0-or-later
#include "resultmodel.h"

#include <QClipboard>
#include <QGuiApplication>
#include <QLocale>
#include <QSet>

#include <algorithm>
#include <limits>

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
    return parent.isValid() ? 0 : static_cast<int>(m_columns.size());
}

const Value &ResultModel::value(int row, int column) const
{
    return m_cells.at((static_cast<qsizetype>(row) * m_columns.size()) + column);
}

QVariant ResultModel::data(const QModelIndex &index, int role) const
{
    if (!checkIndex(index, CheckIndexOption::IndexIsValid))
        return {};
    const Value &v = value(index.row(), index.column());
    switch (role) {
    case Qt::DisplayRole:
        return displayText(v);
    case Qt::ToolTipRole:
        return v.isNull() ? QString() : plainText(v).left(500);
    case IsNullRole:
        return v.isNull();
    case IsTruncatedRole:
        return v.isTruncated();
    case CategoryRole:
        return category(m_columns.at(index.column()).kind);
    case AlignRightRole:
        return isNumber(m_columns.at(index.column()).kind);
    default:
        return {};
    }
}

QVariant ResultModel::headerData(int section, Qt::Orientation orientation, int role) const
{
    if (orientation == Qt::Vertical) {
        if (role == Qt::DisplayRole)
            return QString::number(m_firstRowNumber + section);
        return {};
    }
    if (section < 0 || section >= m_columns.size())
        return {};
    const ColumnInfo &c = m_columns.at(section);
    switch (role) {
    case Qt::DisplayRole:
        return c.name;
    case TypeRole:
        return c.nativeType.isEmpty() ? kindName(c.kind) : c.nativeType;
    case PrimaryKeyRole:
        return m_primaryKey.value(section);
    case Qt::ToolTipRole:
        return QString(c.name + u' ' + (c.nativeType.isEmpty() ? kindName(c.kind) : c.nativeType));
    default:
        return {};
    }
}

QHash<int, QByteArray> ResultModel::roleNames() const
{
    return {{Qt::DisplayRole, "display"}, {Qt::ToolTipRole, "toolTip"},
            {IsNullRole, "isNull"},       {IsTruncatedRole, "isTruncated"},
            {CategoryRole, "category"},   {AlignRightRole, "alignRight"},
            {TypeRole, "typeName"},       {PrimaryKeyRole, "isPrimaryKey"}};
}

void ResultModel::reset(const QList<ColumnInfo> &columns, const QStringList &primaryKey,
                        qint64 firstRowNumber)
{
    beginResetModel();
    m_columns = columns;
    m_primaryKey.clear();
    for (const ColumnInfo &c : columns)
        m_primaryKey << (c.isPrimaryKey || primaryKey.contains(c.name));
    m_cells.clear();
    m_firstRowNumber = firstRowNumber;
    endResetModel();
    emit layoutReset();
    emit rowsChanged();
}

void ResultModel::append(const RowBatch &batch)
{
    if (m_columns.isEmpty() || batch.columnCount != m_columns.size() || batch.rowCount() == 0)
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
    if (rows < 0 || rows >= count)
        return;
    beginRemoveRows({}, rows, count - 1);
    m_cells.resize(static_cast<qsizetype>(rows) * m_columns.size());
    endRemoveRows();
    emit rowsChanged();
}

void ResultModel::clear()
{
    reset({});
}

QString ResultModel::copyText(const QModelIndexList &indexes) const
{
    if (indexes.isEmpty())
        return {};
    int top = std::numeric_limits<int>::max();
    int left = top;
    int bottom = -1;
    int right = -1;
    QSet<std::pair<int, int>> chosen;
    for (const QModelIndex &i : indexes) {
        if (!checkIndex(i, CheckIndexOption::IndexIsValid))
            continue;
        top = qMin(top, i.row());
        bottom = qMax(bottom, i.row());
        left = qMin(left, i.column());
        right = qMax(right, i.column());
        chosen.insert({i.row(), i.column()});
    }
    QStringList lines;
    for (int r = top; r <= bottom; ++r) {
        QStringList cells;
        for (int c = left; c <= right; ++c) {
            QString text = chosen.contains({r, c}) ? plainText(value(r, c)) : QString();
            text.replace(u'\t', u' ').replace(u'\n', u' ').replace(u'\r', u' ');
            cells << text;
        }
        lines << cells.join(u'\t');
    }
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
    if (column < 0 || column >= m_columns.size())
        return 0;
    const ColumnInfo &c = m_columns.at(column);
    qsizetype chars = qMax(c.name.size() + 3, // sort / key marks
                           (c.nativeType.isEmpty() ? kindName(c.kind) : c.nativeType).size());
    const int rows = qMin(rowCount(), 100);
    for (int r = 0; r < rows; ++r)
        chars = qMax(chars, displayText(value(r, column), 60).size());
    return static_cast<int>(qMin<qsizetype>(chars, 60));
}

} // namespace owl::app
