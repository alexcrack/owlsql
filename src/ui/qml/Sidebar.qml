// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// Left pane (decision 010): the object tree (roadmap 1.10, decision 176) — session folders and
// sessions, and below each open session its catalog, loaded as nodes are expanded.
Rectangle {
    id: root

    // A table or view to open in a tab (double-click, Enter, "Open").
    signal objectOpened(string sessionId, var path, string title, string icon)
    // `database`: the clicked node's (empty: the session's).
    signal queryRequested(string sessionId, string database)
    signal structureRequested(string sessionId, var path, string name)
    // New Table… (decision 216): `tables` is the path of the Tables group it goes in.
    signal newTableRequested(string sessionId, var tables)
    // New View… (database-objects.md §1): an editor on a new `kind` object in `group`.
    signal newObjectRequested(string sessionId, var group, string kind)

    // Objects without rows: activating them opens their editor.
    readonly property var rowlessKinds: ["function", "procedure", "trigger", "event", "sequence",
        "type", "extension", "role", "user"]
    // Objects with an editor (F4, Edit…): a table's structure, the object editor for the rest.
    readonly property var editableKinds: ["table", "view", "matview"].concat(rowlessKinds)
    // Drop… / Rename… of the object at `path`: `action` is "drop" or "rename".
    signal objectActionRequested(string sessionId, var path, string action)
    // Import CSV… into a table (specs/export-import.md §1).
    signal importRequested(string sessionId, var path)
    // Import CSV into a new table in `tables` (a Tables group's path).
    signal importNewRequested(string sessionId, var tables)
    // Find in Database… / Find in Table… (specs/find-in-database.md §1): `database` empty for the
    // session's; `options` {scope, includeViews, table}: the schema or SQLite database picked
    // (empty: all), views included, the one table's path (null: all).
    signal findRequested(string sessionId, string database, var options)

    // The session of the tree's current row (empty: none).
    property string currentSession

    // Find in Database's scope from the tree's current row: {sessionId, database}, or null.
    function currentScope(): var {
        const index = tree.currentIndex();
        const sessionId = index.valid ? ObjectTree.sessionOf(index) : "";
        if (sessionId === "")
            return null;
        const database = ObjectTree.pathOf(index).find(p => p.kind === "database")?.name ?? "";
        return {
            sessionId: sessionId,
            database: database || Sessions.currentDatabase(sessionId)
        };
    }

    // Opens a table / view, or toggles anything else.
    function activate(index: var) {
        if (!index.valid)
            return;
        const node = ObjectTree.nodeInfo(index);
        if (node.nodeType === "object" && ["table", "view", "matview"].includes(node.kind)) {
            root.objectOpened(node.sessionId, node.path, node.name, node.icon);
            return;
        }
        // Functions, procedures, triggers, events, sequences, types and extensions have no rows
        // to browse: they open in their editor.
        if (node.nodeType === "object" && root.rowlessKinds.includes(node.kind)) {
            root.structureRequested(node.sessionId, node.path, node.name);
            return;
        }
        const row = tree.rowAtIndex(index);
        if (row >= 0)
            tree.toggleExpanded(row);
    }

    // F4 in the tree: the selected table's structure, or another object's editor.
    function structureOfCurrent() {
        const index = tree.currentIndex();
        if (!index.valid)
            return;
        const node = ObjectTree.nodeInfo(index);
        if (node.nodeType === "object" && root.editableKinds.includes(node.kind))
            root.structureRequested(node.sessionId, node.path, node.name);
    }

    function refreshCurrent() {
        const index = tree.currentIndex();
        if (index.valid)
            ObjectTree.refresh(index);
    }

    // What Find in Database… / Find in Table… search from tree row `index`: {database, options}
    // (see findRequested), or null where neither is offered.
    function findTargetOf(index: var): var {
        const node = ObjectTree.nodeInfo(index);
        const options = {
            scope: "",
            includeViews: false,
            table: null
        };
        if (node.nodeType === "session")
            return {
                database: "",
                options: options
            };
        if (node.nodeType !== "object")
            return null;
        const path = node.path;
        const last = path[path.length - 1];
        if (last?.kind === "group") {
            if (!["tables", "views", "matviews"].includes(last.name))
                return null;
            options.includeViews = last.name === "views";
        } else if (["table", "view", "matview"].includes(last?.kind ?? "")) {
            options.table = path;
        } else if (!["database", "schema"].includes(last?.kind ?? "")) {
            return null;
        }
        // SQLite's databases are attached ones, searched on the one connection: scopes.
        const multiple = Sessions.info(node.sessionId).multipleDatabases === true;
        const database = path.find(p => p.kind === "database")?.name ?? "";
        const schema = path.find(p => p.kind === "schema")?.name ?? "";
        options.scope = schema !== "" ? schema : multiple ? "" : database;
        return {
            database: multiple ? database : "",
            options: options
        };
    }

    // The tree's Find in Database… / Find in Table… on row `index`.
    function findAt(index: var) {
        const target = findTargetOf(index);
        if (target)
            root.findRequested(ObjectTree.sessionOf(index), target.database, target.options);
    }

    function focusFilter() {
        filter.forceActiveFocus();
        filter.selectAll();
    }

    color: Theme.color.bgSurface

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        RowLayout {
            Layout.fillWidth: true
            Layout.margins: Theme.space.s
            spacing: Theme.space.xs

            TextField {
                id: filter

                Layout.fillWidth: true
                placeholderText: qsTr("Filter")
                Accessible.name: qsTr("Filter objects")
                onTextChanged: filterTimer.restart()
                Keys.onDownPressed: tree.forceActiveFocus()
                Keys.onEscapePressed: text = ""
            }

            ToolButton {
                icon.name: "database-plus"
                enabled: Sessions.available
                ToolTip.text: Commands.title("session.new")
                onClicked: Commands.trigger("session.new")
            }
        }

        Timer {
            id: filterTimer

            interval: 150
            onTriggered: tree.applyFilter(filter.text)
        }

        TreeView {
            id: tree

            objectName: "objectTree"
            // Expansion by the filter is not the user's: it neither loads nor is remembered.
            property bool filtering: false
            property bool restoring: false // expanding for ObjectTree, not for the user

            function currentIndex(): var {
                return selectionModel.currentIndex;
            }

            function applyFilter(text: string) {
                const wasFiltering = ObjectTree.filter.trim() !== "";
                ObjectTree.filter = text;
                const isFiltering = text.trim() !== "";
                filtering = true;
                if (isFiltering)
                    tree.expandRecursively();
                else if (wasFiltering)
                    tree.collapseRecursively();
                filtering = false;
                if (!isFiltering && wasFiltering)
                    ObjectTree.restoreExpansion();
            }

            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            model: ObjectTree.model
            selectionModel: ItemSelectionModel {}
            selectionBehavior: TableView.SelectRows
            selectionMode: TableView.SingleSelection
            // DoubleTapped turns off TreeView's own double-click toggle: rows decide (activate()).
            editTriggers: TableView.DoubleTapped
            keyNavigationEnabled: true
            pointerNavigationEnabled: true
            activeFocusOnTab: true
            boundsBehavior: Flickable.StopAtBounds
            columnWidthProvider: () => tree.width
            ScrollBar.vertical: ScrollBar {}
            Accessible.role: Accessible.Tree
            Accessible.name: qsTr("Objects")

            onWidthChanged: forceLayout()
            Component.onCompleted: ObjectTree.restoreExpansion() // folders, loaded sessions
            onExpanded: (row, depth) => {
                if (filtering)
                    return;
                const at = index(row, 0);
                ObjectTree.expand(at);
                // A database the user opens becomes the session's current one (query tabs).
                const node = restoring ? null : ObjectTree.nodeInfo(at);
                if (node && node.kind === "database" && node.path.length > 0)
                    Sessions.setCurrentDatabase(node.sessionId, node.path[node.path.length
                                                                          - 1].name);
            }
            onCollapsed: (row, recursively) => {
                if (!filtering)
                    ObjectTree.collapse(index(row, 0));
            }

            Keys.onPressed: event => {
                if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                    root.activate(tree.currentIndex());
                    event.accepted = true;
                } else if (event.key === Qt.Key_Menu) {
                    const item = tree.itemAtIndex(tree.currentIndex()) as ObjectTreeRow;
                    if (item)
                        contextMenu.show(item, Qt.point(Theme.space.xl, item.height));
                    event.accepted = true;
                }
            }

            Connections {
                target: tree.selectionModel

                // Choosing a row of an open session makes it the active one (status bar, prod frame).
                function onCurrentChanged(current: var, previous: var) {
                    root.currentSession = ObjectTree.sessionOf(current);
                    if (tree.restoring)
                        return; // the row current at quit, selected again
                    ObjectTree.setCurrent(current);
                    const sessionId = ObjectTree.sessionOf(current);
                    if (sessionId !== "" && Sessions.state(sessionId) !== "")
                        Sessions.activeSession = sessionId;
                }
            }

            Connections {
                target: ObjectTree

                function onExpandRequested(index: var) {
                    if (tree.filtering)
                        return;
                    tree.restoring = true; // not the user's choice of database
                    if (tree.rowAtIndex(index) < 0)
                        tree.expandToIndex(index); // shows it (expands its parents only)
                    const row = tree.rowAtIndex(index);
                    if (row >= 0)
                        tree.expand(row);
                    tree.restoring = false;
                }

                function onCurrentRequested(index: var) {
                    const row = tree.rowAtIndex(index);
                    if (row < 0 || tree.filtering)
                        return;
                    tree.restoring = true;
                    tree.selectionModel.setCurrentIndex(index, ItemSelectionModel.ClearAndSelect);
                    tree.restoring = false;
                    tree.positionViewAtRow(row, TableView.Contain);
                }

                function onCollapseRequested(index: var) {
                    const row = tree.rowAtIndex(index);
                    if (row >= 0)
                        tree.collapse(row);
                }
            }

            delegate: ObjectTreeRow {
                id: treeRow

                onActivated: root.activate(tree.index(treeRow.row, 0))
                onContextMenuRequested: position => {
                    tree.selectionModel.setCurrentIndex(tree.index(treeRow.row, 0),
                                                        ItemSelectionModel.ClearAndSelect);
                    contextMenu.show(treeRow, position);
                }
            }

            EmptyState {
                anchors.fill: parent
                visible: tree.rows === 0
                iconName: ObjectTree.filter === "" ? "database" : "search"
                title: ObjectTree.filter === "" ? qsTr("No sessions") : qsTr("Nothing matches")
                text: ObjectTree.filter === "" ? qsTr(
                                                     "Create a connection on the Welcome tab. Its databases will appear here.") :
                                                 qsTr("Only loaded objects are searched.")
                actionText: ObjectTree.filter === "" ? Commands.title("session.new") : ""
                actionEnabled: Sessions.available
                onActionTriggered: Commands.trigger("session.new")
            }
        }
    }

    Menu {
        id: contextMenu

        objectName: "objectTreeMenu"
        property ObjectTreeRow row
        property var index

        readonly property string sessionId: index ? ObjectTree.sessionOf(index) : ""
        readonly property bool isOpen: sessionId !== "" && Sessions.state(sessionId) !== ""
        readonly property bool onSession: row !== null && row.isSession
        readonly property bool onObject: row !== null && row.nodeType === "object"
        // Where New Table… puts the table: the Tables group itself, the one of a schema, or the
        // one holding a table; empty where tables can't go.
        readonly property var tablesPath: {
            if (!index || !onObject)
                return [];
            const path = ObjectTree.pathOf(index);
            const last = path[path.length - 1];
            if (last?.kind === "group" && last.name === "tables")
                return path;
            if (last?.kind === "schema")
                return path.concat([
                                       {
                                           kind: "group",
                                           name: "tables"
                                       }
                                   ]);
            if (last?.kind === "table")
                return path.slice(0, path.length - 1);
            return [];
        }

        // Where Import CSV into a new table puts it: a database's Tables group (engines without
        // schemas), a schema's or the Tables group itself; empty elsewhere.
        readonly property var importNewPath: {
            if (!index || !onObject || row?.kind === "table")
                return [];
            const path = ObjectTree.pathOf(index);
            const last = path[path.length - 1];
            if (last?.kind === "database" && Sessions.info(sessionId).schemas === false)
                return path.concat([
                                       {
                                           kind: "group",
                                           name: "tables"
                                       }
                                   ]);
            return tablesPath;
        }

        // Where New View… puts the view: the Views group itself, the one of a schema (or of a
        // database on engines without schemas), or the one holding a view; empty elsewhere.
        readonly property var viewsPath: {
            if (!index || !onObject)
                return [];
            const path = ObjectTree.pathOf(index);
            const last = path[path.length - 1];
            const views = {
                kind: "group",
                name: "views"
            };
            if (last?.kind === "group" && last.name === "views")
                return path;
            if (last?.kind === "schema" || (last?.kind === "database" && Sessions.info(sessionId).schemas
                                            === false))
                return path.concat([views]);
            if (last?.kind === "view")
                return path.slice(0, path.length - 1);
            return [];
        }
        // Kinds Rename… and Drop… are offered for (tables have their structure tab); extensions
        // are only dropped (PostgreSQL can't rename one).
        readonly property bool onRenamable: onObject && ["view", "matview", "function", "procedure",
                                                         "trigger", "event", "sequence", "type",
                                                         "role", "user"].includes(row?.kind ?? "")
        readonly property bool onDroppable: onRenamable || (onObject && row?.kind === "extension")
        // Where New Function… / New Procedure… put it: the group itself, or the one holding a
        // function / procedure (only engines that list them have the groups).
        function routinesPath(group: string, kind: string): var {
            if (!index || !onObject)
                return [];
            const path = ObjectTree.pathOf(index);
            const last = path[path.length - 1];
            if (last?.kind === "group" && last.name === group)
                return path;
            if (last?.kind === kind)
                return path.slice(0, path.length - 1);
            return [];
        }
        readonly property var functionsPath: routinesPath("functions", "function")
        readonly property var proceduresPath: routinesPath("procedures", "procedure")
        readonly property var eventsPath: routinesPath("events", "event")
        readonly property var sequencesPath: routinesPath("sequences", "sequence")
        readonly property var typesPath: routinesPath("types", "type")
        readonly property var extensionsPath: routinesPath("extensions", "extension")
        // The server's Roles group (PostgreSQL, MySQL 8, MariaDB) and Users group (MySQL,
        // MariaDB), at the top of the session.
        readonly property var rolesPath: routinesPath("roles", "role")
        readonly property var usersPath: routinesPath("users", "user")
        // Where New Trigger… puts it: a Triggers group (a table's, or on MySQL and SQLite the
        // database's), the one holding a trigger, or a table's.
        readonly property var triggersPath: {
            if (!index || !onObject)
                return [];
            const path = ObjectTree.pathOf(index);
            const last = path[path.length - 1];
            if (last?.kind === "table")
                return path.concat([
                                       {
                                           kind: "group",
                                           name: "triggers"
                                       }
                                   ]);
            return routinesPath("triggers", "trigger");
        }
        // Where New Materialized View… puts it: the group itself or the one holding a
        // materialized view (only PostgreSQL has the group).
        readonly property var matviewsPath: {
            if (!index || !onObject)
                return [];
            const path = ObjectTree.pathOf(index);
            const last = path[path.length - 1];
            if (last?.kind === "group" && last.name === "matviews")
                return path;
            if (last?.kind === "matview")
                return path.slice(0, path.length - 1);
            return [];
        }

        // The row's kind for feature plugins' entries: "session" or the node's kind.
        readonly property string pluginKind: onSession ? "session" : onObject ? (row?.kind ?? "") :
                                                                                ""
        // Feature plugins' entries offered on this row (specs/plugins.md §3.4), for its session's
        // driver (§3.5).
        readonly property var pluginActions: {
            if (pluginKind === "")
                return [];
            const driver = Sessions.info(contextMenu.sessionId).driverId ?? "";
            return Plugins.objectActions.filter(a => a.kinds.includes(pluginKind) && (
                                                         a.drivers.length === 0
                                                         || a.drivers.includes(driver)));
        }

        // What Find in Database… / Find in Table… searches from this row, or null.
        readonly property var findTarget: index ? root.findTargetOf(index) : null

        function show(item: ObjectTreeRow, position: point) {
            row = item;
            index = tree.index(item.row, 0);
            popup(item, position);
        }

        MenuItem {
            visible: contextMenu.onObject && ["table", "view", "matview"].includes(contextMenu.row
                                                                                   ?.kind ?? "")
            height: visible ? implicitHeight : 0
            text: qsTr("Open")
            onTriggered: root.activate(contextMenu.index)
        }
        MenuItem {
            objectName: "structureMenuItem"
            visible: contextMenu.onObject && root.editableKinds.includes(contextMenu.row?.kind
                                                                         ?? "")
            height: visible ? implicitHeight : 0
            text: ({
                       table: qsTr("Edit Structure…"),
                       matview: qsTr("Edit Materialized View…"),
                       function: qsTr("Edit Function…"),
                       procedure: qsTr("Edit Procedure…"),
                       trigger: qsTr("Edit Trigger…"),
                       event: qsTr("Edit Event…"),
                       sequence: qsTr("Edit Sequence…"),
                       type: qsTr("Edit Type…"),
                       extension: qsTr("Edit Extension…"),
                       role: qsTr("Edit Role…"),
                       user: qsTr("Edit User…")
                   })[contextMenu.row?.kind ?? ""] ?? qsTr("Edit View…")
            onTriggered: {
                const node = ObjectTree.nodeInfo(contextMenu.index);
                root.structureRequested(node.sessionId, node.path, node.name);
            }
        }
        MenuItem {
            objectName: "newTableMenuItem"
            visible: contextMenu.tablesPath.length > 0
            height: visible ? implicitHeight : 0
            enabled: contextMenu.isOpen
            text: qsTr("New Table…")
            onTriggered: root.newTableRequested(contextMenu.sessionId, contextMenu.tablesPath)
        }
        MenuItem {
            objectName: "newViewMenuItem"
            visible: contextMenu.viewsPath.length > 0
            height: visible ? implicitHeight : 0
            enabled: contextMenu.isOpen
            text: qsTr("New View…")
            onTriggered: root.newObjectRequested(contextMenu.sessionId, contextMenu.viewsPath,
                                                 "view")
        }
        MenuItem {
            objectName: "newMatviewMenuItem"
            visible: contextMenu.matviewsPath.length > 0
            height: visible ? implicitHeight : 0
            enabled: contextMenu.isOpen
            text: qsTr("New Materialized View…")
            onTriggered: root.newObjectRequested(contextMenu.sessionId, contextMenu.matviewsPath,
                                                 "matview")
        }
        MenuItem {
            objectName: "newFunctionMenuItem"
            visible: contextMenu.functionsPath.length > 0
            height: visible ? implicitHeight : 0
            enabled: contextMenu.isOpen
            text: qsTr("New Function…")
            onTriggered: root.newObjectRequested(contextMenu.sessionId, contextMenu.functionsPath,
                                                 "function")
        }
        MenuItem {
            objectName: "newProcedureMenuItem"
            visible: contextMenu.proceduresPath.length > 0
            height: visible ? implicitHeight : 0
            enabled: contextMenu.isOpen
            text: qsTr("New Procedure…")
            onTriggered: root.newObjectRequested(contextMenu.sessionId, contextMenu.proceduresPath,
                                                 "procedure")
        }
        MenuItem {
            objectName: "newTriggerMenuItem"
            visible: contextMenu.triggersPath.length > 0
            height: visible ? implicitHeight : 0
            enabled: contextMenu.isOpen
            text: qsTr("New Trigger…")
            onTriggered: root.newObjectRequested(contextMenu.sessionId, contextMenu.triggersPath,
                                                 "trigger")
        }
        MenuItem {
            objectName: "newEventMenuItem"
            visible: contextMenu.eventsPath.length > 0
            height: visible ? implicitHeight : 0
            enabled: contextMenu.isOpen
            text: qsTr("New Event…")
            onTriggered: root.newObjectRequested(contextMenu.sessionId, contextMenu.eventsPath,
                                                 "event")
        }
        MenuItem {
            objectName: "newSequenceMenuItem"
            visible: contextMenu.sequencesPath.length > 0
            height: visible ? implicitHeight : 0
            enabled: contextMenu.isOpen
            text: qsTr("New Sequence…")
            onTriggered: root.newObjectRequested(contextMenu.sessionId, contextMenu.sequencesPath,
                                                 "sequence")
        }
        MenuItem {
            objectName: "newTypeMenuItem"
            visible: contextMenu.typesPath.length > 0
            height: visible ? implicitHeight : 0
            enabled: contextMenu.isOpen
            text: qsTr("New Type…")
            onTriggered: root.newObjectRequested(contextMenu.sessionId, contextMenu.typesPath,
                                                 "type")
        }
        MenuItem {
            objectName: "newExtensionMenuItem"
            visible: contextMenu.extensionsPath.length > 0
            height: visible ? implicitHeight : 0
            enabled: contextMenu.isOpen
            text: qsTr("New Extension…")
            onTriggered: root.newObjectRequested(contextMenu.sessionId, contextMenu.extensionsPath,
                                                 "extension")
        }
        MenuItem {
            objectName: "newRoleMenuItem"
            visible: contextMenu.rolesPath.length > 0
            height: visible ? implicitHeight : 0
            enabled: contextMenu.isOpen
            text: qsTr("New Role…")
            onTriggered: root.newObjectRequested(contextMenu.sessionId, contextMenu.rolesPath,
                                                 "role")
        }
        MenuItem {
            objectName: "newUserMenuItem"
            visible: contextMenu.usersPath.length > 0
            height: visible ? implicitHeight : 0
            enabled: contextMenu.isOpen
            text: qsTr("New User…")
            onTriggered: root.newObjectRequested(contextMenu.sessionId, contextMenu.usersPath,
                                                 "user")
        }
        MenuItem {
            objectName: "setSequenceValueMenuItem"
            visible: contextMenu.onObject && contextMenu.row?.kind === "sequence"
            height: visible ? implicitHeight : 0
            enabled: contextMenu.isOpen
            text: qsTr("Set Value…")
            onTriggered: root.objectActionRequested(contextMenu.sessionId, ObjectTree.pathOf(
                                                        contextMenu.index), "restart")
        }
        MenuItem {
            objectName: "refreshMatviewMenuItem"
            visible: contextMenu.onObject && contextMenu.row?.kind === "matview"
            height: visible ? implicitHeight : 0
            enabled: contextMenu.isOpen
            text: qsTr("Refresh…")
            onTriggered: root.objectActionRequested(contextMenu.sessionId, ObjectTree.pathOf(
                                                        contextMenu.index), "refresh")
        }
        MenuItem {
            objectName: "renameObjectMenuItem"
            visible: contextMenu.onRenamable
            height: visible ? implicitHeight : 0
            enabled: contextMenu.isOpen
            text: qsTr("Rename…")
            onTriggered: root.objectActionRequested(contextMenu.sessionId, ObjectTree.pathOf(
                                                        contextMenu.index), "rename")
        }
        MenuItem {
            objectName: "dropObjectMenuItem"
            visible: contextMenu.onDroppable
            height: visible ? implicitHeight : 0
            enabled: contextMenu.isOpen
            text: qsTr("Drop…")
            onTriggered: root.objectActionRequested(contextMenu.sessionId, ObjectTree.pathOf(
                                                        contextMenu.index), "drop")
        }
        MenuItem {
            objectName: "importCsvMenuItem"
            visible: contextMenu.onObject && contextMenu.row?.kind === "table"
            height: visible ? implicitHeight : 0
            enabled: contextMenu.isOpen
            text: Commands.title("table.importCsv")
            onTriggered: root.importRequested(contextMenu.sessionId, ObjectTree.pathOf(
                                                  contextMenu.index))
        }
        MenuItem {
            objectName: "importCsvNewMenuItem"
            visible: contextMenu.importNewPath.length > 0
            height: visible ? implicitHeight : 0
            enabled: contextMenu.isOpen
            text: qsTr("Import CSV into New Table…")
            onTriggered: root.importNewRequested(contextMenu.sessionId, contextMenu.importNewPath)
        }
        MenuItem {
            objectName: "findMenuItem"
            visible: contextMenu.findTarget !== null
            height: visible ? implicitHeight : 0
            text: contextMenu.findTarget?.options.table ? qsTr("Find in Table…") : Commands.title(
                                                              "database.findText")
            onTriggered: root.findAt(contextMenu.index)
        }
        MenuItem {
            visible: contextMenu.onSession || contextMenu.onObject
            height: visible ? implicitHeight : 0
            text: qsTr("New Query")
            onTriggered: {
                const db = contextMenu.onObject ? ObjectTree.pathOf(contextMenu.index).find(p => p.kind
                                                                                                 === "database") :
                                                  undefined;
                root.queryRequested(contextMenu.sessionId, db?.name ?? "");
            }
        }
        MenuItem {
            visible: contextMenu.onSession
            height: visible ? implicitHeight : 0
            text: contextMenu.isOpen ? qsTr("Disconnect") : qsTr("Connect")
            onTriggered: {
                if (contextMenu.isOpen) {
                    Sessions.requestClose(contextMenu.sessionId);
                } else {
                    const row = tree.rowAtIndex(contextMenu.index);
                    if (row >= 0 && !tree.isExpanded(row))
                        tree.expand(row);
                    else
                        Sessions.open(contextMenu.sessionId);
                }
            }
        }
        MenuItem {
            visible: contextMenu.onSession || contextMenu.onObject
            height: visible ? implicitHeight : 0
            enabled: contextMenu.isOpen
            text: Commands.title("tree.refresh")
            onTriggered: ObjectTree.refresh(contextMenu.index)
        }
        MenuItem {
            visible: contextMenu.row !== null && !contextMenu.row.isMessage
            height: visible ? implicitHeight : 0
            text: qsTr("Copy Name")
            onTriggered: ObjectTree.copyText(contextMenu.row.name)
        }
        MenuItem {
            visible: contextMenu.row !== null && contextMenu.row.isMessage
            height: visible ? implicitHeight : 0
            text: qsTr("Copy Message")
            onTriggered: ObjectTree.copyText(contextMenu.row.name)
        }
        MenuSeparator {
            visible: contextMenu.pluginActions.length > 0
            height: visible ? implicitHeight : 0
        }
        Instantiator {
            model: contextMenu.pluginActions

            delegate: MenuItem {
                required property var modelData

                objectName: "pluginAction:" + modelData.id
                text: modelData.title
                onTriggered: Plugins.runObjectAction(modelData.id, contextMenu.sessionId,
                                                     contextMenu.onSession ? [] : ObjectTree.pathOf(
                                                                                 contextMenu.index))
            }
            // Before the last separator and Show System Objects.
            onObjectAdded: (index, object) => contextMenu.insertItem(contextMenu.count - 2,
                                                                     object as MenuItem)
            onObjectRemoved: (index, object) => contextMenu.removeItem(object as MenuItem)
        }
        MenuSeparator {}
        MenuItem {
            text: ObjectTree.showSystem ? qsTr("Hide System Objects") : Commands.title(
                                              "tree.toggleSystem")
            onTriggered: ObjectTree.showSystem = !ObjectTree.showSystem
        }
    }
}
