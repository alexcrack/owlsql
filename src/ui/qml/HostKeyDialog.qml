// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Layouts
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// The SSH server's host key is not known yet (ssh-tunnels.md §4): its fingerprint, to compare
// with the one the server's administrator gives. Trusting it adds it to OwlSql's known_hosts and
// connects; Cancel leaves the session closed. For the Test button, `requestId` is "".
Dialog {
    id: root

    property string requestId
    property string sessionName
    property string host
    property string keyType
    property string fingerprint

    function ask(id: string, name: string, hostName: string, type: string, print: string) {
        requestId = id;
        sessionName = name;
        host = hostName;
        keyType = type;
        fingerprint = print;
        open();
    }

    title: qsTr("Unknown SSH server")
    modal: true
    width: 560
    onOpened: fingerprintField.cursorPosition = 0 // its start, "SHA256:", in view
    onAccepted: Sessions.trustHostKey(requestId)
    onRejected: {
        if (requestId !== "")
            Sessions.close(requestId);
    }

    ColumnLayout {
        anchors.left: parent.left
        anchors.right: parent.right
        spacing: Theme.space.m

        Label {
            Layout.fillWidth: true
            text: qsTr(
                      "OwlSql has not connected to %1 before. Check that its key fingerprint is the one you expect before you trust it.").arg(
                      root.host)
            wrapMode: Text.Wrap
        }

        GridLayout {
            Layout.fillWidth: true
            columns: 2
            columnSpacing: Theme.space.m
            rowSpacing: Theme.space.xs

            Label {
                text: qsTr("Key type")
                color: Theme.color.textSecondary
            }

            Label {
                text: root.keyType
                font: Theme.font.code
            }

            Label {
                text: qsTr("Fingerprint")
                color: Theme.color.textSecondary
            }

            TextField {
                id: fingerprintField

                objectName: "hostKeyFingerprint"
                Layout.fillWidth: true
                text: root.fingerprint
                font: Theme.font.code
                readOnly: true
                selectByMouse: true
                Accessible.name: qsTr("Fingerprint")
            }
        }
    }

    footer: DialogButtonBox {
        Button {
            text: qsTr("Cancel")
            DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
        }

        Button {
            objectName: "trustHostKey"
            text: qsTr("Trust and Connect")
            variant: "primary"
            DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
        }
    }
}
