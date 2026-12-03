// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "owl/core/resultset.h"

#include <QAbstractTableModel>
#include <QModelIndexList>
#include <QQmlEngine>
#include <QSet>

namespace owl {
class IDialect;
}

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
    // Column order and visibility, by name: { order: [all names], hidden: [names] }. Kept across
    // resets (pages, reloads) and applied to whichever of the names a result has.
    Q_PROPERTY(QVariantMap columnState READ columnState WRITE setColumnState NOTIFY
                   columnStateChanged FINAL)

public:
    enum Role : quint16 {
        IsNullRole = Qt::UserRole + 1,
        IsTruncatedRole,
        CategoryRole, // "text" | "number" | "boolean" | "date" | "json" | "binary"
        AlignRightRole,
        FamilyRole, // colour family, see familyOf()
        // Header (headerData) roles
        TypeRole, // horizontal: the column's native type
        PrimaryKeyRole, // horizontal: part of the primary key
    };

    explicit ResultModel(QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = {}) const override;
    int columnCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QVariant headerData(int section, Qt::Orientation orientation, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    int rows() const { return rowCount(); }
    int columns() const { return columnCount(); }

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
    const ColumnInfo &columnInfo(int column) const;
    // "text", "number", "boolean", "date", "json" or "binary" (CategoryRole).
    static QString categoryOf(ValueKind kind);
    // The family a column's values are coloured by (FamilyRole, design-system.md §3.5):
    // "integer", "real", "text", "binary", "datetime", "spatial", "boolean", "json", "uuid",
    // "network" or "other". Cells of an "other" column without a declared type use their value's.
    static QString familyOf(const ColumnInfo &column);
    const Value &value(int row, int column) const;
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

private:
    int source(int column) const { return m_view.value(column, -1); }
    // Rows and shown columns of the cells' bounding rectangle (gaps included).
    void bounds(const QModelIndexList &indexes, QList<int> *rows, QList<int> *columns,
                QSet<std::pair<int, int>> *chosen) const;
    void applyColumnState(); // m_order / m_hidden → m_view, inside a model reset

    QList<ColumnInfo> m_columns;
    QStringList m_families; // familyOf() of each of m_columns
    QList<int> m_view; // shown column → source column
    QStringList m_order; // every name, in display order
    QSet<QString> m_hidden;
    QList<bool> m_primaryKey;
    QList<Value> m_cells; // row-major
    qint64 m_firstRowNumber = 1;
};

} // namespace owl::app
