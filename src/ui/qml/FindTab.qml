// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// A Find tab (specs/find-in-database.md §2, decisions 239–242): searches one database's tables
// for text on the tab's own connection and lists the tables with matches. Opening a result shows
// the table's object tab filtered to the matching rows.
Rectangle {
    id: root

    required property string sessionId
    // The database searched (empty: the session's); fixed for the tab.
    required property string database
    // The tab's connection is opened under this id.
    required property string tabId

    property var session: Sessions.info(sessionId)
    property string sessionState: Sessions.state(sessionId)
    readonly property bool connected: sessionState === "connected"
    property bool pendingStart: false // Find pressed while the session connects
    // The form saved with the workspace (viewState()), applied when the tab is restored.
    property var initialView: ({})
    // Reopened with a search's form but not its results: "Run the search again".
    property bool restored: false
    readonly property alias searchModel: search

    // A result to open: the table's object tab with `filter` in its WHERE box.
    signal openRequested(var path, string title, string icon, string filter)
    // A search started for `text` (the tab's title follows it).
    signal searched(string text)

    function find() {
        if (search.text === "")
            return;
        restored = false;
        root.searched(search.text);
        if (!connected) {
            pendingStart = true;
            Sessions.open(sessionId);
            return;
        }
        search.start();
    }

    function stop() {
        pendingStart = false;
        search.stop();
    }

    function open(row: int) {
        const result = search.openResult(row);
        if (result.path !== undefined)
            root.openRequested(result.path, result.title, result.icon, result.filter);
    }

    // The tab closes: its connection with it.
    function release() {
        pendingStart = false;
        search.release();
    }

    // The schema picker (specs §2): an empty selection searches all of them.
    function scopeChecked(name: string): bool {
        return search.selectedScopes.length === 0 || search.selectedScopes.includes(name);
    }

    // Checks or unchecks one; at least one stays checked.
    function setScope(name: string, on: bool) {
        const before = search.selectedScopes.length === 0 ? search.scopes : search.selectedScopes;
        const picked = search.scopes.filter(n => n === name ? on : before.includes(n));
        if (picked.length > 0)
            search.selectedScopes = picked.length === search.scopes.length ? [] : picked;
    }

    // The tree's Find in Database… / Find in Table… (Sidebar.findRequested): {scope,
    // includeViews, table}.
    function applyOptions(options: var) {
        if (options.scope)
            search.selectedScopes = [options.scope];
        if (options.includeViews)
            search.includeViews = true;
        if (options.table)
            search.tables = [options.table];
    }

    // The one table searched (Find in Table…): "schema.table" or "table"; empty: all of them.
    function tableName(): string {
        const path = search.tables[0];
        if (!path)
            return "";
        const schema = path.find(p => p.kind === "schema")?.name ?? "";
        const name = path[path.length - 1].name;
        return schema !== "" ? schema + "." + name : name;
    }

    // The form, saved with the workspace (Main.saveTabs); results are not.
    function viewState(): var {
        return {
            text: search.text,
            matchMode: search.matchMode,
            matchCase: search.matchCase,
            allTypes: search.allTypes,
            includeViews: search.includeViews,
            rowsPerTable: search.rowsPerTable,
            scopes: search.selectedScopes,
            tables: search.tables
        };
    }

    function restoreView(view: var) {
        if (typeof view?.text !== "string")
            return;
        search.text = view.text;
        search.matchMode = view.matchMode ?? DatabaseSearch.Contains;
        search.matchCase = view.matchCase === true;
        search.allTypes = view.allTypes === true;
        search.includeViews = view.includeViews === true;
        search.rowsPerTable = view.rowsPerTable ?? 100;
        search.selectedScopes = view.scopes ?? [];
        search.tables = view.tables ?? [];
        restored = view.text !== "";
    }

    function focusText() {
        findField.forceActiveFocus();
        findField.selectAll();
    }

    // "850 ms", "4.2 s"
    function duration(ms: real): string {
        return ms < 1000 ? qsTr("%1 ms").arg(Math.round(ms)) : qsTr("%1 s").arg((ms / 1000).toLocaleString(
                                                                                    Qt.locale(), "f",
                                                                                    1));
    }

    function progressText(): string {
        const skipped = search.tablesSkipped > 0 ? " · " + qsTr("%n with nothing to search", "",
                                                                search.tablesSkipped) : "";
        switch (search.state) {
        case DatabaseSearch.Listing:
            return qsTr("Listing tables…");
        case DatabaseSearch.Confirming:
            return qsTr("Waiting for confirmation");
        case DatabaseSearch.Searching:
            return qsTr("%1 of %2 tables · %n with matches", "", search.tablesMatched).arg(
                        search.tablesDone).arg(search.tablesTotal);
        case DatabaseSearch.Finished:
            return qsTr("Searched %n table(s) in %1", "", search.tablesTotal).arg(duration(
                                                                                      search.elapsedMs))
                    + " · " + qsTr("%n with matches", "", search.tablesMatched) + skipped;
        case DatabaseSearch.Stopped:
            return qsTr("Stopped after %1 of %2 tables · %n with matches", "",
                        search.tablesMatched).arg(search.tablesDone).arg(search.tablesTotal);
        case DatabaseSearch.Failed:
            return search.error;
        }
        return "";
    }

    color: Theme.color.bgCanvas
    Component.onCompleted: {
        restoreView(initialView);
        if (connected)
            search.loadScopes();
    }

    DatabaseSearch {
        id: search

        sessionId: root.sessionId
        tabId: root.tabId
        database: root.database
        onConfirmationNeeded: tables => {
            const name = root.session.name ?? "";
            confirmDialog.text = root.database !== "" ? qsTr(
                                                            "Search %n table(s) of %1 on “%2”? Each table is read in full.",
                                                            "", tables).arg(root.database).arg(
                                                            name) : qsTr(
                                                            "Search %n table(s) on “%1”? Each table is read in full.",
                                                            "", tables).arg(name);
            confirmDialog.open();
        }
    }

    Connections {
        target: Sessions

        function onSessionStateChanged(sessionId: string) {
            if (sessionId !== root.sessionId)
                return;
            root.session = Sessions.info(sessionId);
            root.sessionState = Sessions.state(sessionId);
            if (root.sessionState === "connected")
                search.loadScopes();
            if (!root.pendingStart)
                return;
            if (root.sessionState === "connected") {
                root.pendingStart = false;
                search.start();
            } else if (root.sessionState === "" || root.sessionState === "failed") {
                root.pendingStart = false;
            }
        }
    }

    ConfirmDialog {
        id: confirmDialog

        objectName: "findConfirmDialog"
        title: qsTr("Find in Database")
        confirmText: qsTr("Search")
        anchors.centerIn: parent
        onConfirmed: search.confirm()
        onRejected: search.stop()
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        // The form: what to find, where, and how.
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: form.implicitHeight + 2 * Theme.space.m
            color: Theme.color.bgSurface

            GridLayout {
                id: form

                anchors.fill: parent
                anchors.margins: Theme.space.m
                columns: 2
                columnSpacing: Theme.space.m
                rowSpacing: Theme.space.s

                Label {
                    text: qsTr("Find")
                    color: Theme.color.textSecondary
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: Theme.space.s

                    TextField {
                        id: findField

                        objectName: "findText"
                        Layout.fillWidth: true
                        Layout.maximumWidth: 480
                        placeholderText: qsTr("Text to find in every table")
                        text: search.text
                        Accessible.name: qsTr("Text to find")
                        onTextChanged: search.text = text
                        onAccepted: root.find()
                    }

                    ComboBox {
                        objectName: "findMatch"
                        model: [qsTr("Contains"), qsTr("Exact"), qsTr("Starts with")]
                        currentIndex: search.matchMode
                        Layout.preferredWidth: 140
                        Accessible.name: qsTr("Match")
                        onActivated: index => search.matchMode = index
                    }

                    CheckBox {
                        objectName: "findMatchCase"
                        text: qsTr("Match case")
                        checked: search.matchCase
                        onToggled: search.matchCase = checked
                    }
                }

                Label {
                    text: qsTr("In")
                    color: Theme.color.textSecondary
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: Theme.space.xs

                    ServerIcon {
                        tag: root.session.tag ?? ""
                    }

                    Label {
                        objectName: "findScope"
                        text: root.database !== "" ? qsTr("%1 › %2").arg(root.session.name ?? "").arg(
                                                         root.database) : root.session.name ?? ""
                        elide: Text.ElideRight
                        Layout.maximumWidth: 360
                    }

                    Label {
                        visible: scopeButton.visible
                        text: "›"
                        color: Theme.color.textMuted
                    }

                    // The schemas (PostgreSQL) or attached databases (SQLite) searched.
                    Button {
                        id: scopeButton

                        readonly property string allText: search.scopeKind === "schema" ? qsTr(
                                                                                              "All schemas") :
                                                                                          qsTr("All databases")

                        objectName: "findScopes"
                        visible: search.scopes.length > 1 && search.tables.length === 0
                        small: true
                        text: (search.selectedScopes.length === 0 ? allText :
                                                                    search.selectedScopes.join(
                                                                        ", ")) + "  ▾"
                        enabled: !search.running
                        Layout.maximumWidth: 280
                        Accessible.name: search.scopeKind === "schema" ? qsTr("Schemas") : qsTr(
                                                                             "Databases")
                        onClicked: scopePopup.open()

                        Popup {
                            id: scopePopup

                            objectName: "findScopePopup"
                            y: scopeButton.height + 2
                            width: 240
                            padding: Theme.space.s
                            onAboutToShow: search.loadScopes()

                            contentItem: ColumnLayout {
                                spacing: 0

                                CheckBox {
                                    objectName: "findAllScopes"
                                    text: scopeButton.allText
                                    checkState: search.selectedScopes.length === 0 ? Qt.Checked :
                                                                                     Qt.PartiallyChecked
                                    nextCheckState: () => Qt.Checked
                                    onClicked: search.selectedScopes = []
                                }

                                MenuSeparator {
                                    Layout.fillWidth: true
                                }

                                ListView {
                                    Layout.fillWidth: true
                                    Layout.preferredHeight: Math.min(contentHeight, 320)
                                    clip: true
                                    model: search.scopes
                                    boundsBehavior: Flickable.StopAtBounds
                                    ScrollBar.vertical: ScrollBar {}

                                    delegate: CheckBox {
                                        id: scopeBox

                                        required property string modelData

                                        width: ListView.view.width
                                        text: modelData
                                        checked: root.scopeChecked(modelData)
                                        onToggled: {
                                            root.setScope(modelData, checked);
                                            checked = Qt.binding(() => root.scopeChecked(
                                                                           scopeBox.modelData));
                                        }
                                    }
                                }
                            }
                        }
                    }

                    Label {
                        visible: search.tables.length > 0
                        text: "›"
                        color: Theme.color.textMuted
                    }

                    // Find in Table…: the one table, until widened to the whole database.
                    Label {
                        objectName: "findTable"
                        visible: search.tables.length > 0
                        text: root.tableName()
                        elide: Text.ElideRight
                        Layout.maximumWidth: 280
                    }

                    ToolButton {
                        objectName: "findWholeDatabase"
                        visible: search.tables.length > 0
                        enabled: !search.running
                        icon.name: "x"
                        ToolTip.text: qsTr("Search the whole database")
                        Accessible.name: ToolTip.text
                        onClicked: search.tables = []
                    }

                    Label {
                        visible: !root.connected
                        text: root.sessionState === "connecting" ? qsTr("connecting…") : qsTr(
                                                                       "not connected")
                        font: Theme.font.uiSmall
                        color: Theme.color.textMuted
                    }

                    Item {
                        Layout.preferredWidth: Theme.space.l
                    }

                    Label {
                        text: qsTr("Rows per table")
                        color: Theme.color.textSecondary
                    }

                    SpinBox {
                        objectName: "findRowsPerTable"
                        from: 1
                        to: 100000
                        editable: true
                        value: search.rowsPerTable
                        Accessible.name: qsTr("Rows per table")
                        onValueModified: search.rowsPerTable = value
                    }

                    Item {
                        Layout.fillWidth: true
                    }
                }

                Item {
                    Layout.preferredWidth: 1
                }

                RowLayout {
                    Layout.fillWidth: true
                    spacing: Theme.space.m

                    CheckBox {
                        objectName: "findAllTypes"
                        text: qsTr("Also numbers, dates and other types")
                        checked: search.allTypes
                        onToggled: search.allTypes = checked
                    }

                    CheckBox {
                        objectName: "findIncludeViews"
                        text: qsTr("Include views")
                        enabled: search.tables.length === 0
                        checked: search.includeViews
                        onToggled: search.includeViews = checked
                    }

                    Item {
                        Layout.fillWidth: true
                    }

                    Button {
                        objectName: "findStart"
                        text: qsTr("Find")
                        icon.name: "search"
                        highlighted: true
                        enabled: search.text !== "" && !search.running && !root.pendingStart
                        onClicked: root.find()
                    }

                    Button {
                        objectName: "findStop"
                        text: qsTr("Stop")
                        icon.name: "player-stop"
                        enabled: search.running || root.pendingStart
                        onClicked: root.stop()
                    }
                }
            }

            Rectangle {
                anchors.bottom: parent.bottom
                width: parent.width
                height: 1
                color: Theme.color.borderDefault
            }
        }

        // Progress, then the results' header.
        ColumnLayout {
            Layout.fillWidth: true
            Layout.leftMargin: Theme.space.m
            Layout.rightMargin: Theme.space.m
            Layout.topMargin: Theme.space.s
            spacing: Theme.space.xs
            visible: search.state !== DatabaseSearch.Idle

            ProgressBar {
                Layout.fillWidth: true
                visible: search.running
                indeterminate: search.state === DatabaseSearch.Listing || search.state
                               === DatabaseSearch.Confirming
                from: 0
                to: Math.max(1, search.tablesTotal)
                value: search.tablesDone
            }

            Label {
                objectName: "findProgress"
                Layout.fillWidth: true
                text: root.progressText()
                font: Theme.font.uiSmall
                color: search.state === DatabaseSearch.Failed ? Theme.color.danger :
                                                                Theme.color.textSecondary
                wrapMode: Text.Wrap
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.leftMargin: Theme.space.m + Theme.space.s
            Layout.rightMargin: Theme.space.m + Theme.space.s
            Layout.topMargin: Theme.space.s
            Layout.preferredHeight: Theme.size.row
            spacing: Theme.space.s
            visible: results.count > 0

            Label {
                text: qsTr("Table")
                font: Theme.font.uiSmall
                color: Theme.color.textMuted
                Layout.preferredWidth: results.tableWidth
            }

            Label {
                text: qsTr("Columns")
                font: Theme.font.uiSmall
                color: Theme.color.textMuted
                Layout.fillWidth: true
            }

            Label {
                text: qsTr("Rows")
                font: Theme.font.uiSmall
                color: Theme.color.textMuted
                horizontalAlignment: Text.AlignRight
                Layout.preferredWidth: results.rowsWidth
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 1
            color: Theme.color.borderSubtle
            visible: results.count > 0
        }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true

            ListView {
                id: results

                readonly property int tableWidth: Math.max(200, Math.round(width * 0.35))
                readonly property int rowsWidth: 220

                objectName: "findResults"
                anchors.fill: parent
                anchors.leftMargin: Theme.space.m
                anchors.rightMargin: Theme.space.m
                clip: true
                model: search
                currentIndex: -1
                activeFocusOnTab: true
                boundsBehavior: Flickable.StopAtBounds
                ScrollBar.vertical: ScrollBar {}
                Keys.onReturnPressed: root.open(currentIndex)
                Keys.onEnterPressed: root.open(currentIndex)

                delegate: ItemDelegate {
                    id: row

                    required property int index
                    required property string table
                    required property var model // its `icon` role: the button's own icon
                    required property var columns
                    required property int rows
                    required property bool more
                    required property string error

                    width: ListView.view.width
                    height: Theme.size.row
                    highlighted: ListView.isCurrentItem
                    onClicked: {
                        results.currentIndex = index;
                        results.forceActiveFocus();
                    }
                    onDoubleClicked: root.open(index)

                    ToolTip.visible: hover.hovered && row.error !== ""
                    ToolTip.delay: 500
                    ToolTip.text: row.error

                    HoverHandler {
                        id: hover
                    }

                    TapHandler {
                        acceptedButtons: Qt.RightButton
                        onTapped: point => {
                            results.currentIndex = row.index;
                            resultMenu.row = row.index;
                            resultMenu.popup(row, point.position);
                        }
                    }

                    contentItem: RowLayout {
                        spacing: Theme.space.s

                        RowLayout {
                            spacing: Theme.space.xs
                            Layout.preferredWidth: results.tableWidth
                            Layout.maximumWidth: results.tableWidth

                            OwlIcon {
                                name: row.model.icon
                                size: Theme.size.iconSmall
                                color: Theme.color.textSecondary
                            }

                            Label {
                                text: row.table
                                elide: Text.ElideRight
                                Layout.fillWidth: true
                            }
                        }

                        Label {
                            text: row.columns.length > 0 ? row.columns.join(", ") : "—"
                            font: Theme.font.code
                            color: row.columns.length > 0 ? Theme.color.textPrimary :
                                                            Theme.color.textMuted

                            elide: Text.ElideRight
                            Layout.fillWidth: true
                        }

                        RowLayout {
                            spacing: Theme.space.xs
                            Layout.preferredWidth: results.rowsWidth
                            Layout.maximumWidth: results.rowsWidth

                            Item {
                                Layout.fillWidth: true
                            }

                            OwlIcon {
                                visible: row.error !== ""
                                name: "alert-triangle"
                                size: Theme.size.iconSmall
                                color: Theme.color.danger
                            }

                            Label {
                                text: row.error !== "" ? row.error : row.more ? row.rows + "+" :
                                                                                row.rows
                                color: row.error !== "" ? Theme.color.danger :
                                                          Theme.color.textPrimary

                                elide: Text.ElideRight
                                horizontalAlignment: Text.AlignRight
                                Layout.maximumWidth: results.rowsWidth - Theme.size.iconSmall
                                                     - Theme.space.xs
                            }
                        }
                    }
                }
            }

            EmptyState {
                anchors.fill: parent
                readonly property bool again: root.restored && search.state === DatabaseSearch.Idle

                objectName: "findEmpty"
                visible: results.count === 0 && !search.running
                iconName: "search"
                title: again ? qsTr("Run the search again") : search.state
                               === DatabaseSearch.Finished ? qsTr("Nothing found") : qsTr(
                                                                 "Find text in every table")
                text: again ? qsTr("Results aren't kept when OwlSql closes.") : search.state
                              === DatabaseSearch.Finished ? qsTr(
                                                                "No table has a row that matches. Try other types or views, or another match.") :
                                                            qsTr("Text columns of every table are searched, one table at a time, on the tab's own connection.")
                actionText: again ? qsTr("Find Again") : ""
                onActionTriggered: root.find()
            }
        }
    }

    Menu {
        id: resultMenu

        property int row: -1

        MenuItem {
            objectName: "findOpenResult"
            text: qsTr("Open Matching Rows")
            icon.name: "table"
            onTriggered: root.open(resultMenu.row)
        }
        MenuItem {
            objectName: "findCopySql"
            text: qsTr("Copy SQL")
            icon.name: "copy"
            onTriggered: search.copySql(resultMenu.row)
        }
    }
}
