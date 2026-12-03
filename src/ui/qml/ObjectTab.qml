// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// A table or view opened from the object tree (roadmap 1.11a, 1.11b): its rows page by page
// (specs/data-grid.md §2), a WHERE box with per-object history (§3), header sorting, a pager,
// the row count and selection stats in the footer. The sort, column order / visibility / widths
// and the filter history are remembered per object (UiState "grid.object:<session>|<path>").
Rectangle {
    id: root

    required property string sessionId
    required property var path

    readonly property string stateKey: "grid.object:" + sessionId + "|" + JSON.stringify(path)
    // { sort, columns: { order, hidden }, widths: { name: px }, history: [where…] }
    readonly property var savedState: UiState.value(stateKey, {})
    property var history: savedState.history ?? []
    // Staged grid edits (specs/data-grid.md §5): Main asks before closing a tab that has some.
    readonly property int changeCount: tableBrowser.model.changeCount
    readonly property bool isProd: Sessions.info(sessionId).level === "prod"
    // A passing message from the grid (paste results), shown in the staged bar for a while.
    property string notice

    // A foreign key followed (specs/data-grid.md §7): Main opens or focuses the parent's tab.
    signal openReference(var path, string title, string filter)

    function formatCount(n: real): string {
        return Number(n).toLocaleString(Qt.locale(), "f", 0);
    }

    function applyFilter(text: string) {
        const where = text.trim();
        tableBrowser.where = where;
        if (where !== "")
            root.history = [where].concat(root.history.filter(h => h !== where)).slice(0, 10);
        saveTimer.restart();
    }

    // Apply (Ctrl+S): straight away, except on production where the SQL is shown first.
    function requestApply() {
        if (root.changeCount === 0 || tableBrowser.applying)
            return;
        if (root.isProd)
            previewDialog.show(true);
        else
            tableBrowser.apply();
    }

    function saveState() {
        UiState.setValue(stateKey, {
                             sort: tableBrowser.sort,
                             columns: tableBrowser.model.columnState,
                             widths: grid.columnWidths,
                             history: root.history
                         });
    }

    color: Theme.color.bgCanvas

    Component.onCompleted: {
        if (savedState.columns)
            tableBrowser.model.columnState = savedState.columns;
    }
    Component.onDestruction: {
        if (saveTimer.running)
            root.saveState();
    }

    Timer {
        id: noticeTimer

        interval: 6000
        onTriggered: root.notice = ""
    }

    Timer {
        id: saveTimer

        interval: 500
        onTriggered: root.saveState()
    }

    TableBrowser {
        id: tableBrowser

        sessionId: root.sessionId
        path: root.path
        pageSize: Math.max(1, Settings.value("grid.pageSize"))
        sort: root.savedState.sort ?? []
        onQueryChanged: saveTimer.restart()
        // Paging, sorting or filtering with staged changes: apply, discard or stay.
        onChangesPending: pendingDialog.open()
    }

    Shortcut {
        sequences: [StandardKey.Save]
        enabled: root.visible && root.changeCount > 0
        onActivated: root.requestApply()
    }

    Connections {
        target: tableBrowser.model

        function onColumnStateChanged() {
            saveTimer.restart();
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        // Toolbar: refresh / cancel, and the statement that produced the page.
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: Theme.size.toolbar
            color: Theme.color.bgSurface

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: Theme.space.s
                anchors.rightMargin: Theme.space.s
                spacing: Theme.space.xs

                ToolButton {
                    icon.name: tableBrowser.loading ? "player-stop" : "refresh"
                    icon.color: tableBrowser.loading ? Theme.color.danger : "transparent"
                    ToolTip.text: tableBrowser.loading ? qsTr("Cancel") : qsTr("Reload")
                    onClicked: tableBrowser.loading ? tableBrowser.cancel() : tableBrowser.reload()
                }

                ToolButton {
                    objectName: "insertRow"
                    visible: grid.editable
                    icon.name: "plus"
                    ToolTip.text: qsTr("Insert row (Ctrl+Insert)")
                    onClicked: grid.insertRow()
                }

                ToolButton {
                    visible: grid.editable
                    icon.name: "trash"
                    ToolTip.text: qsTr("Delete selected rows (Ctrl+Delete)")
                    onClicked: grid.deleteSelection()
                }

                // Why the rows can't be edited (no key, a view, a read-only session).
                OwlIcon {
                    visible: tableBrowser.readOnlyReason !== "" && grid.model.columnCount > 0
                    name: "lock"
                    size: Theme.size.iconSmall
                    color: Theme.color.textMuted
                    ToolTip.visible: lockHover.hovered
                    ToolTip.text: tableBrowser.readOnlyReason

                    HoverHandler {
                        id: lockHover
                    }
                }

                Label {
                    Layout.fillWidth: true
                    text: tableBrowser.sql
                    font: Theme.font.code
                    color: Theme.color.textMuted
                    elide: Text.ElideRight
                }

                BusyIndicator {
                    visible: tableBrowser.loading
                    running: visible
                    Layout.preferredWidth: Theme.size.iconSmall
                    Layout.preferredHeight: Theme.size.iconSmall
                }
            }

            Rectangle {
                anchors.bottom: parent.bottom
                width: parent.width
                height: 1
                color: Theme.color.borderDefault
            }
        }

        // The WHERE box (§3): raw SQL, Enter applies, Esc reverts, Up/Down walk the history.
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: Theme.size.toolbar
            color: Theme.color.bgSurface

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: Theme.space.s
                anchors.rightMargin: Theme.space.s
                spacing: Theme.space.xs

                OwlIcon {
                    name: "filter"
                    size: Theme.size.iconSmall
                    color: tableBrowser.where !== "" ? Theme.color.accentText :
                                                       Theme.color.textMuted
                }

                Label {
                    text: "WHERE"
                    font: Theme.font.code
                    color: Theme.color.textMuted
                }

                TextField {
                    id: whereField

                    property int historyIndex: -1

                    objectName: "whereField"
                    Layout.fillWidth: true
                    text: tableBrowser.where
                    placeholderText: qsTr("SQL condition, e.g. price > 10 AND name LIKE 'a%'")
                    font: Theme.font.code
                    error: tableBrowser.error !== "" && tableBrowser.where !== ""
                    Accessible.name: qsTr("Filter rows")
                    onAccepted: {
                        historyIndex = -1;
                        root.applyFilter(text);
                    }
                    Keys.onEscapePressed: event => {
                        if (text !== tableBrowser.where) {
                            text = tableBrowser.where;
                            historyIndex = -1;
                            event.accepted = true;
                        } else {
                            event.accepted = false;
                        }
                    }
                    Keys.onUpPressed: {
                        if (historyIndex + 1 < root.history.length)
                            text = root.history[++historyIndex];
                    }
                    Keys.onDownPressed: {
                        if (historyIndex > 0)
                            text = root.history[--historyIndex];
                        else if (historyIndex === 0) {
                            historyIndex = -1;
                            text = tableBrowser.where;
                        }
                    }
                }

                ToolButton {
                    icon.name: "history"
                    enabled: root.history.length > 0
                    ToolTip.text: qsTr("Recent filters")
                    onClicked: historyMenu.popup(this, 0, height)
                }

                ToolButton {
                    objectName: "clearFilter"
                    icon.name: "x"
                    enabled: tableBrowser.where !== "" || whereField.text !== ""
                    ToolTip.text: qsTr("Clear the filter")
                    onClicked: {
                        whereField.text = "";
                        root.applyFilter("");
                    }
                }

                ToolButton {
                    icon.name: "columns"
                    ToolTip.text: qsTr("Columns…")
                    onClicked: grid.openColumnChooser()
                }
            }

            Rectangle {
                anchors.bottom: parent.bottom
                width: parent.width
                height: 1
                color: Theme.color.borderDefault
            }

            Menu {
                id: historyMenu

                Repeater {
                    model: root.history

                    MenuItem {
                        required property string modelData

                        text: modelData.length > 60 ? modelData.substring(0, 59) + "…" : modelData
                        onTriggered: root.applyFilter(modelData)
                    }
                }
                MenuSeparator {}
                MenuItem {
                    text: qsTr("Clear History")
                    onTriggered: {
                        root.history = [];
                        saveTimer.restart();
                    }
                }
            }
        }

        // Inline error (a failed page keeps the previous rows).
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: Math.max(errorText.implicitHeight, Theme.size.controlSmall) + 2
                                    * Theme.space.xs
            visible: tableBrowser.error !== "" && grid.model.columnCount > 0
            color: Theme.color.dangerSubtle

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: Theme.space.s
                anchors.rightMargin: Theme.space.s
                spacing: Theme.space.s

                Label {
                    id: errorText

                    Layout.fillWidth: true
                    text: tableBrowser.error
                    color: Theme.color.danger
                    wrapMode: Text.Wrap
                }

                Button {
                    text: tableBrowser.connected ? qsTr("Retry") : qsTr("Connect")
                    small: true
                    onClicked: tableBrowser.connected ? tableBrowser.reload() : Sessions.open(
                                                            root.sessionId)
                }
            }
        }

        // Staged changes (§5.3): nothing runs until Apply.
        Rectangle {
            objectName: "stagedBar"
            Layout.fillWidth: true
            Layout.preferredHeight: Math.max(stagedRow.implicitHeight, Theme.size.toolbar)
            visible: root.changeCount > 0 || tableBrowser.applyError !== "" || root.notice !== ""
            color: tableBrowser.applyError !== "" ? Theme.color.dangerSubtle :
                                                    Theme.color.warningSubtle

            RowLayout {
                id: stagedRow

                anchors.fill: parent
                anchors.leftMargin: Theme.space.s
                anchors.rightMargin: Theme.space.s
                spacing: Theme.space.s

                OwlIcon {
                    name: tableBrowser.applyError !== "" ? "alert-circle" : "pencil"
                    size: Theme.size.iconSmall
                    color: tableBrowser.applyError !== "" ? Theme.color.danger : Theme.color.warning
                }

                Label {
                    objectName: "stagedText"
                    Layout.fillWidth: true
                    text: {
                        if (tableBrowser.applyError !== "")
                            return qsTr("Apply failed: %1").arg(tableBrowser.applyError);
                        const staged = root.changeCount > 0 ? qsTr("%n change(s) staged", "",
                                                                   root.changeCount) : "";
                        return [staged, root.notice].filter(t => t !== "").join(" · ");
                    }
                    color: tableBrowser.applyError !== "" ? Theme.color.danger :
                                                            Theme.color.textPrimary
                    wrapMode: Text.Wrap
                    maximumLineCount: 3
                    elide: Text.ElideRight
                }

                BusyIndicator {
                    visible: tableBrowser.applying
                    running: visible
                    Layout.preferredWidth: Theme.size.iconSmall
                    Layout.preferredHeight: Theme.size.iconSmall
                }

                ToolButton {
                    icon.name: "arrow-back-up"
                    enabled: grid.model.canUndo && !tableBrowser.applying
                    ToolTip.text: qsTr("Undo (Ctrl+Z)")
                    onClicked: grid.model.undo()
                }

                ToolButton {
                    icon.name: "arrow-forward-up"
                    enabled: grid.model.canRedo && !tableBrowser.applying
                    ToolTip.text: qsTr("Redo (Ctrl+Shift+Z)")
                    onClicked: grid.model.redo()
                }

                Button {
                    text: qsTr("Preview SQL")
                    small: true
                    variant: "ghost"
                    enabled: root.changeCount > 0
                    onClicked: previewDialog.show(false)
                }

                Button {
                    objectName: "discardChanges"
                    text: qsTr("Discard")
                    small: true
                    enabled: root.changeCount > 0 && !tableBrowser.applying
                    onClicked: tableBrowser.discardChanges()
                }

                Button {
                    objectName: "applyChanges"
                    text: qsTr("Apply")
                    small: true
                    variant: "primary"
                    enabled: root.changeCount > 0 && !tableBrowser.applying
                    ToolTip.visible: hovered
                    ToolTip.delay: 500
                    ToolTip.text: qsTr("Run the changes in one transaction (Ctrl+S)")
                    onClicked: root.requestApply()
                }
            }
        }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true

            DataGrid {
                id: grid

                anchors.fill: parent
                model: tableBrowser.model
                browser: tableBrowser
                readOnly: tableBrowser.applying
                columnWidths: root.savedState.widths ?? {}
                onApplyRequested: root.requestApply()
                onOpenReference: (path, title, filter) => root.openReference(path, title, filter)
                onNotice: text => {
                    root.notice = text;
                    noticeTimer.restart();
                }
                visible: tableBrowser.model.columnCount > 0
                onColumnWidthsChanged: saveTimer.restart()
            }

            EmptyState {
                anchors.fill: parent
                visible: tableBrowser.model.columnCount === 0 && !tableBrowser.loading
                iconName: tableBrowser.error === "" ? "table" : "alert-circle"
                title: !tableBrowser.connected ? qsTr("Not connected") : tableBrowser.error !== ""
                                                 ? qsTr("Could not load the rows") : qsTr(
                                                       "No columns")
                text: !tableBrowser.connected ? qsTr("Connect the session to see the rows.") :
                                                tableBrowser.error
                actionText: !tableBrowser.connected ? qsTr("Connect") : tableBrowser.error !== ""
                                                      ? qsTr("Retry") : ""
                onActionTriggered: tableBrowser.connected ? tableBrowser.reload() : Sessions.open(
                                                                root.sessionId)
            }
        }

        // Footer: pager, count, timing, selection stats (decision 106).
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: Theme.size.toolbar
            color: Theme.color.bgSurface

            Rectangle {
                width: parent.width
                height: 1
                color: Theme.color.borderDefault
            }

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: Theme.space.s
                anchors.rightMargin: Theme.space.s
                spacing: Theme.space.xs

                ToolButton {
                    icon.name: "chevron-left"
                    enabled: tableBrowser.offset > 0 && !tableBrowser.loading
                    ToolTip.text: qsTr("Previous page")
                    onClicked: tableBrowser.previousPage()
                }

                Label {
                    objectName: "pagerText"
                    text: {
                        const rows = tableBrowser.model.loadedRows;
                        const range = rows === 0 ? qsTr("No rows") : qsTr("%1–%2").arg(root.formatCount(
                                                                                           tableBrowser.offset
                                                                                           + 1)).arg(
                                                       root.formatCount(tableBrowser.offset
                                                                        + rows));
                        if (rows === 0 && tableBrowser.totalExact)
                            return range;
                        if (tableBrowser.totalRows < 0)
                            return qsTr("%1 of ?").arg(range);
                        return qsTr("%1 of %2%3").arg(range).arg(tableBrowser.totalExact ? "" : "~").arg(
                                    root.formatCount(tableBrowser.totalRows));
                    }
                    font: Theme.font.uiSmall
                    color: Theme.color.textSecondary
                }

                ToolButton {
                    icon.name: "chevron-right"
                    enabled: tableBrowser.hasMore && !tableBrowser.loading
                    ToolTip.text: qsTr("Next page")
                    onClicked: tableBrowser.nextPage()
                }

                Button {
                    visible: !tableBrowser.totalExact
                    text: tableBrowser.counting ? qsTr("Counting…") : qsTr("Count rows")
                    small: true
                    variant: "ghost"
                    enabled: !tableBrowser.counting
                    onClicked: tableBrowser.countRows()
                }

                Label {
                    visible: !tableBrowser.loading && tableBrowser.model.columnCount > 0
                    text: qsTr("%1 ms").arg(tableBrowser.elapsedMs)
                    font: Theme.font.uiSmall
                    color: Theme.color.textMuted
                }

                Item {
                    Layout.fillWidth: true
                }

                Label {
                    visible: grid.stats.count > 1
                    text: grid.stats.numeric ? qsTr("Sel %1 · Σ %2 · avg %3 · min %4 · max %5").arg(
                                                   grid.stats.count).arg(grid.stats.sum).arg(
                                                   grid.stats.avg).arg(grid.stats.min).arg(
                                                   grid.stats.max) : qsTr("Sel %1").arg(
                                                   grid.stats.count)
                    font: Theme.font.uiSmall
                    color: Theme.color.textSecondary
                    elide: Text.ElideLeft
                    Layout.maximumWidth: root.width / 2
                }
            }
        }
    }

    // The statements Apply runs, as they run (literals inlined). On production Apply goes
    // through here.
    Dialog {
        id: previewDialog

        property bool confirming: false
        property var statements: []

        function show(confirming: bool) {
            previewDialog.confirming = confirming;
            previewDialog.statements = tableBrowser.changeSql();
            open();
        }

        objectName: "previewDialog"
        title: confirming ? qsTr("Apply on production?") : qsTr("Pending Changes")
        modal: true
        width: Math.min(720, root.width - 2 * Theme.space.xl)
        height: Math.min(520, root.height - 2 * Theme.space.xl)
        anchors.centerIn: parent
        onAccepted: tableBrowser.apply()

        ColumnLayout {
            anchors.fill: parent
            spacing: Theme.space.s

            Label {
                Layout.fillWidth: true
                visible: previewDialog.confirming
                wrapMode: Text.Wrap
                text: qsTr(
                          "“%1” is a production session. These statements run in one transaction:").arg(
                          Sessions.info(root.sessionId).name ?? "")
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
                    text: previewDialog.statements.join(";\n") + (previewDialog.statements.length
                                                                  > 0 ? ";" : "")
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
                variant: previewDialog.confirming ? "danger" : "primary"
                enabled: previewDialog.statements.length > 0 && !tableBrowser.applying
                DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
            }
        }
    }

    // Leaving the page with staged changes.
    Dialog {
        id: pendingDialog

        objectName: "pendingDialog"
        title: qsTr("Staged Changes")
        modal: true
        width: 420
        anchors.centerIn: parent
        closePolicy: Popup.NoAutoClose

        Label {
            anchors.left: parent.left
            anchors.right: parent.right
            wrapMode: Text.Wrap
            text: qsTr("This page has %n staged change(s). Apply them before moving on?", "",
                       root.changeCount)
        }

        footer: DialogButtonBox {
            Button {
                text: qsTr("Cancel")
                onClicked: {
                    pendingDialog.close();
                    tableBrowser.cancelPending();
                }
            }

            Button {
                text: qsTr("Discard")
                variant: "danger"
                onClicked: {
                    pendingDialog.close();
                    tableBrowser.discardChanges();
                }
            }

            Button {
                text: qsTr("Apply")
                variant: "primary"
                onClicked: {
                    pendingDialog.close();
                    root.requestApply();
                }
            }
        }
    }
}
