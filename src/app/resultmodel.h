// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "owl/core/dialect.h"
#include "owl/core/resultset.h"

#include <QAbstractTableModel>
#include <QMap>
#include <QModelIndexList>
#include <QQmlEngine>
#include <QSet>

namespace owl::app {

// Rows of one result for the data grid (specs/data-grid.md §1): filled from browse pages or
// QueryJob batches. Cell text is formatted here (owl::displayText), never in delegates.
class ResultModel : public QAbstractTableModel
{
    Q_OBJECT
    QML_ELEMENT
    QML_UNCREATABLE("Owned by a TableBrowser or a query tab")
    Q_PROPERTY(int columnCount READ columns NOTIFY layoutReset FINAL)
    Q_PROPERTY(int rowCount READ rows NOTIFY rowsChanged FINAL)
    // The rows the page loaded, without staged inserted ones (the pager counts these).
    Q_PROPERTY(int loadedRows READ baseRows NOTIFY rowsChanged FINAL)
    // Column order and visibility, by name: { order: [all names], hidden: [names] }. Kept across
    // resets (pages, reloads) and applied to whichever of the names a result has.
    Q_PROPERTY(QVariantMap columnState READ columnState WRITE setColumnState NOTIFY
                   columnStateChanged FINAL)
    // Editing (specs/data-grid.md §5): set up by the owner once it knows the row key.
    Q_PROPERTY(bool editable READ isEditable NOTIFY editingChanged FINAL)
    // Rows can be added (a whole table) / deleted (rows of one table).
    Q_PROPERTY(bool canInsert READ canInsert NOTIFY editingChanged FINAL)
    Q_PROPERTY(bool canDelete READ canDelete NOTIFY editingChanged FINAL)
    // Rows with staged changes (edited, inserted or deleted).
    Q_PROPERTY(int changeCount READ changeCount NOTIFY changesChanged FINAL)
    Q_PROPERTY(bool canUndo READ canUndo NOTIFY changesChanged FINAL)
    Q_PROPERTY(bool canRedo READ canRedo NOTIFY changesChanged FINAL)

public:
    enum Role : quint16 {
        IsNullRole = Qt::UserRole + 1,
        IsTruncatedRole,
        CategoryRole, // "text" | "number" | "boolean" | "date" | "json" | "binary"
        AlignRightRole,
        FamilyRole, // colour family, see familyOf()
        // Cell: "edited" (changed value), "inserted" or "deleted" (the row), "" (unchanged).
        // Vertical header: the row's state ("edited" when any cell changed).
        EditStateRole,
        IsDefaultRole, // an inserted row's cell left to the column default
        EditableRole,
        RowErrorRole, // why applying the row failed (cell and vertical header)
        // Header (headerData) roles
        TypeRole, // horizontal: the column's native type
        PrimaryKeyRole, // horizontal: part of the primary key
        LockReasonRole, // horizontal: why an editable result's column can't be edited ("": it can)
    };

    explicit ResultModel(QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = {}) const override;
    int columnCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    Qt::ItemFlags flags(const QModelIndex &index) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    int rows() const { return rowCount(); }
    int columns() const { return columnCount(); }
    int baseRows() const { return rowCount() - m_inserted; }

    // A new result: columns (primary key columns marked) and no rows. `firstRowNumber` is the
    // number shown on the first row (paging: 1001 on the second page).
    void reset(const QList<ColumnInfo> &columns, const QStringList &primaryKey = {},
               qint64 firstRowNumber = 1);
    void append(const RowBatch &batch);
    // Keeps at most `rows` rows (a browse page fetches one more to learn whether a next exists).
    void truncateRows(int rows);
    void clear();

    // The result's columns (all of them, in result order); `column` arguments elsewhere are the
    // shown columns, in shown order.
    const QList<ColumnInfo> &columnInfos() const { return m_columns; }
    // The base table names of the columns, found later (PostgreSQL); the same columns otherwise.
    void setColumnOrigins(const QList<ColumnInfo> &columns);
    const ColumnInfo &columnInfo(int column) const;
    // "text", "number", "boolean", "date", "json" or "binary" (CategoryRole).
    static QString categoryOf(ValueKind kind);
    // The family a column's values are coloured by (FamilyRole, design-system.md §3.5):
    // "integer", "real", "text", "binary", "datetime", "spatial", "boolean", "json", "uuid",
    // "network" or "other". Cells of an "other" column without a declared type use their value's.
    static QString familyOf(const ColumnInfo &column);
    // The cell's value with staged edits applied.
    const Value &value(int row, int column) const;

    // What the table definition says about a column, for editing.
    struct EditColumn
    {
        bool readOnly = false; // generated
        bool noCopy = false; // key, auto-increment: left out when a row is duplicated
        bool notNull = false;
        QStringList choices; // enum / set members
        bool multiple = false; // a set: any combination of `choices`
        bool lookup = false; // a single-column foreign key: picked from the parent's rows

