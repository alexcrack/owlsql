// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// A MySQL event's Definition tab in its object editor (specs/database-objects.md §3.3, decision
// 260): name, the schedule (once at a time, or every n units between Starts and Ends), whether
// it is kept after its last run, its status, definer and comment, and the body below. Each field
// goes to ObjectEditor.set(). Read-only while the object is locked or its DDL is edited by hand.
Item {
    id: root

    required property ObjectEditor editor
    readonly property bool editable: editor.lockReason === "" && !editor.handEdited
    readonly property var values: editor.values
    readonly property bool recurring: (values.interval ?? "") !== ""
    readonly property var schedules: [
        {
            text: qsTr("Every"),
            value: true
        },
        {
            text: qsTr("Once at"),
            value: false
        }
    ]
    readonly property var units: [
        {
            text: qsTr("Seconds"),
            value: "SECOND"
        },
        {
            text: qsTr("Minutes"),
            value: "MINUTE"
        },
        {
            text: qsTr("Hours"),
            value: "HOUR"
        },
        {
            text: qsTr("Days"),
            value: "DAY"
        },
        {
            text: qsTr("Weeks"),
            value: "WEEK"
        },
        {
            text: qsTr("Months"),
            value: "MONTH"
        },
        {
            text: qsTr("Quarters"),
            value: "QUARTER"
        },
        {
            text: qsTr("Years"),
            value: "YEAR"
        },
        {
            text: qsTr("Minutes:seconds"),
            value: "MINUTE_SECOND"
        },
        {
            text: qsTr("Hours:minutes"),
            value: "HOUR_MINUTE"
        },
        {
            text: qsTr("Hours:minutes:seconds"),
            value: "HOUR_SECOND"
        },
        {
            text: qsTr("Days hours"),
            value: "DAY_HOUR"
        },
        {
            text: qsTr("Days hours:minutes"),
            value: "DAY_MINUTE"
        },
        {
            text: qsTr("Days hours:minutes:seconds"),
            value: "DAY_SECOND"
        },
        {
            text: qsTr("Years-months"),
            value: "YEAR_MONTH"
        }
    ]
    readonly property var statuses: [
        {
            text: qsTr("Enabled"),
            value: "ENABLED"
        },
        {
            text: qsTr("Disabled"),
            value: "DISABLED"
        },
        {
            text: qsTr("Disabled on replicas"),
            value: "REPLICA"
        }
    ]

    function focusName() {
        nameField.forceActiveFocus();
    }

    function indexOf(choices: var, value: var): int {
        return Math.max(0, choices.findIndex(c => c.value === value));
    }

    // Once ↔ every: the other schedule's fields cleared, the new one's started.
    function setRecurring(on: bool) {
        if (on === root.recurring)
            return;
        if (on) {
            root.editor.set("at", "");
            root.editor.set("unit", "DAY");
            root.editor.set("interval", "1");
        } else {
            root.editor.set("interval", "");
            root.editor.set("unit", "");
            root.editor.set("starts", "");
            root.editor.set("ends", "");
            root.editor.set("at", "CURRENT_TIMESTAMP + INTERVAL 1 HOUR");
        }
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

                objectName: "eventNameField"
                Layout.preferredWidth: 260
                enabled: root.editable
                text: root.values.name ?? ""
                placeholderText: qsTr("Event name")
                Accessible.name: placeholderText
                onEditingFinished: root.editor.set("name", text)
            }

            Label {
                text: qsTr("Database")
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
                text: qsTr("Schedule")
            }

            RowLayout {
                Layout.columnSpan: 3
                Layout.fillWidth: true
                spacing: Theme.space.m

                ComboBox {
                    objectName: "eventSchedule"
                    enabled: root.editable
                    model: root.schedules
                    textRole: "text"
                    valueRole: "value"
                    currentIndex: root.indexOf(root.schedules, root.recurring)
                    Accessible.name: qsTr("Once or recurring")
                    onActivated: root.setRecurring(currentValue)
                }

                TextField {
                    objectName: "eventInterval"
                    Layout.preferredWidth: 80
                    visible: root.recurring
                    enabled: root.editable
                    font: Theme.font.code
                    text: root.values.interval ?? ""
                    Accessible.name: qsTr("How many units")
                    onEditingFinished: if (text.trim() !== "")
                                           root.editor.set("interval", text)
                }

                ComboBox {
                    objectName: "eventUnit"
                    visible: root.recurring
                    enabled: root.editable
                    model: root.units
                    textRole: "text"
                    valueRole: "value"
                    currentIndex: root.indexOf(root.units, root.values.unit ?? "DAY")
                    Accessible.name: qsTr("Unit")
                    onActivated: root.editor.set("unit", currentValue)
                }

                TextField {
                    objectName: "eventAt"
                    Layout.preferredWidth: 300
                    visible: !root.recurring
                    enabled: root.editable
                    font: Theme.font.code
                    text: root.values.at ?? ""
                    placeholderText: qsTr("2027-01-01 03:00:00")
                    Accessible.name: qsTr("When it runs")
                    onEditingFinished: root.editor.set("at", text)
                }

                Item {
                    Layout.fillWidth: true
                }
            }

            Label {
                visible: root.recurring
                text: qsTr("Starts")
            }

            RowLayout {
                Layout.columnSpan: 3
                visible: root.recurring
                spacing: Theme.space.m

                TextField {
                    objectName: "eventStarts"
                    Layout.preferredWidth: 220
                    enabled: root.editable
                    font: Theme.font.code
                    text: root.values.starts ?? ""
                    placeholderText: qsTr("Now")
                    Accessible.name: qsTr("Starts")
                    onEditingFinished: root.editor.set("starts", text)
                }

                Label {
                    text: qsTr("Ends")
                    color: Theme.color.textSecondary
                }

                TextField {
                    objectName: "eventEnds"
                    Layout.preferredWidth: 220
                    enabled: root.editable
                    font: Theme.font.code
                    text: root.values.ends ?? ""
                    placeholderText: qsTr("Never")
                    Accessible.name: qsTr("Ends")
                    onEditingFinished: root.editor.set("ends", text)
                }
            }

            Label {
                text: qsTr("Status")
            }

            RowLayout {
                Layout.columnSpan: 3
                spacing: Theme.space.m

                ComboBox {
                    objectName: "eventStatus"
                    enabled: root.editable
                    model: root.statuses
                    textRole: "text"
                    valueRole: "value"
                    currentIndex: root.indexOf(root.statuses, root.values.status ?? "ENABLED")
                    Accessible.name: qsTr("Status")
                    onActivated: root.editor.set("status", currentValue)
                }

                CheckBox {
                    objectName: "eventPreserve"
                    enabled: root.editable
                    text: qsTr("Keep after its last run")
                    checked: root.values.preserve ?? false
                    ToolTip.visible: hovered
                    ToolTip.delay: 500
                    ToolTip.text: qsTr("ON COMPLETION PRESERVE: otherwise MySQL drops it")
                    onToggled: root.editor.set("preserve", checked)
                }
            }

            Label {
                text: qsTr("Definer")
            }

            TextField {
                objectName: "eventDefinerField"
                Layout.columnSpan: 3
                Layout.preferredWidth: 260
                enabled: root.editable
                text: root.values.definer ?? ""
                placeholderText: qsTr("user@host, or CURRENT_USER")
                Accessible.name: qsTr("Definer")
                onEditingFinished: root.editor.set("definer", text)
            }

            Label {
                text: qsTr("Comment")
            }

            TextField {
                objectName: "eventCommentField"
                Layout.columnSpan: 3
                Layout.fillWidth: true
                enabled: root.editable
                text: root.values.comment ?? ""
                placeholderText: qsTr("Comment")
                Accessible.name: qsTr("Comment")
                onEditingFinished: root.editor.set("comment", text)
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
            Layout.rightMargin: Theme.space.l
            Layout.topMargin: Theme.space.s
            text: qsTr("Body (one statement, or BEGIN … END)")
            font: Theme.font.uiSmall
            color: Theme.color.textMuted
            elide: Text.ElideRight
        }

        SqlEditor {
            id: bodyEditor

            property bool syncing: false

            // The editor follows the model (load, discard, apply) without echoing it back.
            function sync() {
                const body = root.values.body ?? "";
                if (text === body)
                    return;
                syncing = true;
                text = body;
                syncing = false;
            }

            objectName: "eventBodyEditor"
            Layout.fillWidth: true
            Layout.fillHeight: true
            readOnly: !root.editable
            driverId: root.editor.driverId
            sessionId: root.editor.sessionId
            database: (root.editor.path.find(p => p.kind === "database") ?? {}).name ?? ""
            onTextChanged: if (!syncing && text !== (root.values.body ?? ""))
                               root.editor.set("body", text)
            Component.onCompleted: sync()

            Connections {
                target: root.editor

                function onEditsChanged() {
                    bodyEditor.sync();
                }
            }
        }
    }
}
