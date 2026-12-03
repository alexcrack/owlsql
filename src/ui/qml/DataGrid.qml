// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import QtQuick.Templates as T
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// Data grid over a ResultModel (specs/data-grid.md §1, §3, §4, §5, §8, §9, §10): column
// headers with type hints, key marks and sort order, row numbers, cell selection and keyboard
// navigation, NULL / type / truncation display, Ctrl+C and Copy as…, quick filters, column
// chooser, drag to reorder, resize and auto-fit; staged editing when the model is editable. Shared by object tabs and (later) query results;
// sorting and filtering need a `browser`.
Item {
    id: root

    required property ResultModel model
    property TableBrowser browser: null
    // Copy as… without a browser (query results): (indexes, format) => bool.
    property var copier: null
    property bool colorByType: Settings.value("grid.colorByType")
    // No editing while the owner can't take changes (an Apply running).
    property bool readOnly: false
    readonly property bool editable: model.editable && !readOnly

    // Ctrl+S in the grid.
    signal applyRequested
    // Value colour per type family (ResultModel.family; design-system.md §3.5): the theme's,
    // replaced by grid.colors.dark / grid.colors.light entries.
    readonly property var familyColors: {
        const custom = (Theme.dark ? _darkColors : _lightColors) ?? {};
        const colors = {
            integer: Theme.color.gridInteger,
            real: Theme.color.gridReal,
            text: Theme.color.gridText,
            binary: Theme.color.gridBinary,
            datetime: Theme.color.gridDate,
            spatial: Theme.color.gridSpatial,
            boolean: Theme.color.gridBoolean,
            json: Theme.color.gridJson,
            uuid: Theme.color.gridUuid,
            network: Theme.color.gridNetwork,
            other: Theme.color.textPrimary
        };
        for (const family in custom)
            colors[family] = custom[family];
        return colors;
    }
    // { count, numeric, sum, avg, min, max } of the selected cells.
    readonly property var stats: _stats
    // Column widths the user set, by name: { name: px }; kept across pages and reloads.
    property var columnWidths: ({})

    property var _stats: ({
                              count: 0
                          })
    property var _darkColors: Settings.value("grid.colors.dark")
    property var _lightColors: Settings.value("grid.colors.light")

    function _selection(): list<var> {
        const indexes = table.selectionModel.selectedIndexes;
        if (indexes.length > 0)
            return indexes;
        return table.selectionModel.currentIndex.valid ? [table.selectionModel.currentIndex] : [];
    }

    function copyAs(format: string) {
        const indexes = _selection();
        if (indexes.length === 0)
            return;
        if (root.browser)
            root.browser.copyAs(indexes, format);
        else if (root.copier)
            root.copier(indexes, format);
    }

    // Its place in the sort (1-based) and direction: { position, descending }; position 0: unsorted.
    function sortOf(name: string): var {
        const keys = root.browser ? root.browser.sort : [];
        for (let i = 0; i < keys.length; ++i) {
            if (keys[i].column === name)
                return {
                    position: i + 1,
                    descending: keys[i].descending,
                    count: keys.length
                };
        }
        return {
            position: 0,
            descending: false,
            count: keys.length
        };
    }

    function _fitWidth(column: int): int {
        const chars = root.model.widthHint(column);
        return Math.round(Math.max(64, chars * metrics.averageCharacterWidth + 2 * Theme.space.s
                                   + 4));

    }

    function autoFit(column: int) {
        const name = root.model.columnName(column);
        const width = Math.min(600, _fitWidth(column));
        table.setColumnWidth(column, width);
        const widths = Object.assign({}, root.columnWidths);
        widths[name] = width;
        root.columnWidths = widths;
    }

    function autoFitAll() {
        table.clearColumnWidths();
        root.columnWidths = {};
        table.forceLayout();
    }

    function openFilter(column: int) {
        if (!root.browser)
            return;
        filterPopup.column = root.model.columnName(column);
        filterPopup.open();
    }

    function openColumnChooser() {
        columnChooser.open();
    }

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

    // Editing (specs/data-grid.md §4, §5): the changes are staged in the model.
    function editCurrent() {
        const index = table.selectionModel.currentIndex;
        if (root.editable && index.valid && root.model.isCellEditable(index.row, index.column))
            table.edit(index);
    }

    function _goTo(row: int, column: int) {
        const index = table.index(row, column);
        table.selectionModel.setCurrentIndex(index, ItemSelectionModel.ClearAndSelect);
        table.positionViewAtCell(Qt.point(column, row), TableView.Contain);
        table.forceActiveFocus();
    }

    function setNullSelection() {
        if (root.editable)
            root.model.setNull(root._selection());
    }

    function insertRow() {
        if (!root.editable)
            return;
        const row = root.model.insertRow();
        if (row >= 0)
            Qt.callLater(() => root._goTo(row, 0));
    }

    function duplicateSelection() {
        if (!root.editable)
            return;
        const row = root.model.duplicateRows(root._selection());
        if (row >= 0)
            Qt.callLater(() => root._goTo(row, 0));
    }

    function deleteSelection() {
        if (root.editable)
            root.model.deleteRows(root._selection());
    }

    function revertSelection() {
        if (root.editable)
            root.model.revertRows(root._selection());
    }

    function _updateStats() {
        const indexes = table.selectionModel.selectedIndexes;
        _stats = indexes.length > 1 ? root.model.stats(indexes) : {
                                          count: indexes.length
                                      };
    }

    clip: true

    // settings.json edits apply live.
    Connections {
        target: Settings

        function onValueChanged(key: string, value: var) {
            if (key === "grid.colorByType")
                root.colorByType = value;
            else if (key === "grid.colors.dark")
                root._darkColors = value;
            else if (key === "grid.colors.light")
                root._lightColors = value;
        }
    }

    Connections {
        target: root.model

        // A new page or result: other columns, other rows (widths come back by name).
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
        movableColumns: true
        boundsBehavior: Flickable.StopAtBounds

        delegate: Rectangle {
            id: headerCell

            required property int column
            required property string display
            required property string typeName
            required property bool isPrimaryKey
            readonly property var sortKey: root.sortOf(display)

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
                                                                         + Theme.space.xxs : 0) - (
                                   sortMark.visible ? sortMark.width + Theme.space.xxs : 0)
                        text: headerCell.display
                        font.weight: Font.DemiBold
                        elide: Text.ElideRight
                    }

                    Row {
                        id: sortMark

                        anchors.verticalCenter: parent.verticalCenter
                        visible: headerCell.sortKey.position > 0

                        OwlIcon {
                            anchors.verticalCenter: parent.verticalCenter
                            name: headerCell.sortKey.descending ? "sort-descending" :
                                                                  "sort-ascending"
                            size: Theme.size.iconSmall
                            color: Theme.color.accentText
                        }

                        Label {
                            anchors.verticalCenter: parent.verticalCenter
                            visible: headerCell.sortKey.count > 1
                            text: headerCell.sortKey.position
                            font: Theme.font.uiTiny
                            color: Theme.color.accentText
                        }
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
            ToolTip.text: headerCell.display + " " + headerCell.typeName + (root.browser ? "\n" + qsTr(
                                                                                               "Click to sort, Shift+click to add a sort key") :
                                                                                           "")

            HoverHandler {
                id: headerHover
            }

            // Click: sort (Shift adds a key); right-click: the column menu.
            TapHandler {
                acceptedButtons: Qt.LeftButton
                onTapped: (point, button) => {
                    if (root.browser && point.position.x < headerCell.width - 6)
                        root.browser.toggleSort(headerCell.display, point.modifiers
                                                & Qt.ShiftModifier);
                }
            }

            TapHandler {
                acceptedButtons: Qt.RightButton
                onTapped: point => headerMenu.show(headerCell.column, headerCell.mapToItem(root,
                                                                                           point.position))
            }

            // Double-click on the right border: fit the column to its contents.
            Item {
                anchors.right: parent.right
                anchors.rightMargin: -3
                width: 7
                height: parent.height

                TapHandler {
                    onDoubleTapped: root.autoFit(headerCell.column)
                }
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
            required property string editState
            required property string rowError

            implicitWidth: rowNumbers.width
            implicitHeight: Theme.size.row
            color: Theme.color.bgSurface

            ToolTip.visible: rowHover.hovered && rowCell.rowError !== ""
            ToolTip.text: rowCell.rowError

            HoverHandler {
                id: rowHover
            }

            // The row's staged change, as a bar on the left.
            Rectangle {
                anchors.left: parent.left
                width: 3
                height: parent.height
                visible: rowCell.editState !== "" || rowCell.rowError !== ""
                color: rowCell.rowError !== "" || rowCell.editState === "deleted"
                       ? Theme.color.danger : rowCell.editState === "inserted"
                         ? Theme.color.success : Theme.color.warning
            }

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
        editTriggers: root.editable ? TableView.DoubleTapped | TableView.EditKeyPressed
                                      | TableView.AnyKeyPressed : TableView.NoEditTriggers
        keyNavigationEnabled: true
        pointerNavigationEnabled: true
        resizableColumns: true
        activeFocusOnTab: true
        columnWidthProvider: column => {
            const explicit = table.explicitColumnWidth(column);
            if (explicit >= 0)
                return explicit;
            const saved = root.columnWidths[root.model.columnName(column)];
            if (saved !== undefined)
                return saved;
            return Math.min(400, root._fitWidth(column));
        }
        ScrollBar.vertical: ScrollBar {}
        ScrollBar.horizontal: ScrollBar {}
        Accessible.role: Accessible.Table
        Accessible.name: qsTr("Data")

        // A header drag moves the column in the model's order (kept by name), not just the view.
        onColumnMoved: (logicalIndex, oldVisualIndex, newVisualIndex) => {
            Qt.callLater(() => {
                table.clearColumnReordering();
                root.model.moveShownColumn(oldVisualIndex, newVisualIndex);
            });
        }

        // A resize: remember the width by name.
        onLayoutChanged: widthTimer.restart()

        Timer {
            id: widthTimer

            interval: 300
            onTriggered: {
                let widths = null;
                for (let c = 0; c < root.model.columnCount; ++c) {
                    const w = table.explicitColumnWidth(c);
                    const name = root.model.columnName(c);
                    if (w >= 0 && root.columnWidths[name] !== w) {
                        widths = widths ?? Object.assign({}, root.columnWidths);
                        widths[name] = w;
                    }
                }
                if (widths)
                    root.columnWidths = widths;
            }
        }

        Keys.onPressed: event => {
            const ctrl = (event.modifiers & Qt.ControlModifier) !== 0;
            const shift = (event.modifiers & Qt.ShiftModifier) !== 0;
            if (event.matches(StandardKey.Copy)) {
                root.copySelection();
            } else if (event.matches(StandardKey.SelectAll)) {
                root.selectAll();
            } else if (!root.editable) {
                return;
            } else if (event.key === Qt.Key_F2) {
                root.editCurrent();
            } else if (event.key === Qt.Key_Delete && ctrl) {
                root.deleteSelection();
            } else if (event.key === Qt.Key_Delete && !shift) {
                root.setNullSelection();
            } else if (event.key === Qt.Key_Insert && ctrl) {
                root.insertRow();
            } else if (event.key === Qt.Key_D && ctrl && !shift) {
                root.duplicateSelection();
            } else if (event.matches(StandardKey.Redo) || (event.key === Qt.Key_Z && ctrl
                                                           && shift)) {
                root.model.redo();
            } else if (event.matches(StandardKey.Undo)) {
                root.model.undo();
            } else if (event.matches(StandardKey.Save)) {
                root.applyRequested();
            } else {
                return;
            }
            event.accepted = true;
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
            required property string family
            required property bool alignRight
            required property int row
            required property int column
            required property bool editing
            required property string editState
            required property bool isDefault
            required property string rowError

            implicitWidth: 80
            implicitHeight: Theme.size.row
            // Staged changes (design-system.md §3.3): edited cell amber, inserted row green,
            // deleted row red and struck through; a row that failed to apply, red.
            color: selected ? Theme.color.bgSelected : rowError !== "" || editState === "deleted"
                              ? Theme.color.dangerSubtle : editState === "inserted"
                                ? Theme.color.successSubtle : editState === "edited"
                                  ? Theme.color.warningSubtle : "transparent"

            ToolTip.visible: cellHover.hovered && rowError !== ""
            ToolTip.delay: 500
            ToolTip.text: rowError

            HoverHandler {
                id: cellHover

                enabled: cell.rowError !== ""
            }

            Rectangle {
                anchors.left: parent.left
                width: 2
                height: parent.height
                visible: cell.editState === "edited"
                color: Theme.color.warning
            }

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
                visible: !cell.editing
                text: cell.display
                font.family: Theme.font.grid.family
                font.pixelSize: Theme.font.grid.pixelSize
                font.italic: cell.isNull || cell.isDefault
                font.strikeout: cell.editState === "deleted"
                font.features: {
                    "tnum": 1
                }
                elide: Text.ElideRight
                verticalAlignment: Text.AlignVCenter
                horizontalAlignment: cell.alignRight ? Text.AlignRight : cell.category
                                                       === "boolean" ? Text.AlignHCenter :
                                                                       Text.AlignLeft
                color: cell.isNull || cell.isDefault ? Theme.color.textMuted : root.colorByType
                                                       ? root.familyColors[cell.family]
                                                         ?? Theme.color.textPrimary :
                                                         Theme.color.textPrimary
            }

            // Typing replaces the value (the key that started editing goes in); Enter / Tab
            // stage it, Esc drops it.
            TableView.editDelegate: TextField {
                anchors.fill: parent
                text: root.model.editText(cell.row, cell.column)
                font: Theme.font.grid
                horizontalAlignment: cell.alignRight ? Text.AlignRight : Text.AlignLeft
                Component.onCompleted: selectAll()
                TableView.onCommit: root.model.setText(cell.row, cell.column, text)
            }
        }
    }

    Menu {
        id: cellMenu

        property int row: -1
        property int column: -1

        function quickFilter(op: string): string {
            return root.browser ? root.browser.cellCondition(row, column, op) : "";
        }

        function label(condition: string): string {
            return condition.length > 48 ? condition.substring(0, 47) + "…" : condition;
        }

        MenuItem {
            text: qsTr("Copy")
            onTriggered: root.copySelection()
        }
        MenuItem {
            text: qsTr("Copy with Headers")
            enabled: root.browser !== null || root.copier !== null
            onTriggered: root.copyAs("tsvHeader")
        }
        Menu {
            title: qsTr("Copy As")
            enabled: root.browser !== null || root.copier !== null

            MenuItem {
                text: qsTr("CSV")
                onTriggered: root.copyAs("csv")
            }
            MenuItem {
                text: qsTr("JSON")
                onTriggered: root.copyAs("json")
            }
            MenuItem {
                text: qsTr("Markdown")
                onTriggered: root.copyAs("markdown")
            }
            MenuItem {
                text: qsTr("SQL INSERT")
                onTriggered: root.copyAs("insert")
            }
            MenuItem {
                text: qsTr("SQL IN List")
                onTriggered: root.copyAs("inList")
            }
        }
        MenuSeparator {}
        MenuItem {
            readonly property string condition: cellMenu.quickFilter("eq")

            text: condition !== "" ? qsTr("Filter %1").arg(cellMenu.label(condition)) : qsTr(
                                         "Filter by This Value")
            enabled: condition !== ""
            onTriggered: root.browser.addCondition(condition)
        }
        MenuItem {
            readonly property string condition: cellMenu.quickFilter("ne")

            text: condition !== "" ? qsTr("Filter %1").arg(cellMenu.label(condition)) : qsTr(
                                         "Exclude This Value")
            enabled: condition !== ""
            onTriggered: root.browser.addCondition(condition)
        }
        MenuItem {
            text: qsTr("Filter Is NULL")
            enabled: root.browser !== null && cellMenu.column >= 0
            onTriggered: root.browser.addCondition(cellMenu.quickFilter("isNull"))
        }
        MenuItem {
            text: qsTr("Filter Is Not NULL")
            enabled: root.browser !== null && cellMenu.column >= 0
            onTriggered: root.browser.addCondition(cellMenu.quickFilter("notNull"))
        }
        MenuItem {
            text: qsTr("Filter Column…")
            enabled: root.browser !== null && cellMenu.column >= 0
            onTriggered: root.openFilter(cellMenu.column)
        }
        MenuSeparator {
            visible: root.editable
        }
        MenuItem {
            text: qsTr("Edit Cell")
            visible: root.editable
            height: visible ? implicitHeight : 0
            enabled: cellMenu.row >= 0 && root.model.isCellEditable(cellMenu.row, cellMenu.column)
            onTriggered: root.editCurrent()
        }
        MenuItem {
            text: qsTr("Set NULL")
            visible: root.editable
            height: visible ? implicitHeight : 0
            onTriggered: root.setNullSelection()
        }
        MenuItem {
            text: qsTr("Insert Row")
            visible: root.editable
            height: visible ? implicitHeight : 0
            onTriggered: root.insertRow()
        }
        MenuItem {
            text: qsTr("Duplicate Rows")
            visible: root.editable
            height: visible ? implicitHeight : 0
            onTriggered: root.duplicateSelection()
        }
        MenuItem {
            text: qsTr("Delete Rows")
            visible: root.editable
            height: visible ? implicitHeight : 0
            onTriggered: root.deleteSelection()
        }
        MenuItem {
            text: qsTr("Revert Rows")
            visible: root.editable && root.model.changeCount > 0
            height: visible ? implicitHeight : 0
            onTriggered: root.revertSelection()
        }
        MenuSeparator {}
        MenuItem {
            text: qsTr("Select All")
            onTriggered: root.selectAll()
        }
    }

    Menu {
        id: headerMenu

        property int column: -1
        readonly property string name: column >= 0 ? root.model.columnName(column) : ""
        readonly property var sortKey: root.sortOf(name)

        function show(column: int, position: point) {
            headerMenu.column = column;
            popup(root, position);
        }

        function sortBy(descending: bool) {
            const keys = root.browser.sort.filter(k => k.column !== name);
            if (keys.length === root.browser.sort.length)
                root.browser.sort = [
                            {
                                column: name,
                                descending: descending
                            }
                        ];
            else
                root.browser.sort = root.browser.sort.map(k => k.column === name ? {
                                                                                       column: name,
                                                                                       descending:
                                                                                       descending
                                                                                   } : k);
        }

        MenuItem {
            text: qsTr("Sort Ascending")
            icon.name: "sort-ascending"
            enabled: root.browser !== null
            onTriggered: headerMenu.sortBy(false)
        }
        MenuItem {
            text: qsTr("Sort Descending")
            icon.name: "sort-descending"
            enabled: root.browser !== null
            onTriggered: headerMenu.sortBy(true)
        }
        MenuItem {
            text: qsTr("Clear Sort")
            enabled: root.browser !== null && root.browser.sort.length > 0
            onTriggered: root.browser.sort = []
        }
        MenuSeparator {}
        MenuItem {
            text: qsTr("Filter…")
            icon.name: "filter"
            enabled: root.browser !== null
            onTriggered: root.openFilter(headerMenu.column)
        }
        MenuSeparator {}
        MenuItem {
            text: qsTr("Hide Column")
            enabled: root.model.columnCount > 1
            onTriggered: root.model.setColumnVisible(headerMenu.name, false)
        }
        MenuItem {
            text: qsTr("Columns…")
            icon.name: "columns"
            onTriggered: root.openColumnChooser()
        }
        MenuItem {
            text: qsTr("Fit Width to Contents")
            onTriggered: root.autoFit(headerMenu.column)
        }
        MenuItem {
            text: qsTr("Reset All Widths")
            onTriggered: root.autoFitAll()
        }
        MenuSeparator {}
        MenuItem {
            text: qsTr("Copy Column Name")
            icon.name: "copy"
            onTriggered: root.model.copyColumnName(headerMenu.column)
        }
    }

    // A column filter (§3): an operator for the column's type and its operands; the condition
    // joins the WHERE box with AND.
    Popup {
        id: filterPopup

        property string column
        property var operators: []
        readonly property var current: operators[operatorBox.currentIndex] ?? {
                                           operands: 0
                                       }
        readonly property string condition: root.browser && column !== "" ? root.browser.condition(
                                                                                column, current.id
                                                                                ?? "", valueField.text,
                                                                                value2Field.text) :
                                                                            ""

        function apply() {
            if (condition === "")
                return;
            root.browser.addCondition(condition);
            close();
        }

        parent: root
        x: Math.round((root.width - width) / 2)
        y: Theme.space.xxl
        width: Math.min(root.width - 2 * Theme.space.l, 420)
        modal: false
        focus: true
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        onAboutToShow: {
            operators = root.browser ? root.browser.operatorsFor(column) : [];
            operatorBox.currentIndex = 0;
            valueField.text = "";
            value2Field.text = "";
        }
        onOpened: valueField.visible ? valueField.forceActiveFocus() : operatorBox.forceActiveFocus(
                                           )

        contentItem: ColumnLayout {
            spacing: Theme.space.s

            Label {
                text: qsTr("Filter “%1”").arg(filterPopup.column)
                font.weight: Font.DemiBold
                elide: Text.ElideRight
                Layout.fillWidth: true
            }

            RowLayout {
                spacing: Theme.space.s
                Layout.fillWidth: true

                ComboBox {
                    id: operatorBox

                    objectName: "filterOperator"
                    model: filterPopup.operators
                    textRole: "label"
                    Layout.preferredWidth: 130
                }

                TextField {
                    id: valueField

                    objectName: "filterValue"
                    visible: filterPopup.current.operands !== 0
                    placeholderText: filterPopup.current.operands === -1 ? qsTr("a, b, c") : qsTr(
                                                                               "Value")
                    font: Theme.font.code
                    Layout.fillWidth: true
                    onAccepted: filterPopup.apply()
                }

                Label {
                    visible: filterPopup.current.operands === 2
                    text: qsTr("and")
                }

                TextField {
                    id: value2Field

                    visible: filterPopup.current.operands === 2
                    placeholderText: qsTr("Value")
                    font: Theme.font.code
                    Layout.fillWidth: true
                    onAccepted: filterPopup.apply()
                }
            }

            Label {
                text: filterPopup.condition
                font: Theme.font.code
                color: Theme.color.textMuted
                elide: Text.ElideRight
                Layout.fillWidth: true
            }

            RowLayout {
                Layout.alignment: Qt.AlignRight

                Button {
                    text: qsTr("Cancel")
                    small: true
                    onClicked: filterPopup.close()
                }
                Button {
                    text: qsTr("Add Filter")
                    small: true
                    highlighted: true
                    enabled: filterPopup.condition !== ""
                    onClicked: filterPopup.apply()
                }
            }
        }
    }

    // The column chooser (§9): search, show / hide, move.
    Popup {
        id: columnChooser

        property var columns: []
        property string search

        function refresh() {
            const all = root.model.allColumns();
            const needle = search.toLowerCase();
            columns = needle === "" ? all : all.filter(c => c.name.toLowerCase().includes(needle));
        }

        parent: root
        x: Math.round((root.width - width) / 2)
        y: Theme.space.xxl
        width: Math.min(root.width - 2 * Theme.space.l, 360)
        height: Math.min(root.height - 2 * Theme.space.xxl, 420)
        modal: false
        focus: true
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
        onAboutToShow: {
            search = "";
            searchField.text = "";
            refresh();
        }
        onOpened: searchField.forceActiveFocus()

        Connections {
            target: root.model
            enabled: columnChooser.visible

            function onColumnStateChanged() {
                columnChooser.refresh();
            }
        }

        contentItem: ColumnLayout {
            spacing: Theme.space.s

            TextField {
                id: searchField

                placeholderText: qsTr("Search columns")
                Layout.fillWidth: true
                onTextChanged: {
                    columnChooser.search = text;
                    columnChooser.refresh();
                }
            }

            ListView {
                id: columnList

                objectName: "columnChooserList"
                clip: true
                model: columnChooser.columns
                boundsBehavior: Flickable.StopAtBounds
                Layout.fillWidth: true
                Layout.fillHeight: true
                ScrollBar.vertical: ScrollBar {}

                delegate: RowLayout {
                    id: chooserRow

                    required property var modelData

                    width: ListView.view.width
                    spacing: Theme.space.xs

                    CheckBox {
                        text: chooserRow.modelData.name
                        checked: chooserRow.modelData.visible
                        Layout.fillWidth: true
                        onToggled: root.model.setColumnVisible(chooserRow.modelData.name, checked)
                    }

                    Label {
                        text: chooserRow.modelData.type
                        font: Theme.font.uiTiny
                        color: Theme.color.textMuted
                    }

                    ToolButton {
                        icon.name: "chevron-up"
                        enabled: columnChooser.search === ""
                        ToolTip.text: qsTr("Move up")
                        onClicked: root.model.moveColumn(chooserRow.modelData.name, -1)
                    }

                    ToolButton {
                        icon.name: "chevron-down"
                        enabled: columnChooser.search === ""
                        ToolTip.text: qsTr("Move down")
                        onClicked: root.model.moveColumn(chooserRow.modelData.name, 1)
                    }
                }
            }

            RowLayout {
                Layout.fillWidth: true

                Button {
                    text: qsTr("Reset")
                    small: true
                    variant: "ghost"
                    onClicked: {
                        root.model.resetColumns();
                        root.autoFitAll();
                    }
                }
                Item {
                    Layout.fillWidth: true
                }
                Button {
                    text: qsTr("Done")
                    small: true
                    onClicked: columnChooser.close()
                }
            }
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
            cellMenu.row = index.valid ? cellPos.y : -1;
            cellMenu.column = index.valid ? cellPos.x : -1;
            cellMenu.popup(root, point.position);
        }
    }
}
