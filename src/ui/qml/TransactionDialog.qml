// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import OwlSql.Style
import OwlSql.Theme

// An open transaction in the way (closing a tab): Commit / Rollback / Cancel (decision 211).
Dialog {
    id: root

    property string text
    property bool canCommit: true

    signal commitRequested
    signal rollbackRequested

    modal: true
    width: 440

    Label {
        anchors.left: parent.left
        anchors.right: parent.right
        text: root.text
        wrapMode: Text.Wrap
    }

    footer: DialogButtonBox {
        Button {
            text: qsTr("Cancel")
            DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
        }

        Button {
            objectName: "closeTxRollback"
            text: qsTr("Roll Back")
            variant: "danger"
            onClicked: {
                root.close();
                root.rollbackRequested();
            }
        }

        Button {
            objectName: "closeTxCommit"
            visible: root.canCommit
            text: qsTr("Commit")
            variant: "primary"
            onClicked: {
                root.close();
                root.commitRequested();
            }
        }
    }
}
