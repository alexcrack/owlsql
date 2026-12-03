// SPDX-License-Identifier: GPL-3.0-or-later
#include "resultmodel.h"

#include "owl/core/dialect.h"

#include <QClipboard>
#include <QGuiApplication>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLocale>
#include <QSet>

#include <algorithm>
#include <cmath>
#include <limits>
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
    case Qt::ToolTipRole:
        return QString(c.name + u' ' + (c.nativeType.isEmpty() ? kindName(c.kind) : c.nativeType));
    default:
        return {};
    }
}

QHash<int, QByteArray> ResultModel::roleNames() const
{
    return {{Qt::DisplayRole, "display"},     {Qt::ToolTipRole, "toolTip"},
            {IsNullRole, "isNull"},           {IsTruncatedRole, "isTruncated"},
            {CategoryRole, "category"},       {AlignRightRole, "alignRight"},
            {FamilyRole, "family"},           {TypeRole, "typeName"},
            {PrimaryKeyRole, "isPrimaryKey"}, {EditStateRole, "editState"},
            {IsDefaultRole, "isDefault"},     {EditableRole, "editable"},
            {RowErrorRole, "rowError"},       {Qt::EditRole, "edit"}};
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
    m_keyColumns.clear();
    m_readOnlyColumns.clear();
    m_noCopyColumns.clear();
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

void ResultModel::clear()
{
    reset({});
}

// --- Editing (specs/data-grid.md §5) ---

void ResultModel::setEditing(const QList<int> &keyColumns, const QSet<int> &readOnlyColumns,
                             const QSet<int> &noCopyColumns)
{
    const bool was = isEditable();
    m_keyColumns = keyColumns;
    m_readOnlyColumns = readOnlyColumns;
    m_noCopyColumns = noCopyColumns;
    if (rowCount() > 0 && columnCount() > 0)
        emit dataChanged(index(0, 0), index(rowCount() - 1, columnCount() - 1), {EditableRole});
    if (was != isEditable())
        emit editingChanged();
}

bool ResultModel::sourceEditable(int row, int src) const
{
    if (!isEditable() || src < 0 || row < 0 || row >= rowCount() || m_readOnlyColumns.contains(src))
        return false;
    const auto edit = m_edits.constFind(row);
    if (edit != m_edits.cend() && edit->deleted)
        return false;
    const bool inserted = edit != m_edits.cend() && edit->inserted;
    const ColumnInfo &c = m_columns.at(src);
    if (c.kind == ValueKind::Bytes) // a byte editor comes with the cell editors (2.1b)
        return false;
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
    if (!edit.inserted && value == originalValue(row, src)
        && value.kind() == originalValue(row, src).kind())
        edit.values.remove(src);
    else
        edit.values.insert(src, value);
    if (edit == RowEdit())
        m_edits.remove(row);
}

bool ResultModel::setText(int row, int column, const QString &text)
{
    const int src = source(column);
    if (!sourceEditable(row, src))
        return false;
    const Value v = parseInput(m_columns.at(src), text);
    if (v == value(row, column) && v.kind() == value(row, column).kind()
        && !isDefaultCell(row, src))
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
        if (!sourceEditable(i.row(), src) || !m_columns.at(src).nullable)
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
    if (!isEditable())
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
    if (!isEditable() || rows.isEmpty())
        return -1;
    snapshot();
    const int first = rowCount();
    beginInsertRows({}, first, first + static_cast<int>(rows.size()) - 1);
    for (const int from : rows) {
        RowEdit edit{.values = {}, .inserted = true, .deleted = false};
        for (int src = 0; src < m_columns.size(); ++src) {
            if (!m_noCopyColumns.contains(src) && !m_readOnlyColumns.contains(src)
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
    if (!isEditable() || rows.isEmpty())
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
    const auto name = [this](int src) {
        const ColumnInfo &c = m_columns.at(src);
        return c.tableColumn.isEmpty() ? c.name : c.tableColumn;
    };
    for (auto it = m_edits.cbegin(); it != m_edits.cend(); ++it) {
        const int row = it.key();
        const RowEdit &edit = it.value();
        RowChange change;
        change.table = table;
        if (edit.inserted) {
            change.kind = RowChange::Kind::Insert;
            QList<int> columns = edit.values.keys();
            std::ranges::sort(columns);
            for (const int src : std::as_const(columns))
                change.values.append({name(src), edit.values.value(src)});
        } else {
            change.kind = edit.deleted ? RowChange::Kind::Delete : RowChange::Kind::Update;
            for (const int src : m_keyColumns)
                change.key.append({name(src), originalValue(row, src)});
            if (!edit.deleted) {
                QList<int> columns = edit.values.keys();
                std::ranges::sort(columns);
                for (const int src : std::as_const(columns))
                    change.values.append({name(src), edit.values.value(src)});
            }
        }
        out << change;
        if (rows)
            *rows << row;
    }
    return out;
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
