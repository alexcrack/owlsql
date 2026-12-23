// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// A view's Definition tab in its object editor (specs/database-objects.md §3.1): name, the
// engine's options, comment and the query. Each field goes to ObjectEditor.set(); the engine's
// features say which fields show. Read-only while the object is locked or its DDL is edited by
// hand.
Item {
    id: root

    required property ObjectEditor editor
    readonly property bool editable: editor.lockReason === "" && !editor.handEdited
    readonly property var features: editor.features
    readonly property var values: editor.values
    // A materialized view (decision 256): no view options; storage and WITH DATA instead.
    readonly property bool matview: editor.kind === "matview"

    readonly property var checkOptions: [
        {
            text: qsTr("None"),
            value: ""
        },
        {
            text: qsTr("Local"),
            value: "LOCAL"
        },
        {
            text: qsTr("Cascaded"),
            value: "CASCADED"
        }
    ]
    readonly property var algorithms: [
        {
            text: qsTr("Not set"),
            value: ""
        },
        {
            text: qsTr("Undefined"),
            value: "UNDEFINED"
        },
        {
            text: qsTr("Merge"),
            value: "MERGE"
        },
        {
            text: qsTr("Temptable"),
            value: "TEMPTABLE"
        }
    ]
    readonly property var securities: [
        {
            text: qsTr("Not set"),
            value: ""
        },
        {
            text: qsTr("Definer"),
            value: "DEFINER"
        },
        {
            text: qsTr("Invoker"),
            value: "INVOKER"
        }
    ]

    function focusName() {
        nameField.forceActiveFocus();
    }

    // The column list as typed: "a, b" → ["a", "b"]; empty: none.
    function columnList(text: string): var {
        return text.split(",").map(t => t.trim()).filter(t => t !== "");
    }

    function indexOf(choices: var, value: string): int {
        return Math.max(0, choices.findIndex(c => c.value === (value ?? "")));
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        GridLayout {
            Layout.fillWidth: true
            Layout.margins: Theme.space.l
            columns: 4
            columnSpacing: Theme.space.m
            rowSpacing: Theme.space.s

            Label {
                text: qsTr("Name")
            }

            TextField {
                id: nameField

                objectName: "viewNameField"
                Layout.preferredWidth: 260
                enabled: root.editable
                text: root.values.name ?? ""
                placeholderText: qsTr("View name")
                Accessible.name: qsTr("View name")
                onEditingFinished: root.editor.set("name", text)
            }

            Label {
                text: root.editor.driverId === "postgres" ? qsTr("Schema") : qsTr("Database")
                color: Theme.color.textSecondary
            }

            Label {
                Layout.fillWidth: true
                text: root.values.schema ?? ""
                font: Theme.font.code
                color: Theme.color.textSecondary
                elide: Text.ElideRight
            }

            Label {
                text: qsTr("Columns")
            }

            TextField {
                objectName: "viewColumnsField"
                Layout.columnSpan: 3
                Layout.fillWidth: true
                Layout.maximumWidth: 640
                enabled: root.editable
                text: (root.values.columnNames ?? []).join(", ")
                placeholderText: qsTr("Named by the query")
                Accessible.name: qsTr("Column names")
                onEditingFinished: {
                    const names = root.columnList(text);
                    if (names.join(",") !== (root.values.columnNames ?? []).join(","))
                        root.editor.set("columnNames", names);
                }
            }

            Label {
                visible: optionsRow.visible
                text: qsTr("Options")
            }

            RowLayout {
                id: optionsRow

                Layout.columnSpan: 3
                Layout.fillWidth: true
                visible: root.matview || root.features.securityBarrier || root.features.algorithm
                         || root.features.checkOption
                spacing: Theme.space.l

                CheckBox {
                    objectName: "viewWithData"
                    visible: root.matview
                    enabled: root.editable
                    text: qsTr("With data")
                    checked: root.values.withData ?? true
                    ToolTip.visible: hovered
                    ToolTip.delay: 500
                    ToolTip.text: qsTr(
                                      "Holds the query's rows; off: empty until refreshed, and can't be read")
                    onToggled: root.editor.set("withData", checked)
                }

                CheckBox {
                    objectName: "viewSecurityBarrier"
                    visible: (root.features.securityBarrier ?? false) && !root.matview
                    enabled: root.editable
                    text: qsTr("Security barrier")
                    checked: root.values.securityBarrier ?? false
                    onToggled: root.editor.set("securityBarrier", checked)
                }

                CheckBox {
                    objectName: "viewSecurityInvoker"
                    visible: (root.features.securityInvoker ?? false) && !root.matview
                    enabled: root.editable
                    text: qsTr("Security invoker")
                    checked: root.values.securityInvoker ?? false
                    ToolTip.visible: hovered
                    ToolTip.delay: 500
                    ToolTip.text: qsTr("Needs PostgreSQL 15 or later")
                    onToggled: root.editor.set("securityInvoker", checked)
                }

                Label {
                    visible: root.features.algorithm ?? false
                    text: qsTr("Algorithm")
                    color: Theme.color.textSecondary
                }

                ComboBox {
                    objectName: "viewAlgorithm"
                    visible: root.features.algorithm ?? false
                    enabled: root.editable
                    model: root.algorithms
                    textRole: "text"
                    valueRole: "value"
                    currentIndex: root.indexOf(root.algorithms, root.values.algorithm)
                    Accessible.name: qsTr("Algorithm")
                    onActivated: root.editor.set("algorithm", currentValue)
                }

                Label {
                    visible: root.features.definer ?? false
                    text: qsTr("SQL security")
                    color: Theme.color.textSecondary
                }

                ComboBox {
                    objectName: "viewSqlSecurity"
                    visible: root.features.definer ?? false
                    enabled: root.editable
                    model: root.securities
                    textRole: "text"
                    valueRole: "value"
                    currentIndex: root.indexOf(root.securities, root.values.sqlSecurity)
                    Accessible.name: qsTr("SQL security")
                    onActivated: root.editor.set("sqlSecurity", currentValue)
                }

                Label {
                    visible: (root.features.checkOption ?? false) && !root.matview
                    text: qsTr("Check option")
                    color: Theme.color.textSecondary
                }

                ComboBox {
                    objectName: "viewCheckOption"
                    visible: (root.features.checkOption ?? false) && !root.matview
                    enabled: root.editable
                    model: root.checkOptions
                    textRole: "text"
                    valueRole: "value"
                    currentIndex: root.indexOf(root.checkOptions, root.values.checkOption)
                    Accessible.name: qsTr("Check option")
                    onActivated: root.editor.set("checkOption", currentValue)
                }

                Item {
                    Layout.fillWidth: true
                }
            }

            Label {
                visible: root.matview
                text: qsTr("Storage")
            }

            RowLayout {
                Layout.columnSpan: 3
                Layout.fillWidth: true
                visible: root.matview
                spacing: Theme.space.m

                TextField {
                    objectName: "viewTablespaceField"
                    Layout.preferredWidth: 200
                    enabled: root.editable
                    text: root.values.tablespace ?? ""
                    placeholderText: qsTr("Default tablespace")
                    Accessible.name: qsTr("Tablespace")
                    onEditingFinished: root.editor.set("tablespace", text)
                }

                TextField {
                    objectName: "viewAccessMethodField"
                    Layout.preferredWidth: 200
                    enabled: root.editable
                    text: root.values.accessMethod ?? ""
                    placeholderText: qsTr("Default access method")
                    Accessible.name: qsTr("Access method")
                    onEditingFinished: root.editor.set("accessMethod", text)
                }

                Label {
                    Layout.fillWidth: true
                    text: qsTr("A new query or access method creates it again.")
                    font: Theme.font.uiSmall
                    color: Theme.color.textMuted
                    elide: Text.ElideRight
                }
            }

            Label {
                visible: root.features.definer ?? false
                text: qsTr("Definer")
            }

            TextField {
                objectName: "viewDefinerField"
                Layout.columnSpan: 3
                Layout.preferredWidth: 260
                visible: root.features.definer ?? false
                enabled: root.editable
                text: root.values.definer ?? ""
                placeholderText: qsTr("user@host, or CURRENT_USER")
                Accessible.name: qsTr("Definer")
                onEditingFinished: root.editor.set("definer", text)
            }

            Label {
                visible: root.features.viewComments ?? false
                text: qsTr("Comment")
            }

            TextField {
                objectName: "viewCommentField"
                Layout.columnSpan: 3
                Layout.fillWidth: true
                visible: root.features.viewComments ?? false
                enabled: root.editable
                text: root.values.comment ?? ""
                placeholderText: qsTr("Comment")
                Accessible.name: qsTr("View comment")
                onEditingFinished: root.editor.set("comment", text)
            }

            // Replacing in place keeps grants and dependents; PostgreSQL refuses it when the
            // existing columns change, so Recreate drops the view and creates it again.
            Item {
                visible: recreateBox.visible
                implicitWidth: 1
            }

            RowLayout {
                Layout.columnSpan: 3
                Layout.fillWidth: true
                visible: recreateBox.visible
                spacing: Theme.space.s

                CheckBox {
                    id: recreateBox

                    objectName: "viewRecreate"
                    visible: (root.features.replaceView ?? false) && !root.editor.creating &&
                             !root.matview
                    enabled: root.editable
                    text: qsTr("Recreate")
                    checked: root.editor.recreate
                    onToggled: root.editor.recreate = checked
                }

                Label {
                    Layout.fillWidth: true
                    text: qsTr(
                              "Drop the view and create it again, for changes that can't be made in place (a column taken out, renamed or retyped). What was granted on it is lost.")
                    font: Theme.font.uiSmall
                    color: Theme.color.textMuted
                    wrapMode: Text.Wrap
                }
            }
        }

        Rectangle {
            Layout.fillWidth: true
            implicitHeight: 1
            color: Theme.color.borderDefault
        }

        Label {
            Layout.fillWidth: true
            Layout.leftMargin: Theme.space.l
            Layout.topMargin: Theme.space.s
            text: qsTr("Query")
            font: Theme.font.uiSmall
            color: Theme.color.textMuted
        }

        SqlEditor {
            id: queryEditor

            property bool syncing: false

            // The editor follows the model (load, discard, apply) without echoing it back.
            function sync() {
                const query = root.values.query ?? "";
                if (text === query)
                    return;
                syncing = true;
                text = query;
                syncing = false;
            }

            objectName: "viewQueryEditor"
            Layout.fillWidth: true
            Layout.fillHeight: true
            readOnly: !root.editable
            driverId: root.editor.driverId
            sessionId: root.editor.sessionId
            database: (root.editor.path.find(p => p.kind === "database") ?? {}).name ?? ""
            onTextChanged: if (!syncing && text !== (root.values.query ?? ""))
                               root.editor.set("query", text)
            Component.onCompleted: sync()

            Connections {
                target: root.editor

                function onEditsChanged() {
                    queryEditor.sync();
                }
            }
        }
    }
}
