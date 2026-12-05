// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// A table's or view's structure in its own workspace tab (decision 212): columns, indexes and
// keys, foreign keys, checks, triggers and the CREATE text, read from the catalog. Opened from
// the data tab's Structure button, the tree's context menu or F4. Tables on engines that support
// it are edited here: columns, the table's name and comment are staged, previewed as SQL and
// applied together.
Rectangle {
    id: root

    required property string sessionId
    required property var path

    readonly property bool isView: ["view", "matview"].includes(structure.table.kind ?? "")
    readonly property alias structure: structure
    readonly property bool editable: structure.lockReason === ""
    readonly property int changeCount: structure.changeCount
    readonly property bool isProd: Sessions.info(sessionId).level === "prod"
    // The selected column as edited (see TableStructure.columns).
    readonly property var column: structure.columns[columnsList.currentRow] ?? null

    // The data tab of the same object; the CREATE text in a new query tab.
    signal openData
    signal openInQuery(string sql)
    // Apply was asked for: Main checks the data tab has no staged row edits, then calls
    // confirmApply(). `applied`: done; `path` is the table's path now (a rename changes it).
    signal applyRequested
    signal applied(var path)

    // On production the SQL is confirmed first (a tick when it drops something); elsewhere only
    // destructive changes ask (decision 212).
    function confirmApply() {
        if (structure.statements.length === 0 || structure.applying)
            return;
        if (root.isProd || structure.destructive.length > 0) {
            applyTick.checked = false;
            applyDialog.open();
        } else {
            structure.apply();
        }
    }

    readonly property var fkActions: ["NO ACTION", "RESTRICT", "CASCADE", "SET NULL", "SET DEFAULT"]

    // A section the engine edits (decision 214): "indexes", "foreignKeys", "checks".
    function sectionEditable(section: string): bool {
        const features = structure.editFeatures;
        return root.editable && (section === "indexes" ? features.keys : section === "foreignKeys"
                                                         ? features.foreignKeys : features.checks);
    }

    // The fields of a key or index: primary and unique keys have columns only; MySQL's primary
    // key is always PRIMARY; WHERE is PostgreSQL's.
    function keyFields(item: var): var {
        if (!item)
            return [];
        const mysql = structure.driverId === "mysql";
        const fields = [
                  {
                      field: "name",
                      label: qsTr("Name"),
                      kind: "text",
                      enabled: !(item.kind === "primary" && mysql) && !item.locked
                  },
                  {
                      field: "columns",
                      label: qsTr("Columns"),
                      kind: "code",
                      placeholder: item.kind === "index" ? "email, lower(name)" : "id",
                      enabled: !item.locked
                  }
              ];
        if (item.kind === "index") {
            fields.push({
                            field: "unique",
                            label: qsTr("Unique"),
                            kind: "check",
                            enabled: !item.locked
                        });
            if (structure.driverId !== "sqlite") // SQLite has one kind of index
                fields.push({
                                field: "method",
                                label: qsTr("Method"),
                                kind: "code",
                                placeholder: mysql ? "BTREE, HASH, FULLTEXT, SPATIAL" :
                                                     "btree, hash, gin, gist…",
                                enabled: !item.locked
                            });
            if (!mysql)
                fields.push({
                                field: "predicate",
                                label: qsTr("Where (partial index)"),
                                kind: "code",
                                enabled: !item.locked
                            });
        }
        return fields;
    }

    function itemNote(item: var, hint: string): string {
        if (!item)
            return "";
        if (item.goesWith)
            return qsTr("Goes with column “%1”, which is removed.").arg(item.goesWith);
        if (item.locked)
            return qsTr(
                        "The server doesn't report this index's expression: it can be removed, not changed.");
        return hint;
    }

    function previewSql(): string {
        return structure.statements.length > 0 ? structure.statements.join(";\n\n") + ";" : "";
    }

    // A field of the column the editor was opened on (the selection may have moved since).
    function commitColumn(row: int, field: string, value: var) {
        const c = structure.columns[row];
        if (c && c[field] !== value)
            structure.setColumnValue(row, field, value);
    }

    function sectionTitle(title: string, count: int): string {
        return count > 0 ? "%1 %2".arg(title).arg(count) : title;
    }

    function joined(list: var): string {
        return (list ?? []).join(", ");
    }

    // A default that is a plain value ("0", "'abc'", "'{}'::jsonb", true, NULL) rather than an
    // expression: shown in the type's color; expressions are highlighted as SQL.
    function isLiteral(expr: string): bool {
        const number = String.raw`-?\d+(\.\d+)?([eE][-+]?\d+)?`;
        const quoted = String.raw`[bx]?'([^']|'')*'`;
        const cast = String.raw`(::[\w ."]+(\(\d+(,\s*\d+)?\))?(\[\])?)?`;
        const literal = new RegExp(String.raw`^\(*(${number}|${quoted}|true|false|null)\)*${cast}$`,
                                   "i");
        return literal.test(expr.trim());
    }

    // Key marks (a key and "PK", "PK2" in a composite key; a link and "FK"), name, type in its
    // family's color, null, default, comment.
    function columnRows(columns: var, indexes: var): var {
        const primary = indexes.find(i => i.kind === "primary");
        const composite = (primary?.columns?.length ?? 0) > 1;
        return columns.map(c => {
            const marks = [];
            if (c.primaryKey > 0)
                marks.push({
                               icon: "key",
                               iconColor: root.iconColor("key"),
                               text: composite ? "PK" + c.primaryKey : "PK"
                           });
            if (c.foreignKey)
                marks.push({
                               icon: "link",
                               iconColor: root.iconColor("link"),
                               text: "FK"
                           });
            const typeColor = typeColors.of(c.family);
            // Generated and SQL defaults highlighted, plain values in the type's color.
            let value = "";
            if (c.generatedExpr)
                value = {
                    text: c.generatedExpr,
                    sql: true
                };
            else if (c.defaultExpr && root.isLiteral(c.defaultExpr))
                value = {
                    text: c.defaultExpr,
                    color: typeColor
                };
            else if (c.defaultExpr)
                value = {
                    text: c.defaultExpr,
                    sql: true
                };
            else if (c.autoIncrement)
                value = qsTr("auto increment");
            const comment = c.comment || c.enumValues.join(", ");
            return [
                        {
                            parts: marks
                        },
                        c.name,
                        {
                            text: c.type,
                            color: typeColor
                        },
                        c.nullable ? "✓" : "", value, comment];
        });
    }

    // The icon of a key or index kind, as in the object tree.
    function indexIcon(kind: string): string {
        return kind === "primary" ? "key" : kind === "unique" ? "fingerprint" : "list-details";
    }

    function iconColor(icon: string): color {
        return Theme.color[Theme.objectColorKey(icon)] ?? Theme.color.textSecondary;
    }

    color: Theme.color.bgCanvas

    TypeColors {
        id: typeColors
    }

    TableStructure {
        id: structure

        sessionId: root.sessionId
        path: root.path
        onApplied: path => root.applied(path)
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        // Name · kind · comment, Refresh and the data tab.
        Rectangle {
            Layout.fillWidth: true
            implicitHeight: Theme.size.toolbar
            color: Theme.color.bgSurface

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: Theme.space.l
                anchors.rightMargin: Theme.space.s
                spacing: Theme.space.m

                TextField {
                    objectName: "tableNameField"
                    visible: root.editable
                    Layout.preferredWidth: 220
                    text: structure.tableName
                    font: Theme.font.title
                    placeholderText: qsTr("Table name")
                    Accessible.name: qsTr("Table name")
                    onEditingFinished: structure.tableName = text.trim()
                    // A new table starts with its name (decision 216).
                    onVisibleChanged: if (visible && structure.creating && text === "")
                                          forceActiveFocus()
                }

                Label {
                    objectName: "structureTitle"
                    visible: !root.editable
                    text: structure.loaded ? (structure.table.schema ? "%1.%2".arg(
                                                                           structure.table.schema).arg(
                                                                           structure.table.name) :
                                                                       structure.table.name) : (
                                                 root.path.length > 0 ? root.path[root.path.length
                                                                                  - 1].name : "")
                    font: Theme.font.title
                }

                Label {
                    visible: structure.loaded
                    text: root.isView ? (structure.table.kind === "matview" ? qsTr(
                                                                                  "materialized view") :
                                                                              qsTr("view")) : qsTr(
                                            "table")
                    font: Theme.font.uiSmall
                    color: Theme.color.textMuted
                }

                Label {
                    Layout.fillWidth: true
                    visible: !root.editable || !structure.editFeatures.comments
                    text: structure.table.comment ?? ""
                    color: Theme.color.textSecondary
                    elide: Text.ElideRight
                }

                TextField {
                    objectName: "tableCommentField"
                    Layout.fillWidth: true
                    visible: root.editable && structure.editFeatures.comments
                    text: structure.tableComment
                    placeholderText: qsTr("Comment")
                    Accessible.name: qsTr("Table comment")
                    onEditingFinished: structure.tableComment = text
                }

                BusyIndicator {
                    visible: structure.loading
                    running: visible
                    Layout.preferredWidth: Theme.size.iconSmall
                    Layout.preferredHeight: Theme.size.iconSmall
                }

                ToolButton {
                    icon.name: "refresh"
                    visible: !structure.creating
                    enabled: structure.connected && !structure.loading && !structure.applying
                    ToolTip.text: qsTr("Reload the structure")
                    onClicked: root.changeCount > 0 ? reloadDialog.open() : structure.reload()
                }

                ToolButton {
                    objectName: "openDataButton"
                    visible: !structure.creating
                    icon.name: "table"
                    ToolTip.text: qsTr("Open data")
                    onClicked: root.openData()
                }
            }

            Rectangle {
                anchors.bottom: parent.bottom
                width: parent.width
                height: 1
                color: Theme.color.borderDefault
            }
        }

        TabBar {
            id: sections

            objectName: "structureSections"
            Layout.fillWidth: true

            TabButton {
                width: implicitWidth
                text: root.sectionTitle(qsTr("Columns"), structure.columns.length)
            }
            TabButton {
                width: visible ? implicitWidth : 0
                visible: !root.isView
                text: root.sectionTitle(qsTr("Indexes & keys"), structure.indexes.length)
            }
            TabButton {
                width: visible ? implicitWidth : 0
                visible: !root.isView
                text: root.sectionTitle(qsTr("Foreign keys"), structure.foreignKeys.length)
            }
            TabButton {
                width: visible ? implicitWidth : 0
                visible: !root.isView
                text: root.sectionTitle(qsTr("Checks"), structure.checks.length)
            }
            TabButton {
                width: visible ? implicitWidth : 0
                visible: !root.isView
                text: root.sectionTitle(qsTr("Triggers"), structure.triggers.length)
            }
            TabButton {
                objectName: "ddlSection"
                width: implicitWidth
                text: qsTr("DDL")
            }
        }

        // Not connected / failed: what was loaded stays, with the reason above it.
        Rectangle {
            Layout.fillWidth: true
            implicitHeight: notice.implicitHeight + 2 * Theme.space.s
            visible: notice.text !== ""
            color: structure.error !== "" ? Theme.color.dangerSubtle : Theme.color.bgSunken

            Label {
                id: notice

                objectName: "structureNotice"
                anchors.fill: parent
                anchors.margins: Theme.space.s
                anchors.leftMargin: Theme.space.l
                wrapMode: Text.Wrap
                color: structure.error !== "" ? Theme.color.danger : Theme.color.textSecondary
                text: structure.error !== "" ? structure.error : !structure.connected ? qsTr(
                                                                                            "Not connected — connect the session to read the structure.") :
                                                                                        ""
            }
        }

        StackLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            currentIndex: sections.currentIndex

            RowLayout {
                spacing: 0

                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    spacing: 0

                    // + Column, remove / restore, move, revert; or why the table can't be edited.
                    RowLayout {
                        Layout.fillWidth: true
                        Layout.margins: Theme.space.s
                        visible: structure.loaded && !root.isView
                        spacing: Theme.space.s

                        Button {
                            objectName: "addColumnButton"
                            small: true
                            icon.name: "plus"
                            text: qsTr("Column")
                            visible: root.editable
                            onClicked: columnsList.currentRow = structure.addColumn(
                                           columnsList.currentRow)
                        }

                        Button {
                            objectName: "removeColumnButton"
                            small: true
                            visible: root.editable
                            enabled: root.column !== null
                            text: root.column?.state === "removed" ? qsTr("Restore") : qsTr(
                                                                         "Remove")
                            onClicked: {
                                const row = columnsList.currentRow;
                                const isNew = root.column.state === "new";
                                structure.removeColumn(row);
                                if (isNew)
                                    columnsList.currentRow = Math.min(row, structure.columns.length
                                                                      - 1);
                            }
                        }

                        ToolButton {
                            icon.name: "chevron-up"
                            visible: root.editable
                            enabled: structure.canMove(columnsList.currentRow, -1)
                                     && structure.columns.length > 0
                            ToolTip.text: qsTr("Move up")
                            onClicked: if (structure.moveColumn(columnsList.currentRow, -1))
                                           columnsList.currentRow -= 1
                        }

                        ToolButton {
                            icon.name: "chevron-down"
                            visible: root.editable
                            enabled: structure.canMove(columnsList.currentRow, 1)
                                     && structure.columns.length > 0
                            ToolTip.text: qsTr("Move down")
                            onClicked: if (structure.moveColumn(columnsList.currentRow, 1))
                                           columnsList.currentRow += 1
                        }

                        Label {
                            objectName: "structureLockReason"
                            Layout.fillWidth: true
                            text: root.editable ? (structure.canReorder ? "" : qsTr(
                                                                              "New columns go at the end; existing ones keep their order.")) :
                                                  structure.lockReason
                            color: Theme.color.textMuted
                            font: Theme.font.uiSmall
                            elide: Text.ElideRight
                        }
                    }

                    StructureList {
                        id: columnsList

                        objectName: "columnsList"
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        rowStates: structure.columns.map(c => c.state)
                        emptyText: structure.loaded ? qsTr("No columns") : ""
                        numbered: true
                        language: "sql:" + structure.driverId
                        columns: [
                            {
                                title: "",
                                width: 64,
                                accent: true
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
                                title: qsTr("Null"),
                                width: 40
                            },
                            {
                                title: qsTr("Default"),
                                width: 220,
                                mono: true,
                                muted: true
                            },
                            {
                                title: qsTr("Comment"),
                                width: 0,
                                muted: true
                            }
                        ]
                        rows: root.columnRows(structure.columns, structure.indexes)
                    }
                }

                Rectangle {
                    Layout.fillHeight: true
                    implicitWidth: 1
                    visible: columnPanel.visible
                    color: Theme.color.borderDefault
                }

                // The selected column (decision 212). Identity, generated expression and
                // collation of an existing column are shown, not edited.
                ScrollView {
                    id: columnPanel

                    objectName: "columnPanel"
                    Layout.preferredWidth: 300
                    Layout.fillHeight: true
                    visible: root.editable && root.column !== null
                    contentWidth: availableWidth

                    ColumnLayout {
                        id: panelFields

                        width: columnPanel.availableWidth
                        spacing: Theme.space.s

                        readonly property bool locked: root.column?.state === "removed"
                        readonly property bool generated: (root.column?.generatedExpr ?? "") !== ""

                        Item {
                            implicitHeight: Theme.space.xs
                        }

                        Label {
                            Layout.leftMargin: Theme.space.m
                            text: root.column?.state === "new" ? qsTr("New column") : root.column?.origin
                                                                 !== root.column?.name ? qsTr(
                                                                                             "Column (was %1)").arg(
                                                                                             root.column
                                                                                             ?.origin
                                                                                             ?? "") : qsTr(
                                                                                             "Column")
                            font: Theme.font.uiSmall
                            color: Theme.color.textMuted
                        }

                        Label {
                            Layout.leftMargin: Theme.space.m
                            text: qsTr("Name")
                        }
                        TextField {
                            property int row: -1

                            objectName: "columnName"
                            Layout.fillWidth: true
                            Layout.leftMargin: Theme.space.m
                            Layout.rightMargin: Theme.space.m
                            enabled: !panelFields.locked
                            text: root.column?.name ?? ""
                            onActiveFocusChanged: if (activeFocus)
                                                      row = columnsList.currentRow
                            onEditingFinished: root.commitColumn(row, "name", text.trim())
                        }

                        Label {
                            Layout.leftMargin: Theme.space.m
                            text: qsTr("Type")
                        }
                        TextField {
                            property int row: -1

                            objectName: "columnType"
                            Layout.fillWidth: true
                            Layout.leftMargin: Theme.space.m
                            Layout.rightMargin: Theme.space.m
                            enabled: !panelFields.locked && !panelFields.generated
                            font: Theme.font.code
                            text: root.column?.type ?? ""
                            onActiveFocusChanged: if (activeFocus)
                                                      row = columnsList.currentRow
                            onEditingFinished: root.commitColumn(row, "type", text.trim())
                        }

                        CheckBox {
                            objectName: "columnNullable"
                            Layout.leftMargin: Theme.space.m
                            enabled: !panelFields.locked && !panelFields.generated
                            text: qsTr("Nullable")
                            checked: root.column?.nullable ?? true
                            onToggled: root.commitColumn(columnsList.currentRow, "nullable",
                                                         checked)
                        }

                        CheckBox {
                            objectName: "columnAutoIncrement"
                            Layout.leftMargin: Theme.space.m
                            visible: root.column?.state === "new"
                            text: qsTr("Auto increment")
                            checked: root.column?.autoIncrement ?? false
                            onToggled: root.commitColumn(columnsList.currentRow, "autoIncrement",
                                                         checked)
                        }

                        Label {
                            Layout.leftMargin: Theme.space.m
                            text: qsTr("Default")
                        }
                        TextField {
                            property int row: -1

                            objectName: "columnDefault"
                            Layout.fillWidth: true
                            Layout.leftMargin: Theme.space.m
                            Layout.rightMargin: Theme.space.m
                            enabled: !panelFields.locked && !panelFields.generated
                            font: Theme.font.code
                            placeholderText: qsTr("SQL expression, e.g. 'new' or now()")
                            text: root.column?.defaultExpr ?? ""
                            onActiveFocusChanged: if (activeFocus)
                                                      row = columnsList.currentRow
                            onEditingFinished: root.commitColumn(row, "defaultExpr", text.trim())
                        }

                        Label {
                            Layout.leftMargin: Theme.space.m
                            visible: structure.editFeatures.comments
                            text: qsTr("Comment")
                        }
                        TextField {
                            property int row: -1

                            objectName: "columnComment"
                            Layout.fillWidth: true
                            visible: structure.editFeatures.comments
                            Layout.leftMargin: Theme.space.m
                            Layout.rightMargin: Theme.space.m
                            enabled: !panelFields.locked
                            text: root.column?.comment ?? ""
                            onActiveFocusChanged: if (activeFocus)
                                                      row = columnsList.currentRow
                            onEditingFinished: root.commitColumn(row, "comment", text)
                        }

                        Label {
                            Layout.fillWidth: true
                            Layout.leftMargin: Theme.space.m
                            Layout.rightMargin: Theme.space.m
                            visible: text !== ""
                            wrapMode: Text.Wrap
                            font: Theme.font.uiSmall
                            color: Theme.color.textMuted
                            text: [panelFields.generated ? qsTr("Generated: %1").arg(
                                                               root.column.generatedExpr) : "",
                                root.column?.state !== "new" && root.column?.autoIncrement ? qsTr(
                                                                                                 "Auto increment") :
                                                                                             "", (root.column
                                                                                                  ?.collation
                                                                                                  ?? "")
                                !== "" ? qsTr("Collation: %1").arg(root.column.collation) :
                                         ""].filter(t => t !== "").join("\n")
                        }

                        Button {
                            objectName: "revertColumnButton"
                            Layout.leftMargin: Theme.space.m
                            small: true
                            visible: (root.column?.state ?? "") !== ""
                            text: root.column?.state === "new" ? qsTr("Remove column") : qsTr(
                                                                     "Revert column")
                            onClicked: {
                                const row = columnsList.currentRow;
                                const isNew = root.column.state === "new";
                                structure.revertColumn(row);
                                if (isNew)
                                    columnsList.currentRow = Math.min(row, structure.columns.length
                                                                      - 1);
                            }
                        }
                    }
                }
            }

            RowLayout {
                spacing: 0

                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    spacing: 0

                    RowLayout {
                        Layout.fillWidth: true
                        Layout.margins: Theme.space.s
                        visible: structure.loaded && !root.isView
                        spacing: Theme.space.s

                        Button {
                            objectName: "addIndexButton"
                            small: true
                            icon.name: "plus"
                            text: qsTr("Index")
                            visible: root.sectionEditable("indexes")
                            onClicked: indexesList.currentRow = structure.addItem("indexes",
                                                                                  "index")
                        }

                        Button {
                            objectName: "addUniqueButton"
                            small: true
                            icon.name: "plus"
                            text: qsTr("Unique key")
                            visible: root.sectionEditable("indexes")
                            onClicked: indexesList.currentRow = structure.addItem("indexes",
                                                                                  "unique")
                        }

                        Button {
                            objectName: "addPrimaryButton"
                            small: true
                            icon.name: "plus"
                            text: qsTr("Primary key")
                            visible: root.sectionEditable("indexes")
                            enabled: !structure.indexes.some(i => i.kind === "primary" && i.state
                                                                  !== "removed")
                            onClicked: indexesList.currentRow = structure.addItem("indexes",
                                                                                  "primary")
                        }

                        Button {
                            objectName: "indexesRemove"
                            small: true
                            visible: root.sectionEditable("indexes")
                            enabled: indexesList.currentRow >= 0 && indexesList.currentRow
                                     < structure.indexes.length
                            text: structure.indexes[indexesList.currentRow]?.state === "removed"
                                  ? qsTr("Restore") : qsTr("Remove")
                            onClicked: {
                                const row = indexesList.currentRow;
                                const isNew = structure.indexes[row].state === "new";
                                structure.removeItem("indexes", row);
                                if (isNew)
                                    indexesList.currentRow = Math.min(row, structure.indexes.length
                                                                      - 1);
                            }
                        }

                        Label {
                            Layout.fillWidth: true
                            text: root.editable && !root.sectionEditable("indexes") ? qsTr(
                                                                                          "This engine can't edit these here yet.") :
                                                                                      ""
                            color: Theme.color.textMuted
                            font: Theme.font.uiSmall
                            elide: Text.ElideRight
                        }
                    }

                    StructureList {
                        id: indexesList

                        objectName: "indexesList"
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        rowStates: structure.indexes.map(i => i.state)
                        emptyText: qsTr("No indexes or keys")
                        language: "sql:" + structure.driverId
                        columns: [
                            {
                                title: qsTr("Kind"),
                                width: 110,
                                accent: true
                            },
                            {
                                title: qsTr("Name"),
                                width: 240
                            },
                            {
                                title: qsTr("Columns"),
                                width: 0,
                                mono: true
                            },
                            {
                                title: qsTr("Method"),
                                width: 90,
                                muted: true
                            },
                            {
                                title: qsTr("Where"),
                                width: 220,
                                mono: true,
                                muted: true
                            }
                        ]
                        rows: structure.indexes.map(i => [
                        {
                            parts: [
                                {
                                    icon: root.indexIcon(i.kind),
                                    iconColor: root.iconColor(root.indexIcon(i.kind)),
                                    text: i.kind === "primary" ? qsTr("PRIMARY") : i.kind
                                                                 === "unique" ? qsTr("UNIQUE") :
                                                                                qsTr("INDEX")
                                }
                            ]
                        },
                        i.name, root.joined(i.columns), i.method ?? "",
                        {
                            text: i.predicate ?? "",
                            sql: true
                        }
                        ])
                    }
                }

                Rectangle {
                    Layout.fillHeight: true
                    implicitWidth: 1
                    visible: indexesPanel.visible
                    color: Theme.color.borderDefault
                }

                StructurePanel {
                    id: indexesPanel

                    objectName: "indexesPanel"
                    Layout.preferredWidth: 300
                    Layout.fillHeight: true
                    visible: root.sectionEditable("indexes") && item !== null
                    row: indexesList.currentRow
                    item: structure.indexes[indexesList.currentRow] ?? null
                    title: item?.kind === "primary" ? qsTr("Primary key") : item?.kind === "unique" ? qsTr(
                                                                                                          "Unique key") :
                                                                                                      qsTr("Index")
                    note: root.itemNote(item, qsTr(
                                            "Columns: names or expressions, comma-separated."))
                    fields: root.keyFields(item)
                    onEdited: (row, field, value) => structure.setItemValue("indexes", row, field,
                                                                            value)
                    onRevertRequested: row => {
                        const isNew = structure.indexes[row]?.state === "new";
                        structure.revertItem("indexes", row);
                        if (isNew)
                            indexesList.currentRow = Math.min(row, structure.indexes.length - 1);
                    }
                }
            }

            RowLayout {
                spacing: 0

                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    spacing: 0

                    RowLayout {
                        Layout.fillWidth: true
                        Layout.margins: Theme.space.s
                        visible: structure.loaded && !root.isView
                        spacing: Theme.space.s

                        Button {
                            objectName: "addForeignKeyButton"
                            small: true
                            icon.name: "plus"
                            text: qsTr("Foreign key")
                            visible: root.sectionEditable("foreignKeys")
                            onClicked: foreignKeysList.currentRow = structure.addItem("foreignKeys")
                        }

                        Button {
                            objectName: "foreignKeysRemove"
                            small: true
                            visible: root.sectionEditable("foreignKeys")
                            enabled: foreignKeysList.currentRow >= 0 && foreignKeysList.currentRow
                                     < structure.foreignKeys.length
                            text: structure.foreignKeys[foreignKeysList.currentRow]?.state
                                  === "removed" ? qsTr("Restore") : qsTr("Remove")
                            onClicked: {
                                const row = foreignKeysList.currentRow;
                                const isNew = structure.foreignKeys[row].state === "new";
                                structure.removeItem("foreignKeys", row);
                                if (isNew)
                                    foreignKeysList.currentRow = Math.min(row,
                                                                          structure.foreignKeys.length
                                                                          - 1);
                            }
                        }

                        Label {
                            Layout.fillWidth: true
                            text: root.editable && !root.sectionEditable("foreignKeys") ? qsTr(
                                                                                              "This engine can't edit these here yet.") :
                                                                                          ""
                            color: Theme.color.textMuted
                            font: Theme.font.uiSmall
                            elide: Text.ElideRight
                        }
                    }

                    StructureList {
                        id: foreignKeysList

                        objectName: "foreignKeysList"
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        rowStates: structure.foreignKeys.map(i => i.state)
                        emptyText: qsTr("No foreign keys")
                        columns: [
                            {
                                title: qsTr("Name"),
                                width: 220
                            },
                            {
                                title: qsTr("Columns"),
                                width: 180,
                                mono: true
                            },
                            {
                                title: qsTr("References"),
                                width: 0,
                                mono: true
                            },
                            {
                                title: qsTr("On update"),
                                width: 110,
                                muted: true
                            },
                            {
                                title: qsTr("On delete"),
                                width: 110,
                                muted: true
                            }
                        ]
                        rows: structure.foreignKeys.map(f => [
                        {
                            parts: [
                                {
                                    icon: "link",
                                    iconColor: root.iconColor("link"),
                                    text: f.name
                                }
                            ]
                        },
                        root.joined(f.columns), "%1%2 (%3)".arg(f.refSchema ? f.refSchema + "." :
                                                                              "").arg(f.refTable).arg(
                            root.joined(f.refColumns)), f.onUpdate, f.onDelete])
                    }
                }

                Rectangle {
                    Layout.fillHeight: true
                    implicitWidth: 1
                    visible: foreignKeysPanel.visible
                    color: Theme.color.borderDefault
                }

                StructurePanel {
                    id: foreignKeysPanel

                    objectName: "foreignKeysPanel"
                    Layout.preferredWidth: 300
                    Layout.fillHeight: true
                    visible: root.sectionEditable("foreignKeys") && item !== null
                    row: foreignKeysList.currentRow
                    item: structure.foreignKeys[foreignKeysList.currentRow] ?? null
                    title: qsTr("Foreign key")
                    note: root.itemNote(item, "")
                    fields: [
                        {
                            field: "name",
                            label: qsTr("Name"),
                            kind: "text"
                        },
                        {
                            field: "columns",
                            label: qsTr("Columns"),
                            kind: "code",
                            placeholder: "customer_id"
                        },
                        {
                            field: "reference",
                            label: qsTr("References table"),
                            kind: "code",
                            placeholder: qsTr("table or schema.table"),
                            value: item ? (item.refSchema ? item.refSchema + "." : "")
                                          + item.refTable : ""
                        },
                        {
                            field: "refColumns",
                            label: qsTr("Referenced columns"),
                            kind: "code",
                            placeholder: "id"
                        },
                        {
                            field: "onUpdate",
                            label: qsTr("On update"),
                            kind: "combo",
                            options: root.fkActions
                        },
                        {
                            field: "onDelete",
                            label: qsTr("On delete"),
                            kind: "combo",
                            options: root.fkActions
                        }
                    ]
                    onEdited: (row, field, value) => structure.setItemValue("foreignKeys", row,
                                                                            field, value)
                    onRevertRequested: row => {
                        const isNew = structure.foreignKeys[row]?.state === "new";
                        structure.revertItem("foreignKeys", row);
                        if (isNew)
                            foreignKeysList.currentRow = Math.min(row, structure.foreignKeys.length
                                                                  - 1);
                    }
                }
            }

            RowLayout {
                spacing: 0

                ColumnLayout {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    spacing: 0

                    RowLayout {
                        Layout.fillWidth: true
                        Layout.margins: Theme.space.s
                        visible: structure.loaded && !root.isView
                        spacing: Theme.space.s

                        Button {
                            objectName: "addCheckButton"
                            small: true
                            icon.name: "plus"
                            text: qsTr("Check")
                            visible: root.sectionEditable("checks")
                            onClicked: checksList.currentRow = structure.addItem("checks")
                        }

                        Button {
                            objectName: "checksRemove"
                            small: true
                            visible: root.sectionEditable("checks")
                            enabled: checksList.currentRow >= 0 && checksList.currentRow
                                     < structure.checks.length
                            text: structure.checks[checksList.currentRow]?.state === "removed"
                                  ? qsTr("Restore") : qsTr("Remove")
                            onClicked: {
                                const row = checksList.currentRow;
                                const isNew = structure.checks[row].state === "new";
                                structure.removeItem("checks", row);
                                if (isNew)
                                    checksList.currentRow = Math.min(row, structure.checks.length
                                                                     - 1);
                            }
                        }

                        Label {
                            Layout.fillWidth: true
                            text: root.editable && !root.sectionEditable("checks") ? qsTr(
                                                                                         "This engine can't edit these here yet.") :
                                                                                     ""
                            color: Theme.color.textMuted
                            font: Theme.font.uiSmall
                            elide: Text.ElideRight
                        }
                    }

                    StructureList {
                        id: checksList

                        objectName: "checksList"
                        Layout.fillWidth: true
                        Layout.fillHeight: true
                        rowStates: structure.checks.map(i => i.state)
                        emptyText: qsTr("No check constraints")
                        language: "sql:" + structure.driverId
                        columns: [
                            {
                                title: qsTr("Name"),
                                width: 240
                            },
                            {
                                title: qsTr("Expression"),
                                width: 0,
                                mono: true
                            }
                        ]
                        rows: structure.checks.map(c => [
                        {
                            parts: [
                                {
                                    icon: "circle-check",
                                    iconColor: root.iconColor("circle-check"),
                                    text: c.name
                                }
                            ]
                        },
                        {
                            text: c.expression,
                            sql: true
                        }
                        ])
                    }
                }

                Rectangle {
                    Layout.fillHeight: true
                    implicitWidth: 1
                    visible: checksPanel.visible
                    color: Theme.color.borderDefault
                }

                StructurePanel {
                    id: checksPanel

                    objectName: "checksPanel"
                    Layout.preferredWidth: 300
                    Layout.fillHeight: true
                    visible: root.sectionEditable("checks") && item !== null
                    row: checksList.currentRow
                    item: structure.checks[checksList.currentRow] ?? null
                    title: qsTr("Check")
                    note: root.itemNote(item, "")
                    fields: [
                        {
                            field: "name",
                            label: qsTr("Name"),
                            kind: "text"
                        },
                        {
                            field: "expression",
                            label: qsTr("Expression"),
                            kind: "area",
                            placeholder: "price > 0"
                        }
                    ]
                    onEdited: (row, field, value) => structure.setItemValue("checks", row, field,
                                                                            value)
                    onRevertRequested: row => {
                        const isNew = structure.checks[row]?.state === "new";
                        structure.revertItem("checks", row);
                        if (isNew)
                            checksList.currentRow = Math.min(row, structure.checks.length - 1);
                    }
                }
            }

            ColumnLayout {
                spacing: 0

                StructureList {
                    id: triggersList

                    objectName: "triggersList"
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    emptyText: qsTr("No triggers")
                    columns: [
                        {
                            title: qsTr("Name"),
                            width: 240
                        },
                        {
                            title: qsTr("Timing"),
                            width: 100,
                            muted: true
                        },
                        {
                            title: qsTr("Events"),
                            width: 0,
                            muted: true
                        }
                    ]
                    rows: structure.triggers.map(t => [t.name, t.timing, root.joined(t.events)])
                }

                // The selected trigger's definition (triggers are read-only; decision 212).
                ScrollView {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 160
                    visible: triggersList.currentRow >= 0 && triggersList.currentRow
                             < structure.triggers.length

                    TextArea {
                        readOnly: true
                        selectByMouse: true
                        font: Theme.font.code
                        wrapMode: TextEdit.Wrap
                        text: structure.triggers[triggersList.currentRow]?.definition ?? ""
                    }
                }
            }

            ColumnLayout {
                spacing: 0

                RowLayout {
                    Layout.fillWidth: true
                    Layout.margins: Theme.space.s
                    spacing: Theme.space.s

                    Label {
                        Layout.fillWidth: true
                        text: structure.ddlError !== "" ? structure.ddlError : qsTr(
                                                              "The object as the server has it now.")
                        color: structure.ddlError !== "" ? Theme.color.danger :
                                                           Theme.color.textMuted
                        font: Theme.font.uiSmall
                        elide: Text.ElideRight
                    }

                    Button {
                        small: true
                        text: qsTr("Copy")
                        enabled: structure.ddl !== ""
                        onClicked: {
                            ddlText.selectAll();
                            ddlText.copy();
                            ddlText.deselect();
                        }
                    }

                    Button {
                        objectName: "ddlOpenInQuery"
                        small: true
                        text: qsTr("Open in Query Tab")
                        enabled: structure.ddl !== ""
                        onClicked: root.openInQuery(structure.ddl)
                    }
                }

                ScrollView {
                    Layout.fillWidth: true
                    Layout.fillHeight: true

                    TextArea {
                        id: ddlText

                        objectName: "ddlText"
                        readOnly: true
                        selectByMouse: true
                        font: Theme.font.code
                        text: structure.ddl
                    }
                }

                CodeHighlighter {
                    textDocument: ddlText.textDocument
                    language: "sql:" + structure.driverId
                    dark: Theme.dark
                }
            }
        }

        // Staged changes (decision 212): the statements Apply runs, read-only; hand edits go
        // through a query tab.
        Rectangle {
            objectName: "structureStaged"
            Layout.fillWidth: true
            implicitHeight: stagedColumn.implicitHeight
            visible: root.changeCount > 0 || structure.applyError !== ""
            color: Theme.color.bgSurface

            Rectangle {
                width: parent.width
                height: 1
                color: Theme.color.borderDefault
            }

            ColumnLayout {
                id: stagedColumn

                anchors.left: parent.left
                anchors.right: parent.right
                spacing: 0

                Rectangle {
                    Layout.fillWidth: true
                    implicitHeight: Theme.size.toolbar
                    color: structure.applyError !== "" ? Theme.color.dangerSubtle :
                                                         Theme.color.warningSubtle

                    RowLayout {
                        anchors.fill: parent
                        anchors.leftMargin: Theme.space.s
                        anchors.rightMargin: Theme.space.s
                        spacing: Theme.space.s

                        OwlIcon {
                            name: structure.applyError !== "" ? "alert-circle" : "pencil"
                            size: Theme.size.iconSmall
                            color: structure.applyError !== "" ? Theme.color.danger :
                                                                 Theme.color.warning
                        }

                        Label {
                            objectName: "structureStagedText"
                            Layout.fillWidth: true
                            text: structure.applyError !== "" ? qsTr("Apply failed: %1").arg(
                                                                    structure.applyError) : qsTr(
                                                                    "%n change(s) staged", "",
                                                                    root.changeCount)
                            color: structure.applyError !== "" ? Theme.color.danger :
                                                                 Theme.color.textPrimary
                            elide: Text.ElideRight
                        }

                        BusyIndicator {
                            visible: structure.applying
                            running: visible
                            Layout.preferredWidth: Theme.size.iconSmall
                            Layout.preferredHeight: Theme.size.iconSmall
                        }

                        Button {
                            objectName: "structurePreviewToggle"
                            small: true
                            variant: "ghost"
                            text: previewPane.shown ? qsTr("Hide SQL") : qsTr("Show SQL")
                            onClicked: previewPane.shown = !previewPane.shown
                        }

                        Button {
                            objectName: "structureDiscard"
                            small: true
                            text: qsTr("Discard")
                            enabled: root.changeCount > 0 && !structure.applying
                            onClicked: structure.discard()
                        }

                        Button {
                            objectName: "structureOpenInQuery"
                            small: true
                            text: qsTr("Open in Query Tab")
                            enabled: structure.statements.length > 0
                            onClicked: root.openInQuery(root.previewSql())
                        }

                        Button {
                            objectName: "structureApply"
                            small: true
                            variant: "primary"
                            text: qsTr("Apply")
                            enabled: structure.statements.length > 0 && !structure.applying
                            onClicked: root.applyRequested()
                        }
                    }
                }

                ColumnLayout {
                    id: previewPane

                    property bool shown: true

                    Layout.fillWidth: true
                    Layout.margins: Theme.space.s
                    visible: shown && root.changeCount > 0
                    spacing: Theme.space.xs

                    Label {
                        objectName: "structurePreviewError"
                        Layout.fillWidth: true
                        visible: structure.previewError !== ""
                        text: structure.previewError
                        color: Theme.color.danger
                        wrapMode: Text.Wrap
                    }

                    Repeater {
                        model: structure.destructive

                        delegate: Label {
                            required property string modelData

                            Layout.fillWidth: true
                            text: "⚠ " + modelData
                            color: Theme.color.danger
                            wrapMode: Text.Wrap
                        }
                    }

                    Label {
                        Layout.fillWidth: true
                        visible: structure.statements.length > 0
                        text: structure.transactional ? qsTr(
                                                            "Runs in one transaction: all of it or none.") :
                                                        structure.statements.length > 1 ? qsTr(
                                                                                              "Runs one statement after the other: if one fails, those before it stay applied.") :
                                                                                          qsTr("Runs as one statement: all of it or none.")
                        font: Theme.font.uiSmall
                        color: Theme.color.textMuted
                    }

                    Label {
                        Layout.fillWidth: true
                        visible: structure.changesSettings && structure.statements.length > 0
                        text: qsTr(
                                  "The PRAGMAs at the top are set back to their current values afterwards, whatever happens.")
                        wrapMode: Text.Wrap
                        font: Theme.font.uiSmall
                        color: Theme.color.textMuted
                    }

                    ScrollView {
                        Layout.fillWidth: true
                        Layout.preferredHeight: 150
                        visible: structure.statements.length > 0

                        TextArea {
                            id: previewText

                            objectName: "structurePreview"
                            readOnly: true
                            selectByMouse: true
                            font: Theme.font.code
                            text: root.previewSql()
                        }
                    }

                    CodeHighlighter {
                        textDocument: previewText.textDocument
                        language: "sql:" + structure.driverId
                        dark: Theme.dark
                    }
                }
            }
        }
    }

    ConfirmDialog {
        id: reloadDialog

        title: qsTr("Reload Structure")
        text: qsTr("Reload the structure? The %n staged change(s) are discarded.", "",
                   root.changeCount)
        confirmText: qsTr("Reload")
        anchors.centerIn: parent
        onConfirmed: structure.reload()
    }

    // Production, or a change that loses data (decision 212): the SQL first; on production a
    // destructive change needs the tick.
    Dialog {
        id: applyDialog

        readonly property bool needsTick: root.isProd && structure.destructive.length > 0

        objectName: "structureApplyDialog"
        title: root.isProd ? qsTr("Apply on production?") : qsTr("Apply Structure Changes?")
        modal: true
        width: 560
        anchors.centerIn: parent
        onAccepted: structure.apply()

        ColumnLayout {
            anchors.fill: parent
            spacing: Theme.space.s

            Label {
                Layout.fillWidth: true
                wrapMode: Text.Wrap
                text: root.isProd ? qsTr(
                                        "“%1” is a production session. These statements change the table:").arg(
                                        Sessions.info(root.sessionId).name ?? "") : qsTr(
                                        "These statements change the table:")
            }

            Repeater {
                model: structure.destructive

                delegate: Label {
                    required property string modelData

                    Layout.fillWidth: true
                    text: "⚠ " + modelData
                    color: Theme.color.danger
                    wrapMode: Text.Wrap
                }
            }

            ScrollView {
                Layout.fillWidth: true
                Layout.preferredHeight: 200

                TextArea {
                    objectName: "structureApplySql"
                    readOnly: true
                    selectByMouse: true
                    font: Theme.font.code
                    wrapMode: TextEdit.Wrap
                    text: root.previewSql()
                }
            }

            CheckBox {
                id: applyTick

                objectName: "structureApplyTick"
                visible: applyDialog.needsTick
                text: qsTr("I understand the data in these columns is lost")
            }
        }

        footer: DialogButtonBox {
            Button {
                text: qsTr("Cancel")
                DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
            }

            Button {
                objectName: "structureApplyConfirm"
                text: qsTr("Apply")
                variant: structure.destructive.length > 0 ? "danger" : "primary"
                enabled: !applyDialog.needsTick || applyTick.checked
                DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
            }
        }
    }
}
