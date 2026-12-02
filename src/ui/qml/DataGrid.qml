// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Templates as T
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// Read-only data grid over a ResultModel (specs/data-grid.md §1, §4, §10): column headers with
// type hints and key marks, row numbers, cell selection and keyboard navigation, NULL / type /
// truncation display, Ctrl+C copy. Shared by object tabs and (later) query results.
Item {
    id: root

    required property ResultModel model
    property bool colorByType: Settings.value("grid.colorByType")
    // { count, numeric, sum, avg, min, max } of the selected cells.
    readonly property var stats: _stats

    property var _stats: ({
                              count: 0
                          })

    function copySelection() {
        const indexes = table.selectionModel.selectedIndexes;
        if (indexes.length > 0)
            root.model.copy(indexes);
        else if (table.selectionModel.currentIndex.valid)
            root.model.copy([table.selectionModel.currentIndex]);
    }

    function selectAll() {
        if (root.model.rowCount === 0 || root.model.columnCount === 0)
            return;
        table.selectionModel.select(table.index(0, 0), ItemSelectionModel.ClearAndSelect
                                    | ItemSelectionModel.Columns);
        for (let c = 1; c < root.model.columnCount; ++c)
            table.selectionModel.select(table.index(0, c), ItemSelectionModel.Select
                                        | ItemSelectionModel.Columns);
    }

    function focusGrid() {
        table.forceActiveFocus();
    }

    function _updateStats() {
        const indexes = table.selectionModel.selectedIndexes;
        _stats = indexes.length > 1 ? root.model.stats(indexes) : {
                                          count: indexes.length
                                      };
    }

    clip: true

    Connections {
        target: root.model

        // A new page or result: other columns, other rows.
        function onLayoutReset() {
            table.clearColumnWidths();
            table.selectionModel.clear();
            table.positionViewAtCell(Qt.point(0, 0), TableView.Contain);
            root._updateStats();
        }
    }

    FontMetrics {
        id: metrics

        font: Theme.font.grid
    }

    Rectangle {
        anchors.fill: header
        color: Theme.color.bgSurface
    }

    Rectangle {
        anchors.fill: rowNumbers
        color: Theme.color.bgSurface
    }

    T.HorizontalHeaderView {
        id: header

        anchors.left: table.left
        anchors.right: table.right
        anchors.top: parent.top
        height: Math.round(Theme.size.row * 1.5)
        syncView: table
        clip: true
        resizableColumns: true
        boundsBehavior: Flickable.StopAtBounds

        delegate: Rectangle {
            id: headerCell

            required property int column
            required property string display
            required property string typeName
            required property bool isPrimaryKey

            implicitWidth: 80
            implicitHeight: Math.round(Theme.size.row * 1.5)
            color: Theme.color.bgSurface

            Rectangle {
                anchors.right: parent.right
                width: 1
                height: parent.height
                color: Theme.color.borderSubtle
            }

            Rectangle {
                anchors.bottom: parent.bottom
                width: parent.width
                height: 1
                color: Theme.color.borderDefault
            }

            Column {
                anchors.left: parent.left
                anchors.right: parent.right
                anchors.verticalCenter: parent.verticalCenter
                anchors.leftMargin: Theme.space.s
                anchors.rightMargin: Theme.space.s

                Row {
                    width: parent.width
                    spacing: Theme.space.xxs

                    OwlIcon {
                        anchors.verticalCenter: parent.verticalCenter
                        visible: headerCell.isPrimaryKey
                        name: "key"
                        size: Theme.size.iconSmall
                        color: Theme.color.warning
                    }

                    Label {
                        width: parent.width - (headerCell.isPrimaryKey ? Theme.size.iconSmall
                                                                         + Theme.space.xxs : 0)
                        text: headerCell.display
                        font.weight: Font.DemiBold
                        elide: Text.ElideRight
                    }
                }

                Label {
                    width: parent.width
                    text: headerCell.typeName
                    font: Theme.font.uiTiny
                    color: Theme.color.textMuted
                    elide: Text.ElideRight
                }
            }

            ToolTip.visible: headerHover.hovered
            ToolTip.delay: 700
            ToolTip.text: headerCell.display + " " + headerCell.typeName

            HoverHandler {
                id: headerHover
            }
        }
    }

    T.VerticalHeaderView {
        id: rowNumbers

        anchors.top: table.top
        anchors.bottom: table.bottom
        anchors.left: parent.left
        width: Math.max(36, metrics.advanceWidth(String(root.model.rowCount > 0
                                                        ? root.model.headerData(root.model.rowCount
                                                                                - 1, Qt.Vertical) :
                                                          "0")) + 2 * Theme.space.s)
        syncView: table
        clip: true
        boundsBehavior: Flickable.StopAtBounds

        delegate: Rectangle {
            id: rowCell

            required property string display

            implicitWidth: rowNumbers.width
            implicitHeight: Theme.size.row
            color: Theme.color.bgSurface

            Rectangle {
                anchors.right: parent.right
                width: 1
                height: parent.height
                color: Theme.color.borderDefault
            }

            Label {
                anchors.fill: parent
                anchors.rightMargin: Theme.space.s
                text: rowCell.display
                horizontalAlignment: Text.AlignRight
                verticalAlignment: Text.AlignVCenter
                font: Theme.font.grid
                color: Theme.color.textMuted
            }
        }
    }

    TableView {
        id: table

        objectName: "dataGridTable"
        anchors.left: rowNumbers.right
        anchors.top: header.bottom
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        clip: true
        model: root.model
        boundsBehavior: Flickable.StopAtBounds
        selectionModel: ItemSelectionModel {}
        selectionBehavior: TableView.SelectCells
        selectionMode: TableView.ExtendedSelection
        editTriggers: TableView.NoEditTriggers
        keyNavigationEnabled: true
        pointerNavigationEnabled: true
        resizableColumns: true
        activeFocusOnTab: true
        columnWidthProvider: column => {
            const explicit = table.explicitColumnWidth(column);
            if (explicit >= 0)
                return explicit;
            const chars = root.model.widthHint(column);
            return Math.round(Math.min(400, Math.max(64, chars * metrics.averageCharacterWidth + 2
                                                     * Theme.space.s + 4)));
        }
        ScrollBar.vertical: ScrollBar {}
        ScrollBar.horizontal: ScrollBar {}
        Accessible.role: Accessible.Table
        Accessible.name: qsTr("Data")

        Keys.onPressed: event => {
            if (event.matches(StandardKey.Copy)) {
                root.copySelection();
                event.accepted = true;
            } else if (event.matches(StandardKey.SelectAll)) {
                root.selectAll();
                event.accepted = true;
            }
        }

        Connections {
            target: table.selectionModel

            function onSelectionChanged() {
                root._updateStats();
            }
        }

        delegate: Rectangle {
            id: cell

            required property bool current
            required property bool selected
            required property string display
            required property bool isNull
            required property bool isTruncated
            required property string category
            required property bool alignRight

            implicitWidth: 80
            implicitHeight: Theme.size.row
            color: selected ? Theme.color.bgSelected : "transparent"

            Rectangle {
                anchors.right: parent.right
                width: 1
                height: parent.height
                color: Theme.color.borderSubtle
            }

            Rectangle {
                anchors.bottom: parent.bottom
                width: parent.width
                height: 1
                color: Theme.color.borderSubtle
            }

            Rectangle {
                anchors.fill: parent
                visible: cell.current
                color: "transparent"
                border.width: 1
                border.color: Theme.color.accentLine
            }

            Text {
                anchors.fill: parent
                anchors.leftMargin: Theme.space.s
                anchors.rightMargin: Theme.space.s
                text: cell.display
                font.family: Theme.font.grid.family
                font.pixelSize: Theme.font.grid.pixelSize
                font.italic: cell.isNull
                font.features: {
                    "tnum": 1
                }
                elide: Text.ElideRight
                verticalAlignment: Text.AlignVCenter
                horizontalAlignment: cell.alignRight ? Text.AlignRight : cell.category
                                                       === "boolean" ? Text.AlignHCenter :
                                                                       Text.AlignLeft
                color: {
                    if (cell.isNull)
                        return Theme.color.textMuted;
                    if (!root.colorByType)
                        return Theme.color.textPrimary;
                    switch (cell.category) {
                    case "number":
                        return Theme.color.gridNumber;
                    case "date":
                        return Theme.color.gridDate;
                    case "boolean":
                        return Theme.color.gridBoolean;
                    case "json":
                        return Theme.color.gridJson;
                    case "binary":
                        return Theme.color.gridBinary;
                    default:
                        return Theme.color.textPrimary;
                    }
                }
            }
        }
    }

    Menu {
        id: cellMenu

        MenuItem {
            text: qsTr("Copy")
            onTriggered: root.copySelection()
        }
        MenuItem {
            text: qsTr("Select All")
            onTriggered: root.selectAll()
        }
    }

    TapHandler {
        target: table
        acceptedButtons: Qt.RightButton
        onTapped: point => {
            const cellPos = table.cellAtPosition(table.mapFromItem(root, point.position), true);
            const index = table.index(cellPos.y, cellPos.x);
            if (index.valid && !table.selectionModel.isSelected(index))
                table.selectionModel.setCurrentIndex(index, ItemSelectionModel.ClearAndSelect);
            cellMenu.popup(root, point.position);
        }
    }
}
