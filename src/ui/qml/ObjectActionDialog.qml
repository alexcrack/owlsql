// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// Drop…, Rename…, Refresh… and a sequence's Set Value… (specs/database-objects.md §1, §3.4): the
// statement, Cascade where the engine has it, run from here; on production a drop or a restart
// needs the tick (decision 194). Stays open with the error when it fails.
//   actionDialog.show(sessionId, path, "drop")
Dialog {
    id: root

    readonly property alias action: objectAction
    readonly property bool isProd: Sessions.info(objectAction.sessionId).level === "prod"
    readonly property bool dropping: objectAction.action === "drop"
    readonly property bool renaming: objectAction.action === "rename"
    readonly property bool restarting: objectAction.action === "restart"
    readonly property bool needsTick: (dropping || restarting) && isProd
    readonly property bool ready: objectAction.lockReason === "" && objectAction.statements.length
                                  > 0 && !objectAction.running

    // It ran: `oldPath` is where the object was, `path` where it is now (the same for a drop).
    signal done(string action, string sessionId, var oldPath, var path)

    function show(sessionId: string, path: var, kind: string) {
        objectAction.prepare(sessionId, path, kind);
        tick.checked = false;
        open();
    }

    function kindName(kind: string): string {
        return ({
                    matview: qsTr("materialized view"),
                    table: qsTr("table"),
                    function: qsTr("function"),
                    procedure: qsTr("procedure"),
                    trigger: qsTr("trigger"),
                    event: qsTr("event"),
                    sequence: qsTr("sequence"),
                    type: qsTr("type"),
                    extension: qsTr("extension")
                })[kind] ?? qsTr("view");
    }

    function titleText(): string {
        const name = objectAction.name;
        const kind = kindName(objectAction.kind);
        if (dropping)
            return qsTr("Drop %1 “%2”?").arg(kind).arg(name);
        if (renaming)
            return qsTr("Rename %1 “%2”").arg(kind).arg(name);
        if (restarting)
            return qsTr("Set the value of sequence “%1”").arg(name);
        return qsTr("Refresh %1 “%2”").arg(kind).arg(name);
    }

    objectName: "objectActionDialog"
    title: titleText()
    modal: true
    width: 560
    onOpened: {
        if (renaming) {
            nameField.forceActiveFocus();
            nameField.selectAll();
        } else if (restarting) {
            valueField.forceActiveFocus();
        }
    }

    ObjectAction {
        id: objectAction

        onDone: path => {
            root.done(objectAction.action, objectAction.sessionId, objectAction.path, path);
            root.close();
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: Theme.space.s

        Label {
            Layout.fillWidth: true
            visible: root.isProd
            wrapMode: Text.Wrap
            text: qsTr("“%1” is a production session.").arg(Sessions.info(
                                                                objectAction.sessionId).name ?? "")
        }

        RowLayout {
            Layout.fillWidth: true
            visible: root.renaming
            spacing: Theme.space.s

            Label {
                text: qsTr("New name")
            }

            TextField {
                id: nameField

                objectName: "objectActionName"
                Layout.fillWidth: true
                text: objectAction.newName
                enabled: !objectAction.running
                Accessible.name: qsTr("New name")
                onTextEdited: objectAction.newName = text
                onAccepted: if (root.ready)
                                objectAction.run()
            }
        }

        RowLayout {
            Layout.fillWidth: true
            visible: root.restarting
            spacing: Theme.space.s

            Label {
                text: qsTr("Next value")
            }

            TextField {
                id: valueField

                objectName: "objectActionValue"
                Layout.fillWidth: true
                text: objectAction.value
                placeholderText: qsTr("Its start value")
                enabled: !objectAction.running
                inputMethodHints: Qt.ImhFormattedNumbersOnly
                Accessible.name: qsTr("Next value")
                onTextEdited: objectAction.value = text
            }
        }

        CheckBox {
            objectName: "objectActionCascade"
            visible: objectAction.canCascade
            enabled: !objectAction.running
            text: qsTr("Cascade: also drop what depends on it (views, constraints…)")
            checked: objectAction.cascade
            onToggled: objectAction.cascade = checked
        }

        CheckBox {
            objectName: "objectActionConcurrently"
            visible: objectAction.action === "refresh"
            enabled: objectAction.canConcurrently && !objectAction.running
            text: objectAction.canConcurrently ? qsTr(
                                                     "Concurrently: readers aren't blocked while it runs") :
                                                 qsTr("Concurrently (needs a unique index on columns, and rows)")
            checked: objectAction.concurrently
            onToggled: objectAction.concurrently = checked
        }

        Label {
            objectName: "objectActionReason"
            Layout.fillWidth: true
            visible: text !== ""
            text: objectAction.lockReason !== "" ? objectAction.lockReason :
                                                   objectAction.previewError
            color: objectAction.loading ? Theme.color.textMuted : Theme.color.danger
            wrapMode: Text.Wrap
        }

        Repeater {
            model: objectAction.destructive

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
            Layout.preferredHeight: 120
            visible: objectAction.statements.length > 0

            TextArea {
                id: sqlText

                objectName: "objectActionSql"
                readOnly: true
                selectByMouse: true
                font: Theme.font.code
                wrapMode: TextEdit.Wrap
                text: objectAction.statements.join(";\n\n") + (objectAction.statements.length > 0
                                                               ? ";" : "")
            }
        }

        CodeHighlighter {
            textDocument: sqlText.textDocument
            language: "sql:" + (Sessions.info(objectAction.sessionId).driverId ?? "")
            dark: Theme.dark
        }

        Label {
            objectName: "objectActionError"
            Layout.fillWidth: true
            visible: objectAction.error !== ""
            text: qsTr("Failed: %1").arg(objectAction.error)
            color: Theme.color.danger
            wrapMode: Text.Wrap
        }

        CheckBox {
            id: tick

            objectName: "objectActionTick"
            visible: root.needsTick
            text: root.restarting ? qsTr("I understand values may be given out again") : qsTr(
                                        "I understand the %1 is dropped").arg(root.kindName(
                                                                                  objectAction.kind))
        }
    }

    footer: DialogButtonBox {
        Button {
            text: qsTr("Cancel")
            enabled: !objectAction.running
            DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
        }

        Button {
            objectName: "objectActionConfirm"
            text: root.dropping ? qsTr("Drop") : root.renaming ? qsTr("Rename") : root.restarting ? qsTr(
                                                                                                        "Set Value") :
                                                                                                    qsTr("Refresh")
            variant: root.dropping ? "danger" : "primary"
            enabled: root.ready && (!root.needsTick || tick.checked)
            onClicked: objectAction.run()
        }
    }
}
