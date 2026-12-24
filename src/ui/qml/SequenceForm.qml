// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// A sequence's Definition tab in its object editor (specs/database-objects.md §3.4, decision
// 261): name, data type (PostgreSQL), start, increment, minimum and maximum (empty: the type's
// bounds), cache, cycle, the column owning it (PostgreSQL), comment, and the value it has
// reached, read-only. Each field goes to ObjectEditor.set(). Read-only while the object is locked
// or its DDL is edited by hand.
Item {
    id: root

    required property ObjectEditor editor
    readonly property bool editable: editor.lockReason === "" && !editor.handEdited
    readonly property var values: editor.values
    readonly property var features: editor.features
    readonly property var dataTypes: ["smallint", "integer", "bigint"]
    // PostgreSQL's last value written, or MariaDB's next value not cached.
    readonly property string reached: (values.lastValue ?? "") !== "" ? values.lastValue :
                                                                        values.nextNotCached ?? ""

    function focusName() {
        nameField.forceActiveFocus();
    }

    // A number field's text to the editor when it changed.
    function setNumber(field: string, text: string) {
        if (text.trim() !== (root.values[field] ?? ""))
            root.editor.set(field, text);
    }

    GridLayout {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.margins: Theme.space.l
        columns: 4
        columnSpacing: Theme.space.m
        rowSpacing: Theme.space.s

        Label {
            text: qsTr("Name")
        }

        TextField {
            id: nameField

            objectName: "sequenceNameField"
            Layout.preferredWidth: 260
            enabled: root.editable
            text: root.values.name ?? ""
            placeholderText: qsTr("Sequence name")
            Accessible.name: placeholderText
            onEditingFinished: root.editor.set("name", text)
        }

        Label {
            text: root.features.sequenceTypes ? qsTr("Schema") : qsTr("Database")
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
            visible: root.features.sequenceTypes ?? false
            text: qsTr("Data type")
        }

        ComboBox {
            objectName: "sequenceDataType"
            Layout.columnSpan: 3
            visible: root.features.sequenceTypes ?? false
            enabled: root.editable
            model: root.dataTypes
            currentIndex: Math.max(0, root.dataTypes.indexOf(root.values.dataType ?? "bigint"))
            ToolTip.visible: hovered
            ToolTip.delay: 500
            ToolTip.text: qsTr(
                              "A minimum or maximum at the old type's bound moves to the new one's")
            Accessible.name: qsTr("Data type")
            onActivated: root.editor.set("dataType", currentText)
        }

        Label {
            text: qsTr("Start")
        }

        TextField {
            objectName: "sequenceStart"
            Layout.preferredWidth: 260
            enabled: root.editable
            font: Theme.font.code
            text: root.values.start ?? ""
            placeholderText: qsTr("The minimum (the maximum counting down)")
            inputMethodHints: Qt.ImhFormattedNumbersOnly
            Accessible.name: qsTr("Start")
            onEditingFinished: root.setNumber("start", text)
        }

        Label {
            text: qsTr("Increment")
        }

        TextField {
            objectName: "sequenceIncrement"
            Layout.preferredWidth: 160
            enabled: root.editable
            font: Theme.font.code
            text: root.values.increment ?? ""
            inputMethodHints: Qt.ImhFormattedNumbersOnly
            Accessible.name: qsTr("Increment")
            onEditingFinished: root.setNumber("increment", text)
        }

        Label {
            text: qsTr("Minimum")
        }

        TextField {
            objectName: "sequenceMinimum"
            Layout.preferredWidth: 260
            enabled: root.editable
            font: Theme.font.code
            text: root.values.minimum ?? ""
            placeholderText: qsTr("The default")
            inputMethodHints: Qt.ImhFormattedNumbersOnly
            Accessible.name: qsTr("Minimum")
            onEditingFinished: root.setNumber("minimum", text)
        }

        Label {
            text: qsTr("Maximum")
        }

        TextField {
            objectName: "sequenceMaximum"
            Layout.fillWidth: true
            Layout.maximumWidth: 260
            enabled: root.editable
            font: Theme.font.code
            text: root.values.maximum ?? ""
            placeholderText: qsTr("The default")
            inputMethodHints: Qt.ImhFormattedNumbersOnly
            Accessible.name: qsTr("Maximum")
            onEditingFinished: root.setNumber("maximum", text)
        }

        Label {
            text: qsTr("Cache")
        }

        TextField {
            objectName: "sequenceCache"
            Layout.preferredWidth: 260
            enabled: root.editable
            font: Theme.font.code
            text: root.values.cache ?? ""
            inputMethodHints: Qt.ImhDigitsOnly
            ToolTip.visible: hovered
            ToolTip.delay: 500
            ToolTip.text: qsTr("How many values are handed out ahead, for speed")
            Accessible.name: qsTr("Cache")
            onEditingFinished: root.setNumber("cache", text)
        }

        Item {
            implicitWidth: 1
        }

        CheckBox {
            objectName: "sequenceCycle"
            enabled: root.editable
            text: qsTr("Cycle: start again after the last value")
            checked: root.values.cycle ?? false
            onToggled: root.editor.set("cycle", checked)
        }

        Label {
            visible: root.features.sequenceOwner ?? false
            text: qsTr("Owned by")
        }

        RowLayout {
            Layout.columnSpan: 3
            visible: root.features.sequenceOwner ?? false
            spacing: Theme.space.s

            ChoiceField {
                objectName: "sequenceOwnerTable"
                Layout.preferredWidth: 260
                enabled: root.editable && !(root.values.identity ?? false)
                font: Theme.font.code
                choices: root.editor.tables
                filtering: true
                text: root.values.ownedByTable ?? ""
                placeholderText: qsTr("No table")
                onAccepted: value => {
                    if (value.trim() !== (root.values.ownedByTable ?? ""))
                        root.editor.set("ownedByTable", value);
                }
            }

            Label {
                text: "."
                color: Theme.color.textSecondary
            }

            TextField {
                objectName: "sequenceOwnerColumn"
                Layout.preferredWidth: 160
                enabled: root.editable && !(root.values.identity ?? false)
                font: Theme.font.code
                text: root.values.ownedByColumn ?? ""
                placeholderText: qsTr("Column")
                Accessible.name: qsTr("Owner column")
                onEditingFinished: if (text.trim() !== (root.values.ownedByColumn ?? ""))
                                       root.editor.set("ownedByColumn", text)
            }

            Label {
                Layout.fillWidth: true
                text: (root.values.identity ?? false) ? qsTr(
                                                            "An identity column's sequence: it stays with its column") :
                                                        qsTr("Dropped with the column")
                font: Theme.font.uiSmall
                color: Theme.color.textMuted
                elide: Text.ElideRight
            }
        }

        Label {
            text: qsTr("Comment")
        }

        TextField {
            objectName: "sequenceCommentField"
            Layout.columnSpan: 3
            Layout.fillWidth: true
            enabled: root.editable
            text: root.values.comment ?? ""
            placeholderText: qsTr("Comment")
            Accessible.name: qsTr("Comment")
            onEditingFinished: root.editor.set("comment", text)
        }

        Label {
            visible: !root.editor.creating
            text: (root.values.nextNotCached ?? "") !== "" ? qsTr("Next value") : qsTr("Last value")
        }

        Label {
            objectName: "sequenceReached"
            Layout.columnSpan: 3
            Layout.fillWidth: true
            visible: !root.editor.creating
            text: root.reached !== "" ? root.reached : qsTr("Not used yet")
            font: root.reached !== "" ? Theme.font.code : Theme.font.ui
            color: root.reached !== "" ? Theme.color.textPrimary : Theme.color.textMuted
            elide: Text.ElideRight
            ToolTip.visible: reachedArea.containsMouse
            ToolTip.delay: 500
            ToolTip.text: (root.values.nextNotCached ?? "") !== "" ? qsTr(
                                                                         "The next value no connection has cached yet") :
                                                                     qsTr("The last value written: with a cache, the end of the values handed out so far")

            MouseArea {
                id: reachedArea

                anchors.fill: parent
                hoverEnabled: true
                acceptedButtons: Qt.NoButton
            }
        }
    }
}
