// SPDX-License-Identifier: GPL-3.0-or-later
// Editing query results (specs/data-grid.md §5.1 rule 2): which columns can change, in which
// table, by which key; and the model's changes for several tables.
#include "resultediting.h"
#include "resultmodel.h"

#include <QTest>

using namespace Qt::StringLiterals;
using namespace owl;
using namespace owl::app;

namespace {

ColumnInfo column(const QString &name, const QString &table = {}, const QString &tableColumn = {})
{
    ColumnInfo c;
    c.name = name;
    c.kind = ValueKind::Text;
    c.schema = table.isEmpty() ? QString() : u"public"_s;
    c.table = table;
    c.tableColumn = tableColumn.isEmpty() && !table.isEmpty() ? name : tableColumn;
    return c;
}

ColumnDef def(const QString &name, bool nullable = true)
{
    ColumnDef c;
    c.name = name;
    c.nullable = nullable;
    return c;
}

ResultEditing::BaseTable base(const QString &name, std::optional<TableDef> table)
{
    const ObjectPath path = ObjectPath{}
                                .child({.kind = kind::Database, .name = u"db"_s, .oid = {}})
                                .child({.kind = kind::Schema, .name = u"public"_s, .oid = {}})
                                .child({.kind = kind::Table, .name = name, .oid = {}});
    return {.schema = u"public"_s, .name = name, .path = path, .def = std::move(table)};
}

TableDef users()
{
    TableDef t;
    t.name = u"users"_s;
    t.schema = u"public"_s;
    t.kind = QString(kind::Table);
    t.columns = {def(u"id"_s, false), def(u"name"_s), def(u"email"_s)};
    t.primaryKey = {u"id"_s};
    return t;
}

TableDef orders()
{
    TableDef t;
    t.name = u"orders"_s;
    t.schema = u"public"_s;
    t.kind = QString(kind::Table);
    t.columns = {def(u"no"_s, false), def(u"user_id"_s), def(u"total"_s)};
    ColumnDef doubled = def(u"doubled"_s);
    doubled.generatedExpr = u"total * 2"_s;
    t.columns << doubled;
    t.uniques = {ConstraintDef{.name = u"orders_no"_s, .columns = {u"no"_s}, .expression = {}}};
    return t;
}

RowBatch rows(const QList<QStringList> &cells)
{
    RowBatch b;
    b.columnCount = cells.isEmpty() ? 0 : cells.first().size();
    for (const QStringList &row : cells) {
        for (const QString &v : row)
            b.cells << Value::text(v);
    }
    return b;
}

} // namespace

class TestResultEditing : public QObject
{
    Q_OBJECT

private slots:
    void rowKey()
    {
        QCOMPARE(ResultEditing::rowKeyOf(users()), QStringList{u"id"_s});
        QCOMPARE(ResultEditing::rowKeyOf(orders()), QStringList{u"no"_s}); // unique, NOT NULL
        TableDef loose = orders();
        loose.columns[0].nullable = true;
        QVERIFY(ResultEditing::rowKeyOf(loose).isEmpty());
    }

    void plansAJoin()
    {
        // SELECT u.id, u.name, o.no, o.total, o.doubled, u.name AS again, upper(u.email)
        const QList<ColumnInfo> columns{column(u"id"_s, u"users"_s),
                                        column(u"name"_s, u"users"_s),
                                        column(u"no"_s, u"orders"_s),
                                        column(u"total"_s, u"orders"_s),
                                        column(u"doubled"_s, u"orders"_s),
                                        column(u"again"_s, u"users"_s, u"name"_s),
                                        column(u"upper"_s)};
        const ResultEditing::Plan plan = ResultEditing::plan(
            columns, {base(u"users"_s, users()), base(u"orders"_s, orders())});
        QCOMPARE(plan.tables.size(), 2);
        QCOMPARE(plan.tables.at(0).key, QList<int>{0});
        QCOMPARE(plan.tables.at(0).columns.keys().size(), 2); // id, name: not `again`
        QCOMPARE(plan.tables.at(1).key, QList<int>{2});
        QCOMPARE(plan.tables.at(1).columns.value(3), u"total"_s);
        QVERIFY(plan.columns.value(4).readOnly); // generated
        QVERIFY(plan.lockReasons.contains(4));
        QVERIFY(plan.lockReasons.contains(5)); // shown twice
        QVERIFY(plan.lockReasons.contains(6)); // an expression
        QVERIFY(!plan.lockReasons.contains(1));
        QVERIFY(plan.columns.value(0).noCopy);
    }

    void locksTablesWithoutTheirKey()
    {
        // SELECT o.total, u.id, u.name: the orders key is missing; a view; an unreadable table.
        TableDef view = users();
        view.name = u"v"_s;
        view.kind = QString(kind::View);
        const QList<ColumnInfo> columns{column(u"total"_s, u"orders"_s),
                                        column(u"id"_s, u"users"_s), column(u"name"_s, u"users"_s),
                                        column(u"id"_s, u"v"_s), column(u"x"_s, u"gone"_s)};
        const ResultEditing::Plan plan
            = ResultEditing::plan(columns,
                                  {base(u"orders"_s, orders()), base(u"users"_s, users()),
                                   base(u"v"_s, view), base(u"gone"_s, std::nullopt)});
        QCOMPARE(plan.tables.size(), 1);
        QCOMPARE(plan.tables.first().path.parts.last().name, u"users"_s);
        QVERIFY(plan.lockReasons.value(0).contains(u"no"_s)); // names the missing key
        QVERIFY(plan.lockReasons.contains(3));
        QVERIFY(plan.lockReasons.contains(4));
    }

