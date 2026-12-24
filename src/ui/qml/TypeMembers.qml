// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// A type's list in its object editor (specs/database-objects.md §3.5, decision 262), with a side
// panel for the selected entry: an enum's values (`list` "values"), a domain's checks ("checks")
// or a composite type's attributes ("attributes"). Each entry keeps `origin`, its name as read,
// so a renamed one is told from a new one. The list is set whole through ObjectEditor.set() with
// every edit; what PostgreSQL can't do (remove an enum's value, reorder what exists) is refused
// by the preview.
RowLayout {
    id: root

    required property ObjectEditor editor
    property string list
    readonly property bool editable: editor.lockReason === "" && !editor.handEdited &&
                                     !editor.applying
    readonly property bool isEnum: list === "values"
    readonly property bool isDomain: list === "checks"
    readonly property var rows: editor.values[list] ?? []
    readonly property var originalRows: editor.original[list] ?? []
    readonly property var rowStates: rows.map(r => root.stateOf(r))
    property alias currentRow: entries.currentRow

    spacing: 0

    function same(a: var, b: var): bool {
        return a.name === b.name && (a.type ?? "") === (b.type ?? "") && (a.collation ?? "") === (
                    b.collation ?? "") && (a.expression ?? "") === (b.expression ?? "");
    }

    // "new" (not on the server yet), "edited" or "".
    function stateOf(row: var): string {
        if ((row.origin ?? "") === "")
            return "new";
        const was = root.originalRows.find(o => o.name === row.origin);
        return was && root.same(row, was) ? "" : "edited";
    }

    function store(list: var) {
        root.editor.set(root.list, list);
    }

    function copy(): var {
        return root.rows.map(r => Object.assign({}, r));
    }

    // A new entry: an enum's value after the selected one, the others at the end (a
    // composite's new attributes go after the existing ones).
    function addEntry(): int {
        const list = root.copy();
        const names = list.map(r => r.name);
        const stem = root.isEnum ? "value" : root.isDomain ? "check" : "attribute";
        let name = stem + (list.length + 1);
        for (let n = list.length + 2; names.includes(name); ++n)
            name = stem + n;
        const entry = {
            name: name,
            type: root.list === "attributes" ? "text" : "",
            collation: "",
            expression: root.isDomain ? "VALUE IS NOT NULL" : "",
            origin: ""
        };
        const at = root.isEnum && root.currentRow >= 0 ? root.currentRow + 1 : list.length;
        list.splice(at, 0, entry);
        root.store(list);
        return at;
    }

    function removeEntry(row: int) {
        const list = root.copy();
        if (row < 0 || row >= list.length)
            return;
        list.splice(row, 1);
        root.store(list);
    }

    function moveEntry(row: int, by: int) {
        const list = root.copy();
        const to = row + by;
        if (row < 0 || to < 0 || to >= list.length)
            return;
        const moved = list.splice(row, 1)[0];
        list.splice(to, 0, moved);
        root.store(list);
        root.currentRow = to;
    }

    // An entry as read again; a new one goes.
    function revertEntry(row: int) {
        const list = root.copy();
        const origin = list[row]?.origin ?? "";
        const was = root.originalRows.find(o => o.name === origin);
        if (origin === "" || !was) {
            root.removeEntry(row);
            root.currentRow = Math.min(row, root.rows.length - 1);
            return;
        }
        list[row] = Object.assign({}, was);
        root.store(list);
    }

    function setValue(row: int, field: string, value: var) {
        const list = root.copy();
        if (row < 0 || row >= list.length)
            return;
        list[row][field] = typeof value === "string" ? value.trim() : value;
        root.store(list);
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
                objectName: "typeAddMember"
                small: true
                icon.name: "plus"
                text: root.isEnum ? qsTr("Value") : root.isDomain ? qsTr("Check") : qsTr(
                                                                        "Attribute")

                enabled: root.editable
                onClicked: root.currentRow = root.addEntry()
            }

            Button {
                objectName: "typeRemoveMember"
                small: true
                text: qsTr("Remove")
                // An enum's values stay: PostgreSQL can't remove one.
                enabled: root.editable && root.currentRow >= 0 && root.currentRow
                         < root.rows.length && !(root.isEnum && (root.rows[root.currentRow].origin
                                                                 ?? "") !== "")
                onClicked: {
                    const row = root.currentRow;
                    root.removeEntry(row);
                    root.currentRow = Math.min(row, root.rows.length - 1);
                }
            }

            ToolButton {
                objectName: "typeMemberUp"
                icon.name: "chevron-up"
                visible: !root.isDomain
                enabled: root.editable && root.currentRow > 0
                ToolTip.text: qsTr("Move up")
                onClicked: root.moveEntry(root.currentRow, -1)
            }

            ToolButton {
                objectName: "typeMemberDown"
                icon.name: "chevron-down"
                visible: !root.isDomain
                enabled: root.editable && root.currentRow >= 0 && root.currentRow
                         < root.rows.length - 1
                ToolTip.text: qsTr("Move down")
                onClicked: root.moveEntry(root.currentRow, 1)
            }

            Label {
                Layout.fillWidth: true
                text: root.isEnum ? qsTr("PostgreSQL can't remove or reorder values.") :
                                    root.isDomain ? qsTr(
                                                        "A changed check is dropped and added again.") :
                                                    qsTr("New attributes go last.")
                font: Theme.font.uiSmall
                color: Theme.color.textMuted
                elide: Text.ElideRight
                horizontalAlignment: Text.AlignRight
            }
        }

        StructureList {
            id: entries

            objectName: "typeMembers"
            Layout.fillWidth: true
            Layout.fillHeight: true
            numbered: true
            emptyText: root.editor.loaded ? (root.isEnum ? qsTr("No values") : root.isDomain ? qsTr(
                                                                                                   "No checks") :
                                                                                               qsTr("No attributes")) :
                                            ""
            language: "sql:" + root.editor.driverId
            rowStates: root.rowStates
            columns: root.isEnum ? [
                                       {
                                           title: qsTr("Label"),
                                           width: 0
                                       }
                                   ] : root.isDomain ? [
                                                           {
                                                               title: qsTr("Name"),
                                                               width: 240
                                                           },
                                                           {
                                                               title: qsTr("Check"),
                                                               width: 0,
                                                               mono: true
                                                           }
                                                       ] : [
                                                           {
                                                               title: qsTr("Name"),
                                                               width: 220
                                                           },
                                                           {
                                                               title: qsTr("Type"),
                                                               width: 220,
                                                               mono: true
                                                           },
                                                           {
                                                               title: qsTr("Collation"),
                                                               width: 0,
                                                               muted: true
                                                           }
                                                       ]
            rows: root.rows.map(r => root.isEnum ? [r.name] : root.isDomain ? [r.name,
                                                                               {
                                                                                   text: r.expression,
                                                                                   sql: true
                                                                               }
                                                                              ] : [r.name, r.type,
                                                                                   r.collation])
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

        objectName: "typeMemberPanel"
        Layout.preferredWidth: Math.max(300, Math.round(root.width / 3))
        Layout.fillHeight: true
        visible: root.editable && item !== null
        row: root.currentRow
        item: root.rows[root.currentRow] ? Object.assign({
                                                             state: root.rowStates[root.currentRow]
                                                         }, root.rows[root.currentRow]) : null
        language: "sql:" + root.editor.driverId
        title: root.isEnum ? qsTr("Value") : root.isDomain ? qsTr("Check") : qsTr("Attribute")
        fields: [
            {
                field: "name",
                label: root.isEnum ? qsTr("Label") : qsTr("Name"),
                kind: "text",
                name: "typeMemberName",
                placeholder: root.isDomain ? qsTr("Named by the server") : ""
            },
            {
                field: "expression",
                label: qsTr("Check"),
                kind: "sql",
                name: "typeMemberExpression",
                visible: root.isDomain
            },
            {
                field: "type",
                label: qsTr("Type"),
                kind: "choice",
                choices: root.editor.types,
                name: "typeMemberType",
                visible: root.list === "attributes"
            },
            {
                field: "collation",
                label: qsTr("Collation"),
                kind: "text",
                name: "typeMemberCollation",
                placeholder: qsTr("The type's own"),
                visible: root.list === "attributes"
            }
        ]
        note: root.isDomain ? qsTr("VALUE stands for the value being checked.") : root.list
                              === "attributes" ? qsTr(
                                                     "An attribute's type can't change while a column uses the type.") :
                                                 ""
        onEdited: (row, field, value) => root.setValue(row, field, value)
        onRevertRequested: row => root.revertEntry(row)
    }
}
