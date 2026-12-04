// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Layouts
import OwlSql.Style
import OwlSql.Theme

// The statements Apply runs for staged grid edits, as they run (literals inlined;
// specs/data-grid.md §5.3). On production Apply goes through here (`confirming`). Accepted:
// apply them.
Dialog {
    id: root

    property bool confirming: false
    property var statements: []
    property bool applying
    property string sessionName

    function show(statements: var, confirming: bool) {
        root.confirming = confirming;
        root.statements = statements;
        open();
    }

    objectName: "previewDialog"
    title: confirming ? qsTr("Apply on production?") : qsTr("Pending Changes")
    modal: true

    ColumnLayout {
        anchors.fill: parent
        spacing: Theme.space.s

        Label {
            Layout.fillWidth: true
            visible: root.confirming
            wrapMode: Text.Wrap
            text: qsTr("“%1” is a production session. These statements run in one transaction:").arg(
                      root.sessionName)
        }

        ScrollView {
            Layout.fillWidth: true
            Layout.fillHeight: true

            TextArea {
                id: previewSql

                objectName: "previewSql"
                readOnly: true
                selectByMouse: true
                font: Theme.font.code
                wrapMode: TextEdit.Wrap
                text: root.statements.join(";\n") + (root.statements.length > 0 ? ";" : "")
            }
        }
    }

    footer: DialogButtonBox {
        Button {
            text: qsTr("Copy")
            DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
            onClicked: {
                previewSql.selectAll();
                previewSql.copy();
                previewSql.deselect();
            }
        }

        Button {
            text: qsTr("Close")
            DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
        }

        Button {
            text: qsTr("Apply")
            variant: root.confirming ? "danger" : "primary"
            enabled: root.statements.length > 0 && !root.applying
            DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
        }
    }
}