    void modelChangesPerTable()
    {
        const QList<ColumnInfo> columns{column(u"id"_s, u"users"_s), column(u"name"_s, u"users"_s),
                                        column(u"no"_s, u"orders"_s),
                                        column(u"total"_s, u"orders"_s), column(u"upper"_s)};
        const ResultEditing::Plan plan = ResultEditing::plan(
            columns, {base(u"users"_s, users()), base(u"orders"_s, orders())});
        ResultModel model;
        model.reset(columns);
        model.append(rows({{u"1"_s, u"ann"_s, u"A1"_s, u"10"_s, u"ANN"_s},
                           {u"2"_s, u"bob"_s, u"A2"_s, u"20"_s, u"BOB"_s}}));
        model.setEditTables(plan.tables, plan.columns, plan.lockReasons);
        QVERIFY(model.isEditable());
        QVERIFY(!model.canInsert());
        QVERIFY(!model.canDelete());
        QCOMPARE(model.insertRow(), -1);
        QVERIFY(!model.isCellEditable(0, 4));
        QVERIFY(
            !model.headerData(4, Qt::Horizontal, ResultModel::LockReasonRole).toString().isEmpty());
        QVERIFY(
            model.headerData(1, Qt::Horizontal, ResultModel::LockReasonRole).toString().isEmpty());

        QVERIFY(model.setText(0, 1, u"anna"_s));
        QVERIFY(model.setText(0, 3, u"11"_s));
        QVERIFY(model.setText(1, 3, u"21"_s));
        QList<int> changedRows;
        const QList<RowChange> changes = model.changes({}, &changedRows);
        QCOMPARE(changes.size(), 3);
        QCOMPARE(changedRows, (QList<int>{0, 0, 1}));
        QCOMPARE(changes.at(0).table.parts.last().name, u"users"_s);
        QCOMPARE(changes.at(0).key.first().first, u"id"_s);
        QCOMPARE(changes.at(0).values.size(), 1);
        QCOMPARE(changes.at(0).values.first().first, u"name"_s);
        QCOMPARE(changes.at(1).table.parts.last().name, u"orders"_s);
        QCOMPARE(changes.at(1).key.first(), (RowChange::Column{u"no"_s, Value::text(u"A1"_s)}));

        model.acceptChanges();
        QCOMPARE(model.changeCount(), 0);
        QVERIFY(!model.canUndo());
        QCOMPARE(model.index(0, 1).data().toString(), u"anna"_s);
        QVERIFY(model.changes({}).isEmpty());
    }

    void acceptRemovesDeletedRows()
    {
        const QList<ColumnInfo> columns{column(u"id"_s, u"users"_s), column(u"name"_s, u"users"_s)};
        const ResultEditing::Plan plan = ResultEditing::plan(columns, {base(u"users"_s, users())});
        ResultModel model;
        model.reset(columns);
        model.append(rows({{u"1"_s, u"ann"_s}, {u"2"_s, u"bob"_s}, {u"3"_s, u"cy"_s}}));
        model.setEditTables(plan.tables, plan.columns, plan.lockReasons);
        QVERIFY(model.canDelete());
        model.deleteRows({model.index(0, 0), model.index(2, 0)});
        QVERIFY(model.setText(1, 1, u"bo"_s));
        const QList<RowChange> changes = model.changes({});
        QCOMPARE(changes.size(), 3);
        QCOMPARE(changes.at(0).kind, RowChange::Kind::Delete);
        QCOMPARE(changes.at(1).kind, RowChange::Kind::Update);
        model.acceptChanges();
        QCOMPARE(model.rowCount(), 1);
        QCOMPARE(model.index(0, 0).data().toString(), u"2"_s);
        QCOMPARE(model.index(0, 1).data().toString(), u"bo"_s);
    }

    void tableBrowsingStillWholeTable()
    {
        const QList<ColumnInfo> columns{column(u"id"_s), column(u"name"_s)};
        ResultModel model;
        model.reset(columns);
        model.append(rows({{u"1"_s, u"ann"_s}}));
        model.setEditing({0});
        QVERIFY(model.canInsert());
        QVERIFY(model.canDelete());
        QVERIFY(model.isCellEditable(0, 1));
        QVERIFY(model.setText(0, 1, u"x"_s));
        const ObjectPath table
            = ObjectPath{}.child({.kind = kind::Table, .name = u"users"_s, .oid = {}});
        const QList<RowChange> changes = model.changes(table);
        QCOMPARE(changes.size(), 1);
        QCOMPARE(changes.first().table, table);
    }
};

QTEST_GUILESS_MAIN(TestResultEditing)
#include "tst_result_editing.moc"