        bool operator==(const EditColumn &) const = default;
    };
    // Editing a table's rows. `keyColumns` identify a row (primary or unique non-null key);
    // `columns` by result (source) column index. Every column is the table's. reset() turns
    // editing off.
    void setEditing(const QList<int> &keyColumns, const QHash<int, EditColumn> &columns = {});
    // One base table of a query result (specs/data-grid.md §5.1 rule 2).
    struct EditTable
    {
        ObjectPath path;
        QList<int> key; // source columns of its row key
        QHash<int, QString> columns; // source column → the table's column name (key included)

        bool operator==(const EditTable &) const = default;
    };
    // Editing a query result: cells of the tables' columns change in their table, by its row key
    // (an edited row is one UPDATE per table); rows can be deleted when there is one table, never
    // inserted. `lockReasons`: why the other columns can't be edited, by source column.
    void setEditTables(const QList<EditTable> &tables, const QHash<int, EditColumn> &columns,
                       const QHash<int, QString> &lockReasons = {});
    bool isEditable() const { return !m_tables.isEmpty(); }
    bool canInsert() const { return isEditable() && m_wholeTable; }
    bool canDelete() const { return isEditable() && m_tables.size() == 1; }
    Q_INVOKABLE bool isCellEditable(int row, int column) const;
    int changeCount() const;
    bool canUndo() const { return !m_undo.isEmpty(); }
    bool canRedo() const { return !m_redo.isEmpty(); }
    // The text a cell editor starts with: the full value (NULL: empty).
    Q_INVOKABLE QString editText(int row, int column) const;
    Q_INVOKABLE bool isNullAt(int row, int column) const;
    // Stages a typed value, converted for the column (numbers, booleans); back to the original
    // value un-stages the cell.
    Q_INVOKABLE bool setText(int row, int column, const QString &text);
    Q_INVOKABLE void setNull(const QModelIndexList &indexes);
    // A binary cell's bytes (other values: their text as UTF-8), and staging new ones.
    Q_INVOKABLE QByteArray bytesAt(int row, int column) const;
    // A cell's value by its column name, shown or hidden (null when there is no such column).
    Value valueOf(int row, const QString &columnName) const;
    Q_INVOKABLE bool setBytes(int row, int column, const QByteArray &bytes);
    // The cell editor for a column (specs/data-grid.md §6): { type: text | bool | enum | set |
    // date | time | datetime | binary | fk, values: [enum / set members], nullable, timeZone }.
    Q_INVOKABLE QVariantMap editorFor(int column) const;
    // Why `text` can't be stored in the column (empty: it can): numbers, booleans, dates and
    // times, UUIDs, JSON, enum / set members. The server has the last word.
    Q_INVOKABLE QString inputError(int column, const QString &text) const;
    // The current date / time as the column's editor text ("2026-12-03 16:38:12+03:00").
    Q_INVOKABLE QString nowText(int column) const;
    // The value editor popup (Ctrl+Enter; specs/data-grid.md §6): { truncated, fullSize,
    // editable, nullable, language: json | xml | "", binary, type: the native type }.
    Q_INVOKABLE QVariantMap cellState(int row, int column) const;
    // Pretty-printed (2-space indent) or compact JSON, keys in their order; `text` unchanged
    // when it is not valid JSON.
    Q_INVOKABLE static QString reformatJson(const QString &text, bool compact);
    // The row key's original values by column name (empty for inserted rows or no key).
    QList<RowChange::Column> keyOf(int row) const;
    // Replaces a loaded value cut short for the grid with the full one fetched by key.
    void setFullValue(int row, int column, const Value &value);
    // Space on a boolean cell: true → false → NULL (when nullable) → true.
    Q_INVOKABLE void cycleBool(int row, int column);
    // Ctrl+V: tab-separated text (spreadsheet quoting) from the top-left of `selection`; one
    // value fills every selected cell. Empty values are NULL where the column allows it. Stops
    // at the last row; values a cell can't take are skipped. One undo step. Returns
    // { cells, skipped }.
    Q_INVOKABLE QVariantMap paste(const QModelIndexList &selection);
    QVariantMap pasteText(const QModelIndexList &selection, const QString &text);
    static QList<QStringList> parseTsv(const QString &text);
    // A new row at the end, every cell left to its default; returns its row.
    Q_INVOKABLE int insertRow();
    // New rows with the values of the given rows, without key and auto-increment columns;
    // returns the first new row (-1 for none).
    Q_INVOKABLE int duplicateRows(const QModelIndexList &indexes);
    // Marks the rows for deletion (inserted ones go away); when all are marked, unmarks them.
    Q_INVOKABLE void deleteRows(const QModelIndexList &indexes);
    // Drops the rows' staged changes (inserted ones go away).
    Q_INVOKABLE void revertRows(const QModelIndexList &indexes);
    Q_INVOKABLE void discardChanges();
    Q_INVOKABLE void undo();
    Q_INVOKABLE void redo();
    // The staged changes in row order (deletes, updates, inserts as they come), and the row of
    // each; column names are the table's (ColumnInfo::tableColumn, else the result's). `table`
    // is the path of the table being browsed (setEditing()); setEditTables() names its own.
    QList<RowChange> changes(const ObjectPath &table, QList<int> *rows = nullptr) const;
    // The changes were applied as staged: they become the loaded values, deleted rows go away
    // (a query result is not run again).
    void acceptChanges();
    void setRowError(int row, const QString &message);
    // Text from a cell editor as a value of the column's kind: numbers and booleans when they
    // parse, else text (the server converts it).
    static Value parseInput(const ColumnInfo &column, const QString &text);
    Q_INVOKABLE QString columnName(int column) const;
    Q_INVOKABLE void copyColumnName(int column) const; // to the clipboard
    Q_INVOKABLE int columnOf(const QString &name) const; // -1 when hidden or absent

