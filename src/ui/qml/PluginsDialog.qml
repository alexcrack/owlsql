// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// Help → Plugins (specs/plugins.md §4): every feature plugin found when OwlSql started, loaded or
// not: its name, version and what it does, or why it didn't load; what `owlsql --list-plugins`
// prints.
Dialog {
    id: root

    title: qsTr("Plugins")
    modal: true
    standardButtons: Dialog.Ok
    width: 560
    height: 440

    ColumnLayout {
        anchors.fill: parent
        spacing: Theme.space.s

        Rectangle {
            Layout.fillWidth: true
            Layout.fillHeight: true
            radius: Theme.radius.control
            color: Theme.color.bgCanvas
            border.color: Theme.color.borderSubtle

            ListView {
                id: list

                objectName: "pluginList"
                anchors.fill: parent
                anchors.margins: 1
                clip: true
                model: Plugins.installed
                boundsBehavior: Flickable.StopAtBounds
                ScrollBar.vertical: ScrollBar {}

                delegate: Item {
                    id: entry

                    required property var modelData
                    required property int index

                    width: ListView.view.width
                    implicitHeight: content.implicitHeight + 2 * Theme.space.m

                    ColumnLayout {
                        id: content

                        anchors.left: parent.left
                        anchors.right: parent.right
                        anchors.verticalCenter: parent.verticalCenter
                        anchors.leftMargin: Theme.space.m
                        anchors.rightMargin: Theme.space.m
                        spacing: Theme.space.xs

                        RowLayout {
                            Layout.fillWidth: true
                            spacing: Theme.space.s

                            Label {
                                text: entry.modelData.name
                                font: Theme.font.title
                                textFormat: Text.PlainText
                                elide: Text.ElideRight
                                Layout.maximumWidth: content.width * 0.6
                            }
                            Label {
                                visible: entry.modelData.version !== ""
                                text: entry.modelData.version
                                color: Theme.color.textMuted
                                textFormat: Text.PlainText
                            }
                            Item {
                                Layout.fillWidth: true
                            }
                            Label {
                                objectName: "pluginStatus"
                                text: entry.modelData.loaded ? qsTr("Loaded") : qsTr("Not loaded")
                                color: entry.modelData.loaded ? Theme.color.success :
                                                                Theme.color.danger
                                font: Theme.font.uiSmall
                            }
                        }
                        Label {
                            Layout.fillWidth: true
                            text: entry.modelData.description !== "" ? entry.modelData.description :
                                                                       qsTr("No description.")
                            color: entry.modelData.description !== "" ? Theme.color.textSecondary :
                                                                        Theme.color.textMuted
                            textFormat: Text.PlainText
                            wrapMode: Text.Wrap
                        }
                        Label {
                            objectName: "pluginProblem"
                            Layout.fillWidth: true
                            visible: !entry.modelData.loaded
                            text: entry.modelData.problem
                            color: Theme.color.danger
                            textFormat: Text.PlainText
                            wrapMode: Text.Wrap
                        }
                        Label {
                            Layout.fillWidth: true
                            text: entry.modelData.file
                            color: Theme.color.textMuted
                            font: Theme.font.uiSmall
                            textFormat: Text.PlainText
                            elide: Text.ElideMiddle
                        }
                    }

                    Rectangle {
                        anchors.bottom: parent.bottom
                        width: parent.width
                        height: 1
                        visible: entry.index < list.count - 1
                        color: Theme.color.borderSubtle
                    }
                }

                Label {
                    anchors.centerIn: parent
                    width: parent.width - 2 * Theme.space.m
                    visible: list.count === 0
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    color: Theme.color.textMuted
                    text: qsTr("No plugins are installed.")
                }
            }
        }

        Label {
            objectName: "pluginDirectories"
            Layout.fillWidth: true
            text: Plugins.directories.length > 0 ? qsTr("Loaded at startup from %1").arg(
                                                       Plugins.directories.join(", ")) : qsTr(
                                                       "Plugins load at startup.")
            color: Theme.color.textMuted
            font: Theme.font.uiSmall
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
        }
    }
}
