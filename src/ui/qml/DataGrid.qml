// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtCore
import QtQuick
import QtQuick.Dialogs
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
    // The value editor's JSON view last chosen: "code" or "constructor".
    property string jsonMode: "code"
    // Copy as… without a browser (query results): (indexes, format) => bool.
    property var copier: null
    property bool colorByType: Settings.value("grid.colorByType")
    // No editing while the owner can't take changes (an Apply running).
    property bool readOnly: false
    readonly property bool editable: model.editable && !readOnly

    // Ctrl+S in the grid.
    signal applyRequested
    // A short message for the owner to show (paste results).
    signal notice(string text)
    // A foreign key cell followed (Ctrl+Click, menu): the parent table, filtered to its row.
    signal openReference(var path, string title, string filter)
    // Shown columns in a foreign key (specs/data-grid.md §7), by shown column.
    property int _columnsVersion: 0
    readonly property var fkByColumn: {
        const names = root.browser ? root.browser.foreignKeyColumns : [];
        const flags = [];
        if (root._columnsVersion >= 0 && names.length > 0)
            for (let c = 0; c < root.model.columnCount; ++c)
                flags.push(names.includes(root.model.columnName(c)));
        return flags;
    }

    function followReference(row: int, column: int) {
        if (root.browser && !root.browser.followReference(row, column) && root.fkByColumn[column])
            root.notice(qsTr("NULL: no referenced row"));
    }

    Connections {
        target: root.browser

        function onReferenceResolved(path: var, title: string, filter: string) {
            root.openReference(path, title, filter);
        }
    }
    // A value the cell editor refused: the editor reopens with it (row, column, text).
    property var _retry: null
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
        if (!root.editable || !index.valid)
            return;
        if (root.model.editorFor(index.column).type === "binary")
            valueEditor.openFor(index.row, index.column, undefined);
        else
            // no typing in bytes
            if (root.model.isCellEditable(index.row, index.column))
                table.edit(index);
            else if (root.model.cellState(index.row, index.column).truncated)
                valueEditor.openFor(index.row, index.column, undefined); // loads the whole value
    }

    // Ctrl+Enter: the value in a popup editor (read-only when the cell can't be edited); lists
    // and calendars for the columns that have them.
    function openValueEditor(row: int, column: int, typed: var) {
        const type = root.model.editorFor(column).type;
        if (root.editable && root.model.isCellEditable(row, column) && type !== "text" && type
                !== "binary")

            root.openPicker(row, column, typed);
        else
            valueEditor.openFor(row, column, typed);
    }

    function openCurrentValue() {
        const index = table.selectionModel.currentIndex;
        if (index.valid)
            root.openValueEditor(index.row, index.column, undefined);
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

    // Enter / Tab in a cell editor: a value the column can't take reopens the editor with it.
    function _commit(row: int, column: int, text: string) {
        if (root.model.setText(row, column, text) || root.model.inputError(column, text) === "")
            return;
        root._retry = {
            row: row,
            column: column,
            text: text
        };
        Qt.callLater(() => table.edit(table.index(row, column)));
    }

    // Boolean, enum and set cells pick from a list; dates from a calendar.
    function openPicker(row: int, column: int, text: var) {
        const spec = root.model.editorFor(column);
        const current = text ?? root.model.editText(row, column);
        if (spec.type === "date" || spec.type === "datetime")
            datePicker.openFor(row, column, spec, current);
        else if (spec.type === "fk")
            lookupPicker.openFor(row, column, spec, current);
        else
            choicePicker.openFor(row, column, spec, current);
    }

    function _placePopup(popup: T.Popup, row: int, column: int) {
        const item = table.itemAtIndex(table.index(row, column));
        const p = item ? item.mapToItem(root, 0, item.height) : Qt.point(root.width / 3,
                                                                         root.height / 3);
        popup.x = Math.max(0, Math.min(p.x, root.width - popup.width));
        const below = p.y + popup.height <= root.height;
        popup.y = below ? p.y : Math.max(0, p.y - (item ? item.height : 0) - popup.height);
    }

    function setNowSelection() {
        const index = table.selectionModel.currentIndex;
        if (root.editable && index.valid)
            root.model.setText(index.row, index.column, root.model.nowText(index.column));
    }

    function pasteSelection() {
        if (!root.editable)
            return;
        const result = root.model.paste(root._selection());
        if (result.skipped > 0)
            root.notice(qsTr("Pasted %n value(s)", "", result.cells) + " · " + qsTr(
                            "%n skipped: read-only, past the last row, or not valid for the column",
                            "", result.skipped));
        else if (result.cells > 0)
            root.notice(qsTr("Pasted %n value(s)", "", result.cells));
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
            root._columnsVersion++;
            table.clearColumnWidths();
            table.selectionModel.clear();
            table.positionViewAtCell(Qt.point(0, 0), TableView.Contain);
            root._updateStats();
        }

        function onColumnStateChanged() {
            root._columnsVersion++;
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
            // Query results (§5.1 rule 2): why this column can't be edited when others can.
            required property string lockReason
            readonly property bool isFk: root.fkByColumn[column] === true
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

                    OwlIcon {
                        anchors.verticalCenter: parent.verticalCenter
                        visible: headerCell.isFk
                        name: "link"
                        size: Theme.size.iconSmall
                        color: Theme.color.accentText
                    }

                    OwlIcon {
                        objectName: "columnLock"
                        anchors.verticalCenter: parent.verticalCenter
                        visible: headerCell.lockReason !== ""
                        name: "lock"
                        size: Theme.size.iconSmall
                        color: Theme.color.textMuted
                    }

                    Label {
                        readonly property int icons: (headerCell.isPrimaryKey ? 1 : 0) + (
                                                         headerCell.isFk ? 1 : 0) + (
                                                         headerCell.lockReason !== "" ? 1 : 0)

                        width: parent.width - icons * (Theme.size.iconSmall + Theme.space.xxs) - (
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
            ToolTip.text: headerCell.display + " " + headerCell.typeName + (headerCell.lockReason
                                                                            !== "" ? "\n" + qsTr(
                                                                                         "Read-only: %1").arg(
                                                                                         headerCell.lockReason) :
                                                                                     "") + (root.browser
                                                                                            ? "\n" + qsTr(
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
            } else if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter) && ctrl) {
                root.openCurrentValue();
            } else if (!root.editable) {
                return;
            } else if (event.key === Qt.Key_F2) {
                root.editCurrent();
            } else if (event.matches(StandardKey.Paste)) {
                root.pasteSelection();
            } else if (event.key === Qt.Key_Space && !ctrl && !shift
                       && table.selectionModel.currentIndex.valid && root.model.editorFor(
                           table.selectionModel.currentIndex.column).type === "bool") {
                const index = table.selectionModel.currentIndex;
                root.model.cycleBool(index.row, index.column);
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

            // A foreign key with a value: a link on hover; Ctrl+Click or the link follows it.
            readonly property bool isFk: root.fkByColumn[column] === true && !isNull && !isDefault

            ToolTip.visible: cellHover.hovered && rowError !== ""
            ToolTip.delay: 500
            ToolTip.text: rowError

            HoverHandler {
                id: cellHover

                enabled: cell.rowError !== ""
            }

            HoverHandler {
                id: fkHover

                enabled: cell.isFk
            }

            TapHandler {
                enabled: cell.isFk
                acceptedModifiers: Qt.ControlModifier
                onTapped: root.followReference(cell.row, cell.column)
            }

            OwlIcon {
                anchors.right: parent.right
                anchors.rightMargin: Theme.space.xxs
                anchors.verticalCenter: parent.verticalCenter
                z: 1
                visible: fkHover.hovered && !cell.editing
                name: "link"
                size: Theme.size.iconSmall
                color: Theme.color.accentText

                TapHandler {
                    onTapped: root.followReference(cell.row, cell.column)
                }

                HoverHandler {
                    cursorShape: Qt.PointingHandCursor
                }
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
            // Text, numbers, dates and times are typed (checked as you type, red when the column
            // can't take it); booleans, enums and sets open a list instead.
            TableView.editDelegate: TextField {
                id: editField

                readonly property var spec: root.model.editorFor(cell.column)
                readonly property bool picksFromList: spec.type === "bool" || spec.type === "enum"
                                                      || spec.type === "set"
                readonly property bool hasCalendar: spec.type === "date" || spec.type === "datetime"
                                                    || spec.type === "fk"
                readonly property bool binary: spec.type === "binary"
                readonly property string initial: binary ? "" : root.model.editText(cell.row,
                                                                                    cell.column)

                readonly property string problem: text === initial ? "" : root.model.inputError(
                                                                         cell.column, text)

                function openCalendar() {
                    const typed = editField.text;
                    table.closeEditor();
                    root.openPicker(cell.row, cell.column, typed);
                }

                objectName: "cellEditor"
                // Wider than a narrow cell while the text needs it.
                width: Math.max(parent.width, Math.min(480, contentWidth + leftPadding
                                                       + rightPadding + Theme.space.s))
                height: parent.height
                z: 1
                text: initial
                font: Theme.font.grid
                horizontalAlignment: cell.alignRight ? Text.AlignRight : Text.AlignLeft
                error: problem !== ""
                rightPadding: hasCalendar ? calendarButton.width + Theme.space.xs : leftPadding
                Component.onCompleted: {
                    if (binary) {
                        Qt.callLater(() => {
                            table.closeEditor();
                            valueEditor.openFor(cell.row, cell.column, undefined);
                        });
                        return;
                    }
                    if (picksFromList) {
                        Qt.callLater(() => {
                            table.closeEditor();
                            root.openPicker(cell.row, cell.column, undefined);
                        });
                        return;
                    }
                    const retry = root._retry;
                    if (retry && retry.row === cell.row && retry.column === cell.column)
                        text = retry.text;
                    root._retry = null;
                    selectAll();
                }
                Keys.onPressed: event => {
                    // Ctrl+Enter: on in the popup editor, with what was typed so far.
                    if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter) && (
                                event.modifiers & Qt.ControlModifier) && !hasCalendar) {
                        const typed = editField.text;
                        table.closeEditor();
                        valueEditor.openFor(cell.row, cell.column, typed);
                        event.accepted = true;
                        return;
                    }
                    if (hasCalendar && ((event.key === Qt.Key_Down && (event.modifiers
                                                                       & Qt.AltModifier)) || (
                                            event.key === Qt.Key_Space && (event.modifiers
                                                                           & Qt.ControlModifier)))) {
                        openCalendar();
                        event.accepted = true;
                    }
                }
                TableView.onCommit: root._commit(cell.row, cell.column, text)

                // Why the column can't take the text, under the editor.
                Rectangle {
                    objectName: "cellEditorError"
                    anchors.top: parent.bottom
                    anchors.left: parent.left
                    visible: editField.error
                    width: errorLabel.implicitWidth + 2 * Theme.space.s
                    height: errorLabel.implicitHeight + 2 * Theme.space.xs
                    radius: Theme.radius.control
                    color: Theme.color.bgRaised // opaque over the cells below
                    border.color: Theme.color.danger

                    Label {
                        id: errorLabel

                        anchors.centerIn: parent
                        text: editField.problem
                        font: Theme.font.uiSmall
                        color: Theme.color.danger
                    }
                }

                ToolButton {
                    id: calendarButton

                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    height: parent.height
                    width: height
                    visible: editField.hasCalendar
                    focusPolicy: Qt.NoFocus
                    icon.name: editField.spec.type === "fk" ? "list-search" : "calendar-event"
                    ToolTip.text: editField.spec.type === "fk" ? qsTr("Pick a row (Alt+Down)") :
                                                                 qsTr("Pick a date (Alt+Down)")
                    onClicked: editField.openCalendar()
                }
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
            objectName: "goToReferenced"
            text: qsTr("Go to Referenced Row")
            visible: root.fkByColumn[cellMenu.column] === true
            height: visible ? implicitHeight : 0
            enabled: cellMenu.row >= 0 && !root.model.isNullAt(cellMenu.row, cellMenu.column)
            onTriggered: root.followReference(cellMenu.row, cellMenu.column)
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
            text: root.editable && cellMenu.row >= 0 && root.model.isCellEditable(cellMenu.row,
                                                                                  cellMenu.column)
                  ? qsTr("Open in Editor…") : qsTr("View Value…")
            enabled: cellMenu.row >= 0
            onTriggered: root.openValueEditor(cellMenu.row, cellMenu.column, undefined)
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
            visible: root.editable && root.model.canInsert
            height: visible ? implicitHeight : 0
            onTriggered: root.insertRow()
        }
        MenuItem {
            text: qsTr("Duplicate Rows")
            visible: root.editable && root.model.canInsert
            height: visible ? implicitHeight : 0
            onTriggered: root.duplicateSelection()
        }
        MenuItem {
            text: qsTr("Delete Rows")
            visible: root.editable && root.model.canDelete
            height: visible ? implicitHeight : 0
            onTriggered: root.deleteSelection()
        }
        MenuItem {
            text: qsTr("Paste")
            visible: root.editable
            height: visible ? implicitHeight : 0
            onTriggered: root.pasteSelection()
        }
        MenuItem {
            readonly property string type: cellMenu.column >= 0 ? root.model.editorFor(
                                                                      cellMenu.column).type : ""

            text: qsTr("Set to Now")
            visible: root.editable && (type === "date" || type === "time" || type === "datetime")
            height: visible ? implicitHeight : 0
            onTriggered: root.setNowSelection()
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

    // Foreign key (specs/data-grid.md §7): the parent's rows, key and display column, 50 at a
    // time as the list scrolls; typing searches. Enter or a click writes the key.
    Popup {
        id: lookupPicker

        property int row: -1
        property int column: -1
        property var spec: ({
                                nullable: false
                            })
        property string current
        property var rows: []
        property bool more: false
        property bool busy: false
        property string display
        property string error

        function openFor(row: int, column: int, spec: var, current: string) {
            lookupPicker.row = row;
            lookupPicker.column = column;
            lookupPicker.spec = spec;
            lookupPicker.current = current;
            rows = [];
            more = false;
            display = "";
            lookupSearch.text = "";
            root._placePopup(lookupPicker, row, column);
            open();
            lookupSearch.forceActiveFocus();
            load(0);
        }

        function load(offset: int) {
            error = "";
            busy = root.browser !== null && root.browser.lookup(column, lookupSearch.text, offset);
            if (!busy)
                error = qsTr("No lookup for this column");
        }

        function choose(index: int) {
            const r = rows[index];
            if (!r)
                return;
            root.model.setText(row, column, r.key);
            close();
        }

        objectName: "lookupPicker"
        width: 380
        padding: Theme.space.xs
        modal: false
        focus: true
        onClosed: root.focusGrid()

        Connections {
            target: root.browser
            enabled: lookupPicker.visible

            function onLookupLoaded(column: int, offset: int, rows: var, more: bool, display:
                                    string) {
                if (column !== lookupPicker.column)
                    return;
                lookupPicker.rows = offset === 0 ? rows : lookupPicker.rows.concat(rows);
                lookupPicker.more = more;
                lookupPicker.display = display;
                lookupPicker.busy = false;
                if (offset === 0)
                    lookupList.currentIndex = Math.max(0, rows.findIndex(r => r.key
                                                                              === lookupPicker.current));
            }

            function onLookupFailed(column: int, error: string) {
                if (column !== lookupPicker.column)
                    return;
                lookupPicker.busy = false;
                lookupPicker.error = error;
            }
        }

        Timer {
            id: lookupTimer

            interval: 250
            onTriggered: lookupPicker.load(0)
        }

        contentItem: ColumnLayout {
            spacing: Theme.space.xs

            TextField {
                id: lookupSearch

                objectName: "lookupSearch"
                Layout.fillWidth: true
                placeholderText: lookupPicker.display !== "" ? qsTr("Search by key or %1…").arg(
                                                                   lookupPicker.display) : qsTr(
                                                                   "Search by key…")
                Accessible.name: qsTr("Search the referenced rows")
                onTextEdited: lookupTimer.restart()
                Keys.onPressed: event => {
                    if (event.key === Qt.Key_Down) {
                        lookupList.incrementCurrentIndex();
                    } else if (event.key === Qt.Key_Up) {
                        lookupList.decrementCurrentIndex();
                    } else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                        lookupTimer.stop();
                        lookupPicker.choose(lookupList.currentIndex);
                    } else if (event.key === Qt.Key_Escape) {
                        lookupPicker.close();
                    } else {
                        return;
                    }
                    event.accepted = true;
                }
            }

            ListView {
                id: lookupList

                objectName: "lookupList"
                Layout.fillWidth: true
                Layout.preferredHeight: 8 * Theme.size.row
                clip: true
                model: lookupPicker.rows
                boundsBehavior: Flickable.StopAtBounds
                highlightMoveDuration: 0
                ScrollBar.vertical: ScrollBar {}
                onAtYEndChanged: {
                    if (atYEnd && lookupPicker.more && !lookupPicker.busy)
                        lookupPicker.load(lookupPicker.rows.length);
                }

                delegate: ItemDelegate {
                    id: lookupRow

                    required property var modelData
                    required property int index

                    width: ListView.view.width
                    highlighted: ListView.isCurrentItem
                    onClicked: lookupPicker.choose(index)

                    contentItem: RowLayout {
                        spacing: Theme.space.m

                        Label {
                            text: lookupRow.modelData.key
                            font.family: Theme.font.code.family
                            font.pixelSize: Theme.font.code.pixelSize
                            font.weight: lookupRow.modelData.key === lookupPicker.current
                                         ? Font.DemiBold : Font.Normal
                            Layout.preferredWidth: Math.min(implicitWidth, 120)
                            elide: Text.ElideRight
                        }

                        Label {
                            text: lookupRow.modelData.label
                            color: Theme.color.textSecondary
                            elide: Text.ElideRight
                            Layout.fillWidth: true
                        }
                    }
                }
            }

            RowLayout {
                spacing: Theme.space.s

                Label {
                    objectName: "lookupStatus"
                    Layout.fillWidth: true
                    font: Theme.font.uiSmall
                    color: lookupPicker.error !== "" ? Theme.color.danger : Theme.color.textMuted
                    elide: Text.ElideRight
                    text: lookupPicker.error !== "" ? lookupPicker.error : lookupPicker.busy
                                                      && lookupPicker.rows.length === 0 ? qsTr(
                                                                                              "Loading…") :
                                                                                          lookupPicker.rows.length
                                                                                          === 0 ? qsTr(
                                                                                                      "No rows") :
                                                                                                  qsTr("%n row(s)",
                                                                                                       "", lookupPicker.rows.length)
                                                                                                  + (lookupPicker.more
                                                                                                     ? "+" : "")
                }

                Button {
                    text: qsTr("NULL")
                    small: true
                    variant: "ghost"
                    visible: lookupPicker.spec.nullable === true
                    onClicked: {
                        root.model.setNull([root.model.index(lookupPicker.row,
                                                             lookupPicker.column)]);
                        lookupPicker.close();
                    }
                }
            }
        }
    }

    // Boolean / enum: pick one (Enter, click); set: tick any (Space), then OK.
    Popup {
        id: choicePicker

        property int row: -1
        property int column: -1
        property var spec: ({
                                type: "enum",
                                values: [],
                                nullable: false
                            })
        property var options: []
        property var ticked: ({})
        readonly property bool multiple: spec.type === "set"

        function openFor(row: int, column: int, spec: var, current: string) {
            choicePicker.row = row;
            choicePicker.column = column;
            choicePicker.spec = spec;
            const isNull = root.model.isNullAt(row, column);
            const options = [];
            if (spec.type === "bool")
                options.push({
                                 label: "true",
                                 value: spec.values.length ? spec.values[0] : "true"
                             }, {
                                 label: "false",
                                 value: spec.values.length ? spec.values[1] : "false"
                             });
            else
                for (const v of spec.values)
                    options.push({
                                     label: v === "" ? qsTr("(empty)") : v,
                                     value: v
                                 });
            if (spec.nullable && spec.type !== "set")
                options.push({
                                 label: "NULL",
                                 value: null
                             });
            choicePicker.options = options;
            const ticked = {};
            if (choicePicker.multiple && current !== "")
                for (const part of current.split(","))
                    ticked[part] = true;
            choicePicker.ticked = ticked;
            let index = options.findIndex(o => isNull ? o.value === null : o.value === current || (
                                                            spec.type === "bool" && o.label
                                                            === current));
            choiceList.currentIndex = Math.max(0, index);
            width = Math.max(180, Math.min(320, choiceList.implicitContentWidth + 2
                                           * Theme.space.m));


            root._placePopup(choicePicker, row, column);
            open();
            choiceList.forceActiveFocus();
        }

        function choose(index: int) {
            const option = options[index];
            if (!option)
                return;
            if (multiple) {
                const ticked = Object.assign({}, choicePicker.ticked);
                ticked[option.value] = !ticked[option.value];
                choicePicker.ticked = ticked;
                return;
            }
            if (option.value === null)
                root.model.setNull([root.model.index(row, column)]);
            else
                root.model.setText(row, column, option.value);
            close();
        }

        function acceptSet() {
            root.model.setText(row, column, spec.values.filter(v => ticked[v]).join(","));
            close();
        }

        objectName: "choicePicker"
        padding: Theme.space.xs
        modal: false
        focus: true
        onClosed: root.focusGrid()

        contentItem: ColumnLayout {
            spacing: Theme.space.xs

            ListView {
                id: choiceList

                property real implicitContentWidth: 160

                objectName: "choiceList"
                Layout.fillWidth: true
                Layout.preferredHeight: Math.min(contentHeight, 8 * Theme.size.row)
                clip: true
                model: choicePicker.options
                keyNavigationEnabled: true
                boundsBehavior: Flickable.StopAtBounds
                Keys.onReturnPressed: choicePicker.multiple ? choicePicker.acceptSet() :
                                                              choicePicker.choose(currentIndex)
                Keys.onEnterPressed: choicePicker.multiple ? choicePicker.acceptSet() :
                                                             choicePicker.choose(currentIndex)
                Keys.onSpacePressed: choicePicker.choose(currentIndex)
                Keys.onEscapePressed: choicePicker.close()

                delegate: ItemDelegate {
                    id: option

                    required property var modelData
                    required property int index

                    width: ListView.view.width
                    height: Theme.size.row
                    highlighted: ListView.isCurrentItem
                    onClicked: {
                        choiceList.currentIndex = index;
                        choicePicker.choose(index);
                    }
                    Component.onCompleted: choiceList.implicitContentWidth = Math.max(
                                               choiceList.implicitContentWidth,
                                               optionText.implicitWidth + 3 * Theme.space.l)

                    contentItem: RowLayout {
                        spacing: Theme.space.s

                        CheckBox {
                            visible: choicePicker.multiple
                            checked: choicePicker.ticked[option.modelData.value] === true
                            focusPolicy: Qt.NoFocus
                            onClicked: choicePicker.choose(option.index)
                        }

                        Label {
                            id: optionText

                            Layout.fillWidth: true
                            text: option.modelData.label
                            font.family: Theme.font.grid.family
                            font.pixelSize: Theme.font.grid.pixelSize
                            font.italic: option.modelData.value === null || option.modelData.value
                                         === ""
                            color: option.modelData.value === null ? Theme.color.textMuted :
                                                                     Theme.color.textPrimary
                            elide: Text.ElideRight
                        }
                    }
                }
            }

            RowLayout {
                visible: choicePicker.multiple
                spacing: Theme.space.xs

                Button {
                    text: qsTr("NULL")
                    small: true
                    variant: "ghost"
                    visible: choicePicker.spec.nullable === true
                    onClicked: {
                        root.model.setNull([root.model.index(choicePicker.row,
                                                             choicePicker.column)]);
                        choicePicker.close();
                    }
                }

                Item {
                    Layout.fillWidth: true
                }

                Button {
                    text: qsTr("Cancel")
                    small: true
                    onClicked: choicePicker.close()
                }

                Button {
                    objectName: "choiceOk"
                    text: qsTr("OK")
                    small: true
                    variant: "primary"
                    onClicked: choicePicker.acceptSet()
                }
            }
        }
    }

    // Date / date-time: a month calendar, the time for timestamps, Now and NULL.
    Popup {
        id: datePicker

        property int row: -1
        property int column: -1
        property var spec: ({
                                type: "date",
                                nullable: false
                            })
        property string datePart
        property string timePart
        property int month: 0
        property int year: 2000
        readonly property bool withTime: spec.type === "datetime"
        readonly property string value: datePart === "" ? "" : withTime && timePart.trim() !== ""
                                                          ? datePart + " " + timePart.trim() :
                                                            datePart
        readonly property string problem: value === "" ? qsTr("Pick a day") : root.model.inputError(column,
                                                                                                    value)

        function setText(text: string) {
            const t = text.trim();
            const sep = t.search(/[ T]/);
            datePart = sep < 0 ? t : t.substring(0, sep);
            timePart = sep < 0 ? "" : t.substring(sep + 1).trim();
            const m = /^(\d{4})-(\d{2})-(\d{2})$/.exec(datePart);
            const shown = m && m[2] !== "00" ? new Date(Number(m[1]), Number(m[2]) - 1, 1) :
                                               new Date();
            month = shown.getMonth();
            year = shown.getFullYear();
        }

        function openFor(row: int, column: int, spec: var, current: string) {
            datePicker.row = row;
            datePicker.column = column;
            datePicker.spec = spec;
            setText(current);
            root._placePopup(datePicker, row, column);
            open();
            monthGrid.forceActiveFocus();
        }

        function step(months: int) {
            const d = new Date(year, month + months, 1);
            month = d.getMonth();
            year = d.getFullYear();
        }

        function accept() {
            if (problem !== "")
                return;
            root.model.setText(row, column, value);
            close();
        }

        objectName: "datePicker"
        width: 300
        modal: false
        focus: true
        onClosed: root.focusGrid()

        contentItem: ColumnLayout {
            spacing: Theme.space.s

            Keys.onReturnPressed: datePicker.accept()
            Keys.onEnterPressed: datePicker.accept()
            Keys.onEscapePressed: datePicker.close()

            RowLayout {
                ToolButton {
                    icon.name: "chevron-left"
                    ToolTip.text: qsTr("Previous month")
                    onClicked: datePicker.step(-1)
                }

                Label {
                    Layout.fillWidth: true
                    horizontalAlignment: Text.AlignHCenter
                    text: Qt.locale().standaloneMonthName(datePicker.month) + " " + datePicker.year
                    font.bold: true
                }

                ToolButton {
                    icon.name: "chevron-right"
                    ToolTip.text: qsTr("Next month")
                    onClicked: datePicker.step(1)
                }
            }

            DayOfWeekRow {
                Layout.fillWidth: true
                locale: Qt.locale()
                font: Theme.font.uiSmall

                delegate: Label {
                    required property string shortName

                    text: shortName
                    horizontalAlignment: Text.AlignHCenter
                    font: Theme.font.uiSmall
                    color: Theme.color.textMuted
                }
            }

            MonthGrid {
                id: monthGrid

                Layout.fillWidth: true
                // MonthGrid sizes its days from its own size: six weeks of rows.
                Layout.preferredHeight: 6 * Theme.size.row
                month: datePicker.month
                year: datePicker.year
                locale: Qt.locale()
                onClicked: date => datePicker.datePart = Qt.formatDate(date, "yyyy-MM-dd")

                delegate: Rectangle {
                    id: day

                    required property var model

                    readonly property string iso: Qt.formatDate(model.date, "yyyy-MM-dd")
                    readonly property bool chosen: iso === datePicker.datePart

                    implicitHeight: Theme.size.row
                    radius: Theme.radius.control
                    color: chosen ? Theme.color.accentFill : "transparent"
                    border.width: model.today && !chosen ? 1 : 0
                    border.color: Theme.color.accentLine

                    Label {
                        anchors.centerIn: parent
                        text: day.model.day
                        font: Theme.font.uiSmall
                        color: day.chosen ? Theme.color.accentOnFill : day.model.month
                                            === datePicker.month ? Theme.color.textPrimary :
                                                                   Theme.color.textMuted
                    }
                }
            }

            RowLayout {
                visible: datePicker.withTime
                spacing: Theme.space.s

                Label {
                    text: qsTr("Time")
                    color: Theme.color.textSecondary
                }

                TextField {
                    objectName: "dateTimeField"
                    Layout.fillWidth: true
                    text: datePicker.timePart
                    placeholderText: "00:00:00"
                    font: Theme.font.code
                    onTextEdited: datePicker.timePart = text
                }
            }

            Label {
                Layout.fillWidth: true
                text: datePicker.problem !== "" && datePicker.value !== "" ? datePicker.problem :
                                                                             datePicker.value
                font: Theme.font.code
                color: datePicker.problem !== "" && datePicker.value !== "" ? Theme.color.danger :
                                                                              Theme.color.textSecondary
                elide: Text.ElideRight
            }

            RowLayout {
                spacing: Theme.space.xs

                Button {
                    text: qsTr("Now")
                    small: true
                    variant: "ghost"
                    onClicked: datePicker.setText(root.model.nowText(datePicker.column))
                }

                Button {
                    text: qsTr("NULL")
                    small: true
                    variant: "ghost"
                    visible: datePicker.spec.nullable === true
                    onClicked: {
                        root.model.setNull([root.model.index(datePicker.row, datePicker.column)]);
                        datePicker.close();
                    }
                }

                Item {
                    Layout.fillWidth: true
                }

                Button {
                    text: qsTr("Cancel")
                    small: true
                    onClicked: datePicker.close()
                }

                Button {
                    objectName: "dateOk"
                    text: qsTr("OK")
                    small: true
                    variant: "primary"
                    enabled: datePicker.problem === ""
                    onClicked: datePicker.accept()
                }
            }
        }
    }

    // The value in a popup (Ctrl+Enter, specs/data-grid.md §6): large text with wrap, line and
    // character counts; JSON / XML coloured, JSON formatted; a value cut short for the grid is
    // fetched whole first. Ctrl+Enter applies, Esc cancels.
    Popup {
        id: valueEditor

        property int row: -1
        property int column: -1
        property var state: ({})
        property bool loading: false
        property string loadError
        // The text shown when it opened: applying it unchanged stages nothing.
        property string shown
        // JSON only: "code" (the text) or "constructor" (the tree, JsonConstructor). The last
        // one chosen is used again when it can be: text that is not JSON opens in code.
        property string mode: "code"
        property string modeError
        readonly property bool constructing: mode === "constructor"
        // Bytes (BinaryViewer): mode hex | text | image; new bytes only from a file.
        readonly property bool binary: state.binary === true
        property bool bytesLoaded: false
        property string loadedFrom
        property FileDialog bytesDialog: null
        property bool bytesDialogSaves: false
        readonly property var modes: binary ? [
                                                  {
                                                      mode: "hex",
                                                      label: qsTr("Hex")
                                                  },
                                                  {
                                                      mode: "text",
                                                      label: qsTr("Text")
                                                  },
                                                  {
                                                      mode: "image",
                                                      label: qsTr("Image")
                                                  }
                                              ] : [
                                                  {
                                                      mode: "code",
                                                      label: qsTr("Code")
                                                  },
                                                  {
                                                      mode: "constructor",
                                                      label: qsTr("Constructor")
                                                  }
                                              ]
        readonly property bool canEdit: root.editable && state.editable === true && !loading
        readonly property string language: state.language ?? ""
        readonly property string problem: canEdit && valueArea.text !== shown ? root.model.inputError(
                                                                                    column, valueArea.text) :
                                                                                ""

        function openFor(row: int, column: int, typed: var) {
            valueEditor.row = row;
            valueEditor.column = column;
            loadError = "";
            state = root.model.cellState(row, column);
            loading = state.truncated === true && root.browser !== null && root.editable
                    && root.browser.loadFullValue(row, column);
            if (loading)
                show("", false);
            else
                show(typed ?? root.model.editText(row, column), typed !== undefined);
            wrapBox.checked = language === "";
            open();
            if (constructing)
                constructor.forceActiveFocus();
            else if (binary)
                binaryViewer.forceActiveFocus();
            else
                valueArea.forceActiveFocus();
        }

        function show(text: string, typed: bool) {
            if (binary) {
                valueArea.text = "";
                shown = "";
                bytesLoaded = false;
                loadedFrom = "";
                binaryValue.bytes = loading ? new ArrayBuffer(0) : root.model.bytesAt(row, column);
                mode = binaryMode();
                modeError = "";
                return;
            }
            // JSON is shown formatted; the formatting alone is not a change.
            const t = language === "json" && !typed && !text.includes("\n")
                  ? root.model.reformatJson(text, false) : text;
            valueArea.text = t;
            shown = typed ? root.model.editText(row, column) : t;
            valueArea.cursorPosition = 0;
            mode = "code";
            modeError = "";
            if (language === "json" && root.jsonMode === "constructor" && !loading)
                setMode("constructor");
        }

        // How bytes open: a picture as the image, text as text, the rest in hex.
        function binaryMode(): string {
            if (binaryValue.imageFormat !== "")
                return "image";
            return binaryValue.textLike && binaryValue.size > 0 ? "text" : "hex";
        }

        function openBytesDialog(saving: bool) {
            if (!bytesDialog)
                bytesDialog = bytesDialogComponent.createObject(valueEditor) as FileDialog;
            bytesDialogSaves = saving;
            bytesDialog.fileMode = saving ? FileDialog.SaveFile : FileDialog.OpenFile;
            bytesDialog.title = saving ? qsTr("Save Value to File") : qsTr("Load Value from File");
            if (saving) {
                const folder = StandardPaths.writableLocation(StandardPaths.DocumentsLocation);
                bytesDialog.currentFolder = folder;
                bytesDialog.selectedFile = folder + "/" + root.model.columnName(column) + "."
                        + binaryValue.suggestedSuffix();
            }
            bytesDialog.open();
        }

        function binaryStatus(): string {
            if (binaryValue.error !== "")
                return binaryValue.error;
            if (loadError !== "")
                return qsTr("Could not load the whole value: %1").arg(loadError);
            if (loading)
                return qsTr("Loading the whole value…");
            const size = Qt.locale().formattedDataSize(binaryValue.size);
            const parts = [state.truncated ? qsTr("Cut short for the grid: %1 of %2").arg(size).arg(
                                                 Qt.locale().formattedDataSize(state.fullSize)) :
                                             qsTr("%n byte(s)", "", binaryValue.size) + (
                                                 binaryValue.size >= 1024 ? " (" + size + ")" :
                                                                            "")];
            if (binaryValue.imageFormat !== "")
                parts.push(qsTr("%1 image, %2 × %3").arg(binaryValue.imageFormat.toUpperCase()).arg(
                               binaryValue.imageSize.width).arg(binaryValue.imageSize.height));
            else if (binaryValue.textLike && binaryValue.size > 0)
                parts.push(qsTr("UTF-8 text"));
            if (loadedFrom !== "")
                parts.push(qsTr("from %1, not staged yet").arg(loadedFrom));
            return parts.join(" · ");
        }

        function loadFile(file: url) {
            if (!binaryValue.loadFile(file))
                return;
            bytesLoaded = true;
            loadedFrom = file.toString().replace(/^.*\//, "");
            mode = binaryMode();
        }

        function setMode(next: string) {
            if (binary) {
                mode = next;
                return;
            }
            if (next === "constructor") {
                if (!constructor.load(valueArea.text)) {
                    modeError = constructor.json.error;
                    return;
                }
                modeError = "";
            } else {
                syncText();
            }
            mode = next;
            root.jsonMode = next;
            if (next === "code")
                valueArea.forceActiveFocus();
        }

        // The constructor's document into the text, when it was changed there.
        function syncText() {
            if (!constructing)
                return;
            constructor.forceActiveFocus(); // the field being typed in commits its edit
            if (constructor.json.modified)
                valueArea.text = constructor.json.toJson(false);
        }

        function accept() {
            if (binary) {
                if (canEdit && bytesLoaded)
                    root.model.setBytes(row, column, binaryValue.bytes);
                close();
                return;
            }
            syncText();
            if (!canEdit || valueArea.text === shown) {
                close();
                return;
            }
            if (problem !== "")
                return;
            root.model.setText(row, column, valueArea.text);
            close();
        }

        objectName: "valueEditor"
        parent: T.Overlay.overlay
        anchors.centerIn: parent
        width: Math.min(820, (parent?.width ?? 800) - 2 * Theme.space.xl)
        height: Math.min(600, (parent?.height ?? 600) - 2 * Theme.space.xl)
        modal: true
        focus: true
        onClosed: root.focusGrid()

        BinaryValue {
            id: binaryValue
        }

        // Made on first use: a FileDialog is costly to create, and most grids never need one.
        Component {
            id: bytesDialogComponent

            FileDialog {
                onAccepted: valueEditor.bytesDialogSaves ? binaryValue.saveFile(selectedFile) :
                                                           valueEditor.loadFile(selectedFile)
            }
        }

        Connections {
            target: root.browser
            enabled: valueEditor.loading

            function onFullValueLoaded(row: int, column: int) {
                if (row !== valueEditor.row || column !== valueEditor.column)
                    return;
                valueEditor.loading = false;
                valueEditor.state = root.model.cellState(row, column);
                valueEditor.show(root.model.editText(row, column), false);
            }

            function onFullValueFailed(row: int, column: int, error: string) {
                if (row !== valueEditor.row || column !== valueEditor.column)
                    return;
                valueEditor.loading = false;
                valueEditor.loadError = error;
                valueEditor.show(root.model.editText(row, column), false);
            }
        }

        contentItem: ColumnLayout {
            spacing: Theme.space.s

            RowLayout {
                spacing: Theme.space.s

                Label {
                    text: valueEditor.column >= 0 ? root.model.columnName(valueEditor.column) : ""
                    font.bold: true
                    elide: Text.ElideRight
                    Layout.maximumWidth: valueEditor.width / 2
                }

                Label {
                    text: valueEditor.state.type ?? ""
                    font: Theme.font.uiSmall
                    color: Theme.color.textMuted
                }

                Label {
                    visible: !valueEditor.canEdit && !valueEditor.loading
                    text: qsTr("read-only")
                    font: Theme.font.uiSmall
                    color: Theme.color.textMuted
                }

                Item {
                    Layout.fillWidth: true
                }

                // Code | Constructor (design-system.md §8.5).
                Rectangle {
                    visible: valueEditor.language === "json" || valueEditor.binary
                    implicitWidth: modeRow.implicitWidth + 2 * Theme.space.xxs
                    implicitHeight: modeRow.implicitHeight + 2 * Theme.space.xxs
                    radius: Theme.radius.control
                    color: Theme.color.bgSunken
                    border.color: Theme.color.borderSubtle

                    Row {
                        id: modeRow

                        anchors.centerIn: parent

                        Repeater {
                            model: valueEditor.modes

                            ToolButton {
                                required property var modelData

                                objectName: "jsonMode_" + modelData.mode
                                text: modelData.label
                                implicitHeight: Theme.size.controlSmall
                                font: Theme.font.uiSmall
                                checkable: true
                                checked: valueEditor.mode === modelData.mode
                                enabled: !valueEditor.loading && (modelData.mode !== "image"
                                                                  || binaryValue.imageFormat !== "")
                                onClicked: {
                                    checked = Qt.binding(() => valueEditor.mode === modelData.mode);
                                    valueEditor.setMode(modelData.mode);
                                }
                            }
                        }
                    }
                }

                Button {
                    visible: valueEditor.language === "json" && !valueEditor.constructing
                    text: qsTr("Format")
                    small: true
                    variant: "ghost"
                    enabled: valueEditor.canEdit || valueEditor.language === "json"
                    onClicked: valueArea.text = root.model.reformatJson(valueArea.text, false)
                }

                Button {
                    visible: valueEditor.language === "json" && !valueEditor.constructing
                    text: qsTr("Compact")
                    small: true
                    variant: "ghost"
                    onClicked: valueArea.text = root.model.reformatJson(valueArea.text, true)
                }

                CheckBox {
                    id: wrapBox

                    visible: !valueEditor.constructing && (!valueEditor.binary || valueEditor.mode
                                                           === "text")
                    text: qsTr("Wrap")
                    checked: true
                }
            }

            ScrollView {
                visible: !valueEditor.constructing && !valueEditor.binary
                Layout.fillWidth: true
                Layout.fillHeight: true

                TextArea {
                    id: valueArea

                    objectName: "valueArea"
                    readOnly: !valueEditor.canEdit
                    selectByMouse: true
                    font: Theme.font.code
                    wrapMode: wrapBox.checked ? TextEdit.Wrap : TextEdit.NoWrap
                    placeholderText: valueEditor.loading ? qsTr("Loading the whole value…") : ""
                    Keys.onPressed: event => {
                        if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter) && (
                                    event.modifiers & Qt.ControlModifier)) {
                            valueEditor.accept();
                            event.accepted = true;
                        } else if (event.key === Qt.Key_Tab && !valueArea.readOnly) {
                            valueArea.insert(valueArea.cursorPosition, "  ");
                            event.accepted = true;
                        }
                    }
                }
            }

            BinaryViewer {
                id: binaryViewer

                objectName: "binaryViewer"
                visible: valueEditor.binary
                value: binaryValue
                mode: valueEditor.mode
                wrap: wrapBox.checked
                activeFocusOnTab: true
                Layout.fillWidth: true
                Layout.fillHeight: true
                Keys.onPressed: event => {
                    if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter) && (
                                event.modifiers & Qt.ControlModifier)) {
                        valueEditor.accept();
                        event.accepted = true;
                    }
                }
            }

            JsonConstructor {
                id: constructor

                objectName: "jsonConstructor"
                visible: valueEditor.constructing
                readOnly: !valueEditor.canEdit
                Layout.fillWidth: true
                Layout.fillHeight: true
                Keys.onPressed: event => {
                    if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter) && (
                                event.modifiers & Qt.ControlModifier)) {
                        valueEditor.accept();
                        event.accepted = true;
                    }
                }
            }

            CodeHighlighter {
                textDocument: valueArea.textDocument
                language: valueEditor.language
                dark: Theme.dark
            }

            RowLayout {
                spacing: Theme.space.s

                BusyIndicator {
                    visible: valueEditor.loading
                    running: visible
                    Layout.preferredWidth: Theme.size.iconSmall
                    Layout.preferredHeight: Theme.size.iconSmall
                }

                Label {
                    objectName: "valueStatus"
                    Layout.fillWidth: true
                    elide: Text.ElideRight
                    font: Theme.font.uiSmall
                    color: valueEditor.problem !== "" || valueEditor.loadError !== ""
                           || valueEditor.modeError !== "" || valueEditor.constructing
                           && constructor.notice !== "" || valueEditor.binary && binaryValue.error
                           !== "" ? Theme.color.danger : Theme.color.textMuted
                    text: {
                        if (valueEditor.binary)
                            return valueEditor.binaryStatus();
                        if (valueEditor.modeError !== "")
                            return qsTr("Not valid JSON, so no constructor: %1").arg(
                                        valueEditor.modeError);
                        if (valueEditor.constructing)
                            return constructor.notice !== "" ? constructor.notice : "✓ " + qsTr(
                                                                   "valid JSON · %n node(s)", "",
                                                                   constructor.json.nodeCount);
                        if (valueEditor.problem !== "")
                            return valueEditor.problem;
                        if (valueEditor.loadError !== "")
                            return qsTr("Could not load the whole value: %1").arg(
                                        valueEditor.loadError);
                        const counts = qsTr("%n line(s)", "", valueArea.lineCount) + " · " + qsTr("%n character(s)",
                                                                                                  "", valueArea.length);
                        const state = valueEditor.state;
                        if (state.truncated && !valueEditor.loading)
                            return qsTr("Cut short for the grid: %1 of %2").arg(Qt.locale(
                                                                                    ).formattedDataSize(
                                                                                    valueArea.length)).arg(
                                        Qt.locale().formattedDataSize(state.fullSize)) + " · "
                                    + counts;
                        return counts;
                    }
                }

                Button {
                    objectName: "loadBytes"
                    visible: valueEditor.binary && valueEditor.canEdit
                    text: qsTr("Load from File…")
                    small: true
                    variant: "ghost"
                    onClicked: valueEditor.openBytesDialog(false)
                }

                Button {
                    visible: valueEditor.binary && !valueEditor.loading
                    text: qsTr("Save to File…")
                    small: true
                    variant: "ghost"
                    onClicked: valueEditor.openBytesDialog(true)
                }

                Button {
                    text: qsTr("NULL")
                    small: true
                    variant: "ghost"
                    visible: valueEditor.canEdit && valueEditor.state.nullable === true
                    onClicked: {
                        root.model.setNull([root.model.index(valueEditor.row, valueEditor.column)]);
                        valueEditor.close();
                    }
                }

                Button {
                    visible: !valueEditor.binary
                    text: qsTr("Copy")
                    small: true
                    variant: "ghost"
                    onClicked: {
                        valueEditor.syncText();
                        valueArea.selectAll();
                        valueArea.copy();
                        valueArea.deselect();
                    }
                }

                Button {
                    text: valueEditor.canEdit ? qsTr("Cancel") : qsTr("Close")
                    small: true
                    onClicked: valueEditor.close()
                }

                Button {
                    objectName: "valueOk"
                    visible: valueEditor.canEdit
                    text: qsTr("OK")
                    small: true
                    variant: "primary"
                    enabled: valueEditor.problem === ""
                    ToolTip.visible: hovered
                    ToolTip.delay: 500
                    ToolTip.text: qsTr("Stage the value (Ctrl+Enter)")
                    onClicked: valueEditor.accept()
                }
            }
        }
    }
}
