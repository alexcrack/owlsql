// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import OwlSql.Style
import OwlSql.Theme

// Safety guard before a run (driver-api.md §9, decision 015): lists the statements that write,
// change the schema or touch every row. On prod, an UPDATE / DELETE without WHERE or a TRUNCATE
// needs the override box ticked before Run is enabled.
Dialog {
    id: root

    // QueryRunner.review(): { level, blocked, items: [{ index, sql, kind }] }
    property var review: ({
                              level: "",
                              confirm: false,
                              blocked: false,
                              items: []
                          })
    property string sessionName

    signal confirmed

    function ask(review: var, sessionName: string) {
        root.review = review;
        root.sessionName = sessionName;
        override.checked = false;
        open();
    }

    function kindText(kind: string): string {
        switch (kind) {
        case "unbounded":
            return qsTr("every row");
        case "ddl":
            return qsTr("schema");
        default:
            return qsTr("write");
        }
    }

    title: root.review.level === "prod" ? qsTr("Run on production?") : qsTr("Run on every row?")
    modal: true
    width: 520
    onAccepted: root.confirmed()

    footer: DialogButtonBox {
        Button {
            text: qsTr("Cancel")
            DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
        }

        Button {
            objectName: "guardRun"
            text: qsTr("Run")
            variant: "danger"
            enabled: !root.review.blocked || override.checked
            DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: Theme.space.m

        Label {
            Layout.fillWidth: true
            wrapMode: Text.Wrap
            text: root.review.level === "prod" ? qsTr(
                                                     "“%1” is a production session. These statements change data or the schema:").arg(
                                                     root.sessionName) : qsTr(
                                                     "These statements change every row of a table:")
        }

        Repeater {
            model: root.review.items

            delegate: RowLayout {
                id: item

                required property var modelData

                Layout.fillWidth: true
                spacing: Theme.space.s

                Rectangle {
                    Layout.alignment: Qt.AlignTop
                    implicitWidth: kindLabel.implicitWidth + 2 * Theme.space.s
                    implicitHeight: kindLabel.implicitHeight + Theme.space.xxs * 2
                    radius: Theme.radius.control
                    color: item.modelData.kind === "unbounded" ? Theme.color.dangerSubtle :
                                                                 Theme.color.bgSunken

                    Label {
                        id: kindLabel

                        anchors.centerIn: parent
                        text: root.kindText(item.modelData.kind)
                        font: Theme.font.uiTiny
                        color: item.modelData.kind === "unbounded" ? Theme.color.danger :
                                                                     Theme.color.textSecondary
                    }
                }

                Label {
                    Layout.fillWidth: true
                    text: item.modelData.sql
                    font: Theme.font.code
                    elide: Text.ElideRight
                    maximumLineCount: 2
                    wrapMode: Text.Wrap
                }
            }
        }

        CheckBox {
            id: override

            objectName: "guardOverride"
            visible: root.review.blocked
            text: qsTr("I mean it: change every row on production")
        }
    }
}
