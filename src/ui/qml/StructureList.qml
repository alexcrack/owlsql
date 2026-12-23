// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// A read-only list for the structure tab's sections (decisions 212, 218): a header row and one
// row per item. `columns`: [{ title, width (px; 0 = fill), mono, accent, muted }]; `rows`:
// arrays of cells, each a text or { text, color, sql, parts }:
//   color   the text's color (a type's, say)
//   sql     highlighted as SQL for `language`
//   parts   [{ icon, iconColor, text }] side by side (key marks: a key icon and "PK")
// `rowStates`: per row, a staged edit ("new", "edited", "removed"; decision 212) that tints it.
// `numbered`: the rows' numbers in a first column.
Rectangle {
    id: root

    property var columns: []
    property var rows: []
    property var rowStates: []
    property string emptyText
    property int currentRow: -1

    // A row double-clicked.
    signal activated(int row)
    property bool numbered: false
    // "sql:<driver>" for cells with sql.
    property string language: "sql"

    readonly property int numberWidth: numberMetrics.advanceWidth(String(Math.max(rows.length, 9)))
                                       + 2

    FontMetrics {
        id: numberMetrics

        font: Theme.font.grid
    }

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

                Label {
                    Layout.preferredWidth: root.numberWidth
                    visible: root.numbered
                    horizontalAlignment: Text.AlignRight
                    text: "#"
                    font: Theme.font.uiSmall
                    color: Theme.color.textMuted
                }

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
                    onDoubleTapped: root.activated(rowItem.index)
                }

                RowLayout {
                    anchors.fill: parent
                    anchors.leftMargin: Theme.space.m
                    anchors.rightMargin: Theme.space.m
                    spacing: Theme.space.m

                    Label {
                        objectName: "rowNumber"
                        Layout.preferredWidth: root.numberWidth
                        visible: root.numbered
                        horizontalAlignment: Text.AlignRight
                        text: rowItem.index + 1
                        font: Theme.font.grid
                        color: Theme.color.textMuted
                    }

                    Repeater {
                        model: root.columns

                        delegate: RowLayout {
                            id: cell

                            required property var modelData
                            required property int index

                            readonly property var value: rowItem.modelData[index] ?? ""
                            readonly property bool rich: typeof value === "object"
                            readonly property string text: rich ? (value.text ?? "") : String(value)
                            readonly property bool sql: rich && (value.sql ?? false)
                            readonly property var parts: rich && value.parts ? value.parts : [
                                                                                   {
                                                                                       text: cell.text
                                                                                   }
                                                                               ]
                            readonly property font cellFont: modelData.mono ? Theme.font.grid :
                                                                              Theme.font.ui
                            readonly property color textColor: rich && value.color ? value.color :
                                                                                     modelData.accent
                                                                                     ? Theme.color.accentText :
                                                                                       modelData.muted
                                                                                       ? Theme.color.textSecondary :
                                                                                         Theme.color.textPrimary

                            Layout.preferredWidth: modelData.width > 0 ? modelData.width : -1
                            Layout.fillWidth: modelData.width === 0
                            spacing: Theme.space.xs

                            Repeater {
                                model: cell.sql ? [] : cell.parts

                                delegate: RowLayout {
                                    id: part

                                    required property var modelData
                                    required property int index

                                    Layout.fillWidth: part.index === cell.parts.length - 1
                                    spacing: Theme.space.xxs

                                    OwlIcon {
                                        visible: (part.modelData.icon ?? "") !== ""
                                        name: part.modelData.icon ?? ""
                                        size: Theme.size.iconSmall
                                        color: part.modelData.iconColor ?? cell.textColor
                                    }

                                    Label {
                                        id: partLabel

                                        Layout.fillWidth: part.index === cell.parts.length - 1
                                        visible: text !== ""
                                        text: part.modelData.text ?? ""
                                        font.family: cell.cellFont.family
                                        font.pixelSize: cell.cellFont.pixelSize
                                        font.strikeout: rowItem.rowState === "removed"
                                        color: cell.textColor
                                        elide: Text.ElideRight
                                        maximumLineCount: 1

                                        ToolTip.visible: partHover.hovered && partLabel.truncated
                                        ToolTip.text: partLabel.text

                                        HoverHandler {
                                            id: partHover
                                        }
                                    }
                                }
                            }

                            // SQL: one line, highlighted, cut at the cell's edge.
                            Item {
                                Layout.fillWidth: true
                                Layout.fillHeight: true
                                visible: cell.sql
                                clip: true

                                TextEdit {
                                    id: sqlText

                                    objectName: cell.sql ? "sqlCell" : ""
                                    anchors.verticalCenter: parent.verticalCenter
                                    readOnly: true
                                    activeFocusOnPress: false
                                    selectByMouse: false
                                    textFormat: TextEdit.PlainText
                                    text: cell.sql ? cell.text.replace(/\s*\n\s*/g, " ") : ""
                                    font.family: cell.cellFont.family
                                    font.pixelSize: cell.cellFont.pixelSize
                                    font.strikeout: rowItem.rowState === "removed"
                                    color: cell.textColor
                                }

                                CodeHighlighter {
                                    textDocument: sqlText.textDocument
                                    language: cell.sql ? root.language : ""
                                    dark: Theme.dark
                                }

                                ToolTip.visible: sqlHover.hovered && sqlText.implicitWidth > width
                                ToolTip.text: cell.text

                                HoverHandler {
                                    id: sqlHover
                                }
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