    QVariantMap columnState() const;
    void setColumnState(const QVariantMap &state);
    // For the column chooser: [{ name, type, visible }] in display order, hidden ones included.
    Q_INVOKABLE QVariantList allColumns() const;
    Q_INVOKABLE void setColumnVisible(const QString &name, bool visible);
    Q_INVOKABLE void moveColumn(const QString &name, int delta); // in the full order
    // A header drag: the shown column `from` takes the place of the shown column `to`.
    Q_INVOKABLE void moveShownColumn(int from, int to);
    Q_INVOKABLE void resetColumns(); // result order, all shown

    // The cells' bounding rectangle in another format (§8 "Copy as…"): "tsvHeader", "csv",
    // "json", "markdown", "insert" (needs `dialect` and the quoted `table`), "inList" (the first
    // column's distinct values: <col> IN (…)). NULL: empty (TSV/CSV), null (JSON), NULL (SQL).
    QString formatAs(const QModelIndexList &indexes, const QString &format,
                     const IDialect *dialect = nullptr, const QString &table = {}) const;

    // TSV of the cells' bounding rectangle, rows and columns in order; NULL as empty (§8).
    Q_INVOKABLE QString copyText(const QModelIndexList &indexes) const;
    // copyText() to the clipboard.
    Q_INVOKABLE void copy(const QModelIndexList &indexes) const;
    // { count, numeric, sum, avg, min, max } over the cells; numeric only when every non-NULL
    // cell is a number.
    Q_INVOKABLE QVariantMap stats(const QModelIndexList &indexes) const;
    // Characters a column needs, sampled from its name, type and first rows.
    Q_INVOKABLE int widthHint(int column) const;

signals:
    void layoutReset();
    void rowsChanged();
    void columnStateChanged();
    void editingChanged();
    void changesChanged();

private:
    int source(int column) const { return m_view.value(column, -1); }
    // Rows and shown columns of the cells' bounding rectangle (gaps included).
    void bounds(const QModelIndexList &indexes, QList<int> *rows, QList<int> *columns,
                QSet<std::pair<int, int>> *chosen) const;
    void applyColumnState(); // m_order / m_hidden → m_view, inside a model reset

    struct RowEdit
    {
        QHash<int, Value> values; // source column → staged value
        bool inserted = false;
        bool deleted = false;

        bool operator==(const RowEdit &) const = default;
    };
    struct EditState
    {
        QMap<int, RowEdit> rows; // by row
        int inserted = 0; // inserted rows, at the end
    };
    const Value &sourceValue(int row, int src) const;
    const Value &originalValue(int row, int src) const;
    bool sourceEditable(int row, int src) const;
    bool sourceNullable(int src) const;
    QString sourceInputError(int src, const QString &text) const;
    // Equal for the database: the same value, or text the original value prints as.
    static bool sameValue(const Value &staged, const Value &original);
    // An unset cell of an inserted row: left to the column default.
    bool isDefaultCell(int row, int src) const;
    QList<int> rowsOf(const QModelIndexList &indexes) const; // distinct, ascending
    void snapshot(); // before a change: for undo
    void restore(const EditState &state);
    void removeInsertedRow(int row);
    void stageValue(int row, int src, const Value &value);
    void changed(int firstRow, int lastRow); // dataChanged + header + changesChanged

    QList<ColumnInfo> m_columns;
    QStringList m_families; // familyOf() of each of m_columns
    QList<int> m_view; // shown column → source column
    QStringList m_order; // every name, in display order
    QSet<QString> m_hidden;
    QList<bool> m_primaryKey;
    QList<Value> m_cells; // row-major: the result's rows, then one null row per inserted row
    qint64 m_firstRowNumber = 1;
    void setTables(const QList<EditTable> &tables, const QHash<int, EditColumn> &columns,
                   const QHash<int, QString> &lockReasons, bool wholeTable);
    int tableOf(int src) const; // the edit table a source column belongs to, -1: none
    QString tableColumnName(int src) const;

    QList<EditTable> m_tables;
    bool m_wholeTable = false; // setEditing(): every column is the one table's
    QHash<int, QString> m_lockReasons;
    QHash<int, EditColumn> m_editColumns;
    QMap<int, RowEdit> m_edits;
    int m_inserted = 0;
    QList<EditState> m_undo;
    QList<EditState> m_redo;
    QHash<int, QString> m_rowErrors;
};

} // namespace owl::app
