// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// A function's or procedure's Arguments tab (specs/database-objects.md §3.2, decision 258): the
// arguments in order — mode, name, type, default — with a side panel for the selected one, and
// on PostgreSQL the columns a function returns as a table, as rows of mode Table (how
// PostgreSQL itself keeps them). The list is set whole through ObjectEditor.set("arguments")
// and set("returnsTable") with every edit.
RowLayout {
    id: root

    required property ObjectEditor editor
    readonly property bool editable: editor.lockReason === "" && !editor.handEdited &&
                                     !editor.applying
    readonly property bool postgres: editor.features.routineOptions ?? false
    readonly property bool isFunction: editor.kind === "function"
    // Arguments, then the returned table's columns (mode "TABLE").
    readonly property var rows: root.combined(editor.values)
    readonly property var originalRows: root.combined(editor.original)
    readonly property var modes: !postgres ? (isFunction ? ["IN"] : ["IN", "OUT", "INOUT"]) :
                                             isFunction ? ["IN", "OUT", "INOUT", "VARIADIC",
                                                           "TABLE"] : ["IN", "OUT", "INOUT"]
    property alias currentRow: list.currentRow

    spacing: 0

    function combined(values: var): var {
        const args = (values.arguments ?? []).map(a => ({
            mode: a.mode,
            name: a.name,
            type: a.type,
            defaultValue: a.defaultValue ?? ""
        }));
        const table = (values.returnsTable ?? []).map(c => ({
            mode: "TABLE",
            name: c.name,
            type: c.type,
            defaultValue: ""
        }));
        return args.concat(table);
    }

    function same(a: var, b: var): bool {
        return a !== undefined && b !== undefined && a.mode === b.mode && a.name === b.name
                && a.type === b.type && a.defaultValue === b.defaultValue;
    }

    // Splits the list back into arguments and the returned table and sets what changed. A
    // table's columns go after the arguments.
    function store(list: var) {
        const args = list.filter(r => r.mode !== "TABLE").map(r => ({
            mode: r.mode,
            name: r.name,
            type: r.type,
            defaultValue: r.defaultValue
        }));
        const table = list.filter(r => r.mode === "TABLE").map(r => ({
            name: r.name,
            type: r.type
        }));
        if (JSON.stringify(args) !== JSON.stringify(root.combined({
                                                                      arguments:
                                                                      root.editor.values.arguments
                                                                  })))
            root.editor.set("arguments", args);
        if (JSON.stringify(table) !== JSON.stringify(root.editor.values.returnsTable ?? [])) {
            if (table.length > 0 && (root.editor.values.returnType ?? "") !== "")
                root.editor.set("returnType", "");
            root.editor.set("returnsTable", table);
        }
    }

    // The order kept: arguments first, the table's columns after them.
    function ordered(list: var): var {
        return list.filter(r => r.mode !== "TABLE").concat(list.filter(r => r.mode === "TABLE"));
    }

    function addArgument() {
        const list = root.rows.slice();
        const names = list.map(r => r.name.toLowerCase());
        let name = "arg" + (list.length + 1);
        for (let n = list.length + 2; names.includes(name); ++n)
            name = "arg" + n;
        const at = list.filter(r => r.mode !== "TABLE").length;
        list.splice(at, 0, {
                        mode: "IN",
                        name: name,
                        type: root.postgres ? "integer" : "INT",
                        defaultValue: ""
                    });
        root.store(list);
        return at;
    }

    function removeArgument(row: int) {
        const list = root.rows.slice();
        if (row < 0 || row >= list.length)
            return;
        list.splice(row, 1);
        root.store(list);
    }

    function moveArgument(row: int, by: int) {
        const list = root.rows.slice();
        const to = row + by;
        if (row < 0 || to < 0 || to >= list.length || (list[row].mode === "TABLE") !== (list[to].mode
                                                                                        === "TABLE"))
            return;
        const moved = list.splice(row, 1)[0];
        list.splice(to, 0, moved);
        root.store(list);
        root.currentRow = to;
    }

    function setValue(row: int, field: string, value: var) {
        const list = root.rows.map(r => Object.assign({}, r));
        if (row < 0 || row >= list.length)
            return;
        list[row][field] = typeof value === "string" ? value.trim() : value;
        if (field === "mode" && value === "TABLE")
            list[row].defaultValue = "";
        root.store(root.ordered(list));
    }

    ColumnLayout {
        Layout.fillWidth: true
        Layout.fillHeight: true
        spacing: 0

        RowLayout {
            Layout.fillWidth: true
            Layout.margins: Theme.space.s
            spacing: Theme.space.s

            Button {
                objectName: "routineAddArgument"
                small: true
                icon.name: "plus"
                text: qsTr("Argument")
                enabled: root.editable
                onClicked: root.currentRow = root.addArgument()
            }

            Button {
                objectName: "routineRemoveArgument"
                small: true
                text: qsTr("Remove")
                enabled: root.editable && root.currentRow >= 0 && root.currentRow < root.rows.length
                onClicked: {
                    const row = root.currentRow;
                    root.removeArgument(row);
                    root.currentRow = Math.min(row, root.rows.length - 1);
                }
            }

            ToolButton {
                objectName: "routineArgumentUp"
                icon.name: "chevron-up"
                enabled: root.editable && root.currentRow > 0
                ToolTip.text: qsTr("Move up")
                onClicked: root.moveArgument(root.currentRow, -1)
            }

            ToolButton {
                objectName: "routineArgumentDown"
                icon.name: "chevron-down"
                enabled: root.editable && root.currentRow >= 0 && root.currentRow
                         < root.rows.length - 1
                ToolTip.text: qsTr("Move down")
                onClicked: root.moveArgument(root.currentRow, 1)
            }

            Label {
                Layout.fillWidth: true
                text: root.postgres ? qsTr(
                                          "A new argument list drops the function and creates it again.") :
                                      qsTr("Any change drops the routine and creates it again.")
                font: Theme.font.uiSmall
                color: Theme.color.textMuted
                elide: Text.ElideRight
                horizontalAlignment: Text.AlignRight
            }
        }

        StructureList {
            id: list

            objectName: "routineArguments"
            Layout.fillWidth: true
            Layout.fillHeight: true
            numbered: true
            emptyText: root.editor.loaded ? qsTr("No arguments") : ""
            language: "sql:" + root.editor.driverId
            rowStates: root.rows.map((r, i) => i >= root.originalRows.length ? "new" : root.same(r,
                                                                                                 root.originalRows[i])
                                                                               ? "" : "edited")
            columns: root.postgres ? [
                                         {
                                             title: qsTr("Mode"),
                                             width: 90,
                                             muted: true
                                         },
                                         {
                                             title: qsTr("Name"),
                                             width: 200
                                         },
                                         {
                                             title: qsTr("Type"),
                                             width: 200,
                                             mono: true
                                         },
                                         {
                                             title: qsTr("Default"),
                                             width: 0,
                                             mono: true
                                         }
                                     ] : [
                                         {
                                             title: qsTr("Mode"),
                                             width: 90,
                                             muted: true
                                         },
                                         {
                                             title: qsTr("Name"),
                                             width: 200
                                         },
                                         {
                                             title: qsTr("Type"),
                                             width: 0,
                                             mono: true
                                         }
                                     ]
            rows: root.rows.map(r => root.postgres ? [r.mode, r.name, r.type,
                                                      {
                                                          text: r.defaultValue,
                                                          sql: true
                                                      }
                                                     ] : [r.mode, r.name, r.type])
        }
    }

    Rectangle {
        Layout.fillHeight: true
        implicitWidth: 1
        visible: panel.visible
        color: Theme.color.borderDefault
    }

    StructurePanel {
        id: panel

        objectName: "routineArgumentPanel"
        Layout.preferredWidth: Math.max(300, Math.round(root.width / 3))
        Layout.fillHeight: true
        visible: root.editable && item !== null
        row: root.currentRow
        item: root.rows[root.currentRow] ?? null
        language: "sql:" + root.editor.driverId
        title: item?.mode === "TABLE" ? qsTr("Returned column") : qsTr("Argument")
        revertText: qsTr("Remove")
        fields: [
            {
                field: "mode",
                label: qsTr("Mode"),
                kind: "combo",
                options: root.modes,
                name: "routineArgumentMode"
            },
            {
                field: "name",
                label: qsTr("Name"),
                kind: "text",
                name: "routineArgumentName"
            },
            {
                field: "type",
                label: qsTr("Type"),
                kind: "choice",
                choices: root.editor.types,
                name: "routineArgumentType"
            },
            {
                field: "defaultValue",
                label: qsTr("Default"),
                kind: "sql",
                name: "routineArgumentDefault",
                visible: root.postgres,
                enabled: panel.item?.mode !== "TABLE" && panel.item?.mode !== "OUT"
            }
        ]
        note: item?.mode === "TABLE" ? qsTr("A column of the table the function returns.") : ""
        onEdited: (row, field, value) => root.setValue(row, field, value)
        onRevertRequested: row => {
            root.removeArgument(row);
            root.currentRow = Math.min(row, root.rows.length - 1);
        }
    }
}
