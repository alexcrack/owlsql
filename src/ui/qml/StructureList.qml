// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import OwlSql.Style
import OwlSql.Theme

// A read-only list for the structure tab's sections (decision 212): a header row and one row per
// item, cells as text. `columns`: [{ title, width (px; 0 = fill), mono }]; `rows`: arrays of
// cell texts; `rowStates`: per row, a staged edit ("new", "edited", "removed"; decision 212)
// that tints it.
Rectangle {
    id: root

    property var columns: []
    property var rows: []
    property var rowStates: []
    property string emptyText
    property int currentRow: -1

    color: Theme.color.bgCanvas
    clip: true // fixed-width columns may not fit next to a side panel

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        Rectangle {
            Layout.fillWidth: true
            implicitHeight: Theme.size.row
            color: Theme.color.bgSunken

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: Theme.space.m
                anchors.rightMargin: Theme.space.m
                spacing: Theme.space.m

                Repeater {
                    model: root.columns

                    delegate: Label {
                        required property var modelData

                        Layout.preferredWidth: modelData.width > 0 ? modelData.width : -1
                        Layout.fillWidth: modelData.width === 0
                        text: modelData.title
                        font: Theme.font.uiSmall
                        color: Theme.color.textMuted
                        elide: Text.ElideRight
                    }
                }
            }

            Rectangle {
                anchors.bottom: parent.bottom
                width: parent.width
                height: 1
                color: Theme.color.borderSubtle
            }
        }

        ListView {
            id: list

            objectName: "structureRows"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            model: root.rows
            boundsBehavior: Flickable.StopAtBounds
            ScrollBar.vertical: ScrollBar {}

            delegate: Rectangle {
                id: rowItem

                required property var modelData
                required property int index

                readonly property string rowState: root.rowStates[rowItem.index] ?? ""

                width: ListView.view.width
                implicitHeight: Theme.size.row + Theme.space.xs
                color: rowItem.index === root.currentRow ? Theme.color.bgSelected : rowHover.hovered
                                                           ? Theme.color.bgHover : rowItem.rowState
                                                             === "new" ? Theme.color.successSubtle :
                                                                         rowItem.rowState
                                                                         === "edited"
                                                                         ? Theme.color.warningSubtle :
                                                                           rowItem.rowState
                                                                           === "removed"
                                                                           ? Theme.color.dangerSubtle :
                                                                             "transparent"

                HoverHandler {
                    id: rowHover
                }

                TapHandler {
                    onTapped: root.currentRow = rowItem.index
                }

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: Theme.space.m
                    anchors.rightMargin: Theme.space.m
                    spacing: Theme.space.m

                    Repeater {
                        model: root.columns

                        delegate: Label {
                            id: cell

                            required property var modelData
                            required property int index

                            Layout.preferredWidth: modelData.width > 0 ? modelData.width : -1
                            Layout.fillWidth: modelData.width === 0
                            text: rowItem.modelData[index] ?? ""
                            font.family: (modelData.mono ? Theme.font.grid : Theme.font.ui).family
                            font.pixelSize: (modelData.mono ? Theme.font.grid :
                                                              Theme.font.ui).pixelSize

                            font.strikeout: rowItem.rowState === "removed"
                            color: modelData.accent ? Theme.color.accentText : modelData.muted
                                                      ? Theme.color.textSecondary :
                                                        Theme.color.textPrimary
                            elide: Text.ElideRight
                            maximumLineCount: 1

                            ToolTip.visible: cellHover.hovered && cell.truncated
                            ToolTip.text: cell.text

                            HoverHandler {
                                id: cellHover
                            }
                        }
                    }
                }

                Rectangle {
                    anchors.bottom: parent.bottom
                    width: parent.width
                    height: 1
                    color: Theme.color.borderSubtle
                }
            }

            Label {
                anchors.centerIn: parent
                visible: root.rows.length === 0 && root.emptyText !== ""
                text: root.emptyText
                color: Theme.color.textMuted
            }
        }
    }
}
