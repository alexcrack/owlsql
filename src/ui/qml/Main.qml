// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// Application shell: sidebar | workspace tabs / bottom panel, menu bar and status bar
// (docs/specs/design-system.md §8.1). All actions go through the command registry.
ApplicationWindow {
    id: window

    // Initial values come from the remembered UI state; changes are saved back (UiState batches
    // writes into owlsql.db).
    property bool sidebarVisible: UiState.value("layout.sidebarVisible", true)
    property bool bottomPanelVisible: UiState.value("layout.bottomPanelVisible",
                                                    false) // decision 068
    readonly property int tabCount: tabsModel.count
    property bool quitConfirmed: false // open transactions: the user agreed to roll them back
    property int currentTab: 0
    // Sessions that were connected when the app quit, not reconnected yet (decision 090).
    property var reconnectSessions: []
    // The current tab's content (object, query or structure tab; null for Welcome). Window
    // commands act on it through requestApply(), discardChanges(), previewChanges(), activeGrid,
    // changeCount (decision 220).
    readonly property var currentTabItem: tabRepeater.count >= 0 ? (tabRepeater.itemAt(
                                                                        currentTab) as Loader)
                                                                   ?.item ?? null : null
    readonly property var currentGrid: currentTabItem?.activeGrid ?? null

    width: UiState.value("window.width", 1280)
    height: UiState.value("window.height", 800)
    minimumWidth: 800
    minimumHeight: 500
    visible: true
    // tabCount: the tab at `currentTab` changes when tabs are added or closed without it moving.
    title: tabCount > 0 && tabsModel.get(currentTab)?.title ? qsTr("%1 — OwlSql").arg(tabsModel.get(
                                                                                          currentTab).title) :
                                                              "OwlSql"

    function handleCommand(id: string) {
        switch (id) {
        case "app.quit":
            Qt.quit();
            break;
        case "view.toggleSidebar":
            sidebarVisible = !sidebarVisible;
            break;
        case "view.toggleBottomPanel":
            bottomPanelVisible = !bottomPanelVisible;
            break;
        case "view.toggleTheme":
            Settings.setValue("theme.mode", Theme.dark ? "light" : "dark");
            break;
        case "view.themeSystem":
            Settings.setValue("theme.mode", "system");
            break;
        case "view.themeLight":
            Settings.setValue("theme.mode", "light");
            break;
        case "view.themeDark":
            Settings.setValue("theme.mode", "dark");
            break;
        case "view.zoomIn":
            Settings.setValue("ui.zoom", Math.min(Theme.zoom + 10, 200));
            break;
        case "view.zoomOut":
            Settings.setValue("ui.zoom", Math.max(Theme.zoom - 10, 50));
            break;
        case "view.zoomReset":
            Settings.setValue("ui.zoom", 100);
            break;
        case "workspace.showWelcome":
            showWelcome();
            break;
        case "session.new":
            showWelcome();
            welcomePage.startNew("");
            break;
        case "session.import":
            showWelcome();
            welcomePage.startImport();
            break;
        case "session.disconnect":
            Sessions.requestClose(Sessions.activeSession);
            break;
        case "tree.refresh":
            sidebar.refreshCurrent();
            break;
        case "tree.filter":
            sidebarVisible = true;
            sidebar.focusFilter();
            break;
        case "object.structure":
            openCurrentStructure();
            break;
        case "tree.toggleSystem":
            ObjectTree.showSystem = !ObjectTree.showSystem;
            break;
        case "workspace.closeTab":
            closeTab(currentTab);
            break;
        case "workspace.nextTab":
            if (tabCount > 0)
                currentTab = (currentTab + 1) % tabCount;
            break;
        case "workspace.previousTab":
            if (tabCount > 0)
                currentTab = (currentTab - 1 + tabCount) % tabCount;
            break;
        case "help.plugins":
            pluginsDialog.open();
            break;
        case "help.about":
            aboutDialog.open();
            break;
        case "app.settings":
            settingsDialog.show("");
            break;
        case "app.openSettingsFile":
            Qt.openUrlExternally(Settings.fileUrl());
            break;
        case "app.openKeybindingsFile":
            Qt.openUrlExternally(Keybindings.fileUrl());
            break;
        case "query.new":
            newQuery(Sessions.activeSession);
            break;
        case "database.findText":
        {
            const scope = findScope();
            if (scope)
                openFind(scope.sessionId, scope.database, null);
            break;
        }
        case "query.runStatement":
            currentQueryTab()?.run("current");
            break;
        case "query.runAll":
            currentQueryTab()?.run("all");
            break;
        case "query.runSelection":
            currentQueryTab()?.run("selection");
            break;
        case "query.cancel":
            currentQueryTab()?.cancel();
            break;
        case "editor.complete":
            currentQueryTab()?.complete();
            break;
        case "palette.open":
            palette.driverId = currentQueryTab()?.session.driverId ?? "";
            palette.show(window, "");
            break;
        case "snippet.insert":
            palette.driverId = currentQueryTab()?.session.driverId ?? "";
            palette.show(window, "!");
            break;
        case "snippet.save":
        {
            const tab = currentQueryTab();
            snippetsDialog.saveNew(tab ? tab.snippetSource() : "", tab?.session.driverId ?? "");
            break;
        }
        case "snippet.manage":
            snippetsDialog.manage();
            break;
        case "changes.apply":
            if (tabsModel.get(currentTab)?.kind === "structure")
                applyStructure(currentTabItem, tabsModel.get(currentTab).sessionId, tabsModel.get(
                                   currentTab).path);
            else
                currentTabItem?.requestApply();
            break;
        case "changes.discard":
            currentTabItem?.discardChanges();
            break;
        case "changes.preview":
            currentTabItem?.previewChanges();
            break;
        case "grid.insertRow":
            currentGrid?.insertRow();
            break;
        case "grid.duplicateRows":
            currentGrid?.duplicateSelection();
            break;
        case "grid.deleteRows":
            currentGrid?.deleteSelection();
            break;
        case "grid.setNull":
            currentGrid?.setNullSelection();
            break;
        case "grid.export":
            currentTabItem?.exportData?.();
            break;
        case "table.importCsv":
            if (currentTabItem?.isTable)
                csvImportDialog.open(currentTabItem.sessionId, currentTabItem.path);
            break;
        case "transaction.commit":
            currentQueryTab()?.requestCommit();
            break;
        case "transaction.rollback":
            currentQueryTab()?.rollback();
            break;
        case "transaction.toggleAutocommit":
        {
            const tab = currentQueryTab();
            tab?.setAutocommit(!tab.autocommit);
        }
        break;
        }
    }

    function currentQueryTab(): var {
        const tab = tabsModel.get(currentTab);
        if (!tab || tab.kind !== "query")
            return null;
        const loader = tabRepeater.itemAt(currentTab) as Loader;
        return loader ? loader.item : null;
    }

    // A query tab on a session (decisions 043, 087): its buffer is created now and autosaved.
    // A snippet (decision 224): into the current query tab, else a new one on the active session.
    function insertSnippet(body: string) {
        const tab = currentQueryTab();
        if (tab)
            tab.insertSnippet(body);
        else
            newQueryWith(Sessions.activeSession, body);
    }

    function newQuery(sessionId: string) {
        newQueryWith(sessionId, "");
    }

    // A query tab that starts with `text` (e.g. a statement from the Log), on the session's
    // current database (the one last expanded in the tree).
    function newQueryWith(sessionId: string, text: string) {
        newQueryOn(sessionId, text, Sessions.currentDatabase(sessionId));
    }

    // … running in `database` (empty: the session's).
    function newQueryOn(sessionId: string, text: string, database: string) {
        if (sessionId === "" || Sessions.info(sessionId).id === undefined) {
            showWelcome();
            return;
        }
        const title = Buffers.nextTitle(qsTr("Query"));
        const bufferId = Buffers.create(sessionId, title);
        if (bufferId === "")
            return;
        if (text !== "" || database !== "")
            Buffers.save(bufferId, {
                             content: text,
                             database: database
                         });
        tabsModel.append({
                             kind: "query",
                             title: title,
                             icon: "terminal-2",
                             sessionId: sessionId,
                             path: "",
                             bufferId: bufferId
                         });
        currentTab = tabsModel.count - 1;
        saveTabs();
        Qt.callLater(() => currentQueryTab()?.focusEditor());
    }

    // Find in Database's scope (specs/find-in-database.md §1): the session and database of the
    // current tab, else of the tree's current row; null with neither.
    function findScope(): var {
        const tab = tabsModel.get(currentTab);
        if (tab && tab.sessionId !== "") {
            let database = "";
            if (tab.kind === "query")
                database = currentTabItem?.database ?? "";
            else if (tab.kind === "find")
                database = tab.path;
            else if (tab.path !== "")
                database = JSON.parse(tab.path).find(p => p.kind === "database")?.name ?? "";
            return {
                sessionId: tab.sessionId,
                database: database || Sessions.currentDatabase(tab.sessionId)
            };
        }
        return sidebar.currentScope();
    }

    // A Find tab (decision 242) on `database` (empty: the session's), with a connection of its
    // own under a new id; several can be open. `options`: the tree's scope (Sidebar.findRequested).
    property int findTabs: 0

    // A Find tab's connection id, new each time it opens (restored ones too).
    function newFindId(): string {
        findTabs += 1;
        return "find:" + Date.now() + ":" + findTabs;
    }

    function openFind(sessionId: string, database: string, options: var) {
        if (sessionId === "" || Sessions.info(sessionId).id === undefined)
            return;
        tabsModel.append({
                             kind: "find",
                             title: qsTr("Find"),
                             icon: "search",
                             sessionId: sessionId,
                             path: database,
                             bufferId: newFindId()
                         });
        currentTab = tabsModel.count - 1;
        Qt.callLater(() => {
            if (options)
                currentTabItem?.applyOptions(options);
            currentTabItem?.focusText();
        });
    }

    function showWelcome() {
        for (let i = 0; i < tabsModel.count; ++i) {
            if (tabsModel.get(i).kind === "welcome") {
                currentTab = i;
                return;
            }
        }
        tabsModel.insert(0, {
                             kind: "welcome",
                             title: qsTr("Welcome"),
                             icon: "home",
                             sessionId: "",
                             path: "",
                             bufferId: ""
                         });
        currentTab = 0;
        saveTabs();
    }

    // A table or view from the object tree; an already open one is brought to the front.
    // `filter` (a followed foreign key) goes into its WHERE box.
    function openObject(sessionId: string, path: var, title: string, icon: string, filter: string) {
        const key = JSON.stringify(path);
        const filtered = i => {
            const tab = tabRepeater.itemAt(i)?.item ?? null;
            if (filter && tab)
                tab.applyFilter(filter);
        };
        for (let i = 0; i < tabsModel.count; ++i) {
            const tab = tabsModel.get(i);
            if (tab.kind === "object" && tab.sessionId === sessionId && tab.path === key) {
                currentTab = i;
                filtered(i);
                return;
            }
        }
        tabsModel.append({
                             kind: "object",
                             title: title,
                             icon: icon,
                             sessionId: sessionId,
                             path: key,
                             bufferId: ""
                         });
        currentTab = tabsModel.count - 1;
        filtered(currentTab);
        saveTabs();
    }

    // A table's structure in its own tab (decision 212); an open one is brought to the front.
    // Views, materialized views, functions, procedures, triggers and events open in their object
    // editor instead (database-objects.md §1).
    function openStructure(sessionId: string, path: var, name: string) {
        if (isEditorKind(path[path.length - 1]?.kind ?? "")) {
            openObjectEditor(sessionId, path, name);
            return;
        }
        const key = JSON.stringify(path);
        for (let i = 0; i < tabsModel.count; ++i) {
            const tab = tabsModel.get(i);
            if (tab.kind === "structure" && tab.sessionId === sessionId && tab.path === key) {
                currentTab = i;
                return;
            }
        }
        tabsModel.append({
                             kind: "structure",
                             title: qsTr("%1 · Structure").arg(name),
                             icon: "list-details",
                             sessionId: sessionId,
                             path: key,
                             bufferId: ""
                         });
        currentTab = tabsModel.count - 1;
        saveTabs();
    }

    // New Table… (decision 216): a structure tab on a table without a name; `oid` tells apart
    // several new tables in the same place until they are created.
    property int newTables: 0

    function newTable(sessionId: string, tables: var) {
        newTables += 1;
        const path = tables.concat([
                                       {
                                           kind: "table",
                                           name: "",
                                           oid: "new-" + newTables
                                       }
                                   ]);
        tabsModel.append({
                             kind: "structure",
                             title: qsTr("New Table"),
                             icon: "list-details",
                             sessionId: sessionId,
                             path: JSON.stringify(path),
                             bufferId: ""
                         });
        currentTab = tabsModel.count - 1;
    }

    function isNewTable(tab: var): bool {
        if (tab.kind !== "structure" && tab.kind !== "object-editor")
            return false;
        const path = JSON.parse(tab.path);
        return path.length > 0 && path[path.length - 1].name === "";
    }

    // Kinds that open in an object editor tab: what their tabs are called, their icon (the
    // tree's).
    readonly property var editorKinds: ({
                                            view: {
                                                title: qsTr("%1 · View"),
                                                newTitle: qsTr("New View"),
                                                icon: "eye"
                                            },
                                            matview: {
                                                title: qsTr("%1 · Materialized View"),
                                                newTitle: qsTr("New Materialized View"),
                                                icon: "table-shortcut"
                                            },
                                            function: {
                                            title: qsTr("%1 · Function"),
                                            newTitle: qsTr("New Function"),
                                            icon: "math-function"
                                        },
                                        procedure: {
                                            title: qsTr("%1 · Procedure"),
                                            newTitle: qsTr("New Procedure"),
                                            icon: "terminal-2"
                                        },
                                        trigger: {
                                            title: qsTr("%1 · Trigger"),
                                            newTitle: qsTr("New Trigger"),
                                            icon: "bolt"
                                        },
                                        event: {
                                            title: qsTr("%1 · Event"),
                                            newTitle: qsTr("New Event"),
                                            icon: "calendar-event"
                                        },
                                        sequence: {
                                            title: qsTr("%1 · Sequence"),
                                            newTitle: qsTr("New Sequence"),
                                            icon: "list-numbers"
                                        },
                                        type: {
                                            title: qsTr("%1 · Type"),
                                            newTitle: qsTr("New Type"),
                                            icon: "box"
                                        },
                                        extension: {
                                            title: qsTr("%1 · Extension"),
                                            newTitle: qsTr("New Extension"),
                                            icon: "puzzle"
                                        },
                                        role: {
                                            title: qsTr("%1 · Role"),
                                            newTitle: qsTr("New Role"),
                                            icon: "user"
                                        },
                                        user: {
                                            title: qsTr("%1 · User"),
                                            newTitle: qsTr("New User"),
                                            icon: "user"
                                        }
})

    function isEditorKind(kind: string): bool {
        return editorKinds.hasOwnProperty(kind);
    }

    // An object editor tab's title: "name · View" (a function's argument types are added once
    // its editor has read it).
    function objectEditorTitle(kind: string, name: string): string {
        return (editorKinds[kind] ?? editorKinds.view).title.arg(name);
    }

    function objectEditorIcon(kind: string): string {
        return (editorKinds[kind] ?? editorKinds.view).icon;
    }

    // A view's (later: any object's) editor tab (specs/database-objects.md §2); an open one is
    // brought to the front.
    function openObjectEditor(sessionId: string, path: var, name: string) {
        const key = JSON.stringify(path);
        for (let i = 0; i < tabsModel.count; ++i) {
            const tab = tabsModel.get(i);
            if (tab.kind === "object-editor" && tab.sessionId === sessionId && tab.path === key) {
                currentTab = i;
                return;
            }
        }
        const kind = path[path.length - 1]?.kind ?? "view";
        tabsModel.append({
                             kind: "object-editor",
                             title: objectEditorTitle(kind, name),
                             icon: objectEditorIcon(kind),
                             sessionId: sessionId,
                             path: key,
                             bufferId: ""
                         });
        currentTab = tabsModel.count - 1;
        saveTabs();
    }

    // New View… (decision 216's pattern): an editor on an object without a name in `group`'s
    // schema / database.
    property int newObjects: 0

    function newObject(sessionId: string, group: var, kind: string) {
        newObjects += 1;
        const path = group.concat([
                                      {
                                          kind: kind,
                                          name: "",
                                          oid: "new-" + newObjects
                                      }
                                  ]);
        tabsModel.append({
                             kind: "object-editor",
                             title: (editorKinds[kind] ?? editorKinds.view).newTitle,
                             icon: objectEditorIcon(kind),
                             sessionId: sessionId,
                             path: JSON.stringify(path),
                             bufferId: ""
                         });
        currentTab = tabsModel.count - 1;
    }

    // An object renamed, created or changed (`oldPath` the JSON of where it was): tabs on it
    // follow a new name; its data tab reads the rows again.
    function objectMoved(sessionId: string, oldPath: string, path: var) {
        const key = JSON.stringify(path);
        const last = path[path.length - 1] ?? {};
        for (let i = 0; i < tabsModel.count; ++i) {
            const tab = tabsModel.get(i);
            if (tab.sessionId !== sessionId || tab.path !== oldPath)
                continue;
            if (tab.kind === "object-editor") {
                tabsModel.setProperty(i, "title", objectEditorTitle(last.kind, last.name));
                tabsModel.setProperty(i, "path", key);
            } else if (tab.kind === "structure") {
                tabsModel.setProperty(i, "title", qsTr("%1 · Structure").arg(last.name));
                tabsModel.setProperty(i, "path", key);
            } else if (tab.kind === "object") {
                if (key !== oldPath) {
                    tabsModel.setProperty(i, "title", last.name);
                    tabsModel.setProperty(i, "path", key);
                } else {
                    const loader = tabRepeater.itemAt(i) as Loader;
                    loader?.item?.reloadData();
                }
            }
        }
        saveTabs();
    }

    // A row of an editor's Dependencies tab: views, routines and triggers open their editor,
    // tables their data.
    function openDependency(sessionId: string, path: var) {
        const last = path[path.length - 1] ?? {};
        if (isEditorKind(last.kind ?? ""))
            openObjectEditor(sessionId, path, last.name);
        else
            openObject(sessionId, path, last.name, "table", "");
    }

    // An object dropped: its tabs close (what they show is gone).
    function objectDropped(sessionId: string, path: string) {
        for (let i = tabsModel.count - 1; i >= 0; --i) {
            const tab = tabsModel.get(i);
            if (tab.sessionId === sessionId && tab.path === path && ["object", "structure",
                                                                     "object-editor"].includes(
                        tab.kind))
                tabsModel.remove(i);
        }
        currentTab = Math.min(currentTab, tabsModel.count - 1);
        saveTabs();
    }

    // A structure tab's Apply (decision 212): not while the table's data tab has staged row
    // edits — they were made against the columns as they are.
    function applyStructure(structureTab: var, sessionId: string, path: string) {
        for (let i = 0; i < tabsModel.count; ++i) {
            const tab = tabsModel.get(i);
            if (tab.kind !== "object" || tab.sessionId !== sessionId || tab.path !== path)
                continue;
            const loader = tabRepeater.itemAt(i) as Loader;
            const staged = loader?.item?.changeCount ?? 0;
            if (staged > 0) {
                structureBlockedDialog.index = i;
                structureBlockedDialog.text = qsTr(
                            "“%1” has %n staged row edit(s). Apply or discard them in its data tab before changing the structure.",
                            "", staged).arg(tab.title);
                structureBlockedDialog.open();
                return;
            }
        }
        structureTab.confirmApply();
    }

    // F4: the structure of the current object tab, else of the table selected in the tree.
    function openCurrentStructure() {
        const tab = tabsModel.get(currentTab);
        if (tab?.kind === "object") {
            const path = JSON.parse(tab.path);
            openStructure(tab.sessionId, path, path.length > 0 ? path[path.length - 1].name :
                                                                 tab.title);

        } else {
            sidebar.structureOfCurrent();
        }
    }

    // Before quitting: unsaved query text, each tab's view, the sessions to reconnect and the
    // bottom panel's tab (decision 228).
    function saveWorkspace() {
        for (let i = 0; i < tabsModel.count; ++i) {
            const item = (tabRepeater.itemAt(i) as Loader)?.item ?? null;
            if (typeof item?.flush === "function")
                item.flush();
        }
        saveTabs();
        UiState.setValue("workspace.openSessions", Sessions.openSessions.filter(id => Sessions.state(
                                                                                          id) === "connected"));
        UiState.setValue("layout.bottomPanelTab", bottomPanel.currentIndex);
    }

    // The current tab's session reconnects if it was connected at quit, once; never a
    // production one (decision 090).
    function reconnectCurrent() {
        const id = currentTab >= 0 && currentTab < tabsModel.count ? tabsModel.get(
                                                                         currentTab).sessionId : "";
        if (id === "" || !reconnectSessions.includes(id))
            return;
        reconnectSessions = reconnectSessions.filter(s => s !== id);
        if (Sessions.info(id).level !== "prod" && Sessions.state(id) === "")
            Sessions.open(id);
    }

    // Sessions connected at quit whose row was expanded in the object tree reconnect while the
    // sidebar is shown, so the tree comes back as it was; never a production one.
    function reconnectTree() {
        if (!sidebarVisible)
            return;
        const ids = reconnectSessions.filter(id => ObjectTree.isSessionRemembered(id));
        if (ids.length === 0)
            return;
        reconnectSessions = reconnectSessions.filter(id => !ids.includes(id));
        for (const id of ids) {
            if (Sessions.info(id).level !== "prod" && Sessions.state(id) === "")
                Sessions.open(id);
        }
    }

    // Tabs are remembered (decision 179): the Welcome tab by kind, object tabs with their
    // session and path, Find tabs with their database and form, feature plugins' tabs with their
    // kind and state (decision 280). They reopen disconnected.
    function saveTabs() {
        const tabs = [];
        let current = currentTab;
        for (let i = 0; i < tabsModel.count; ++i) {
            const tab = tabsModel.get(i);
            if (isNewTable(tab)) { // nothing to reopen
                if (i < currentTab)
                    current -= 1;
                else if (i === currentTab)
                    current = 0;
                continue;
            }
            if (tab.kind === "welcome") {
                tabs.push("welcome");
                continue;
            }
            const item = (tabRepeater.itemAt(i) as Loader)?.item ?? null;
            tabs.push({
                          kind: tab.kind,
                          title: tab.title,
                          icon: tab.icon,
                          sessionId: tab.sessionId,
                          path: tab.path,
                          bufferId: tab.bufferId,
                          viewState: typeof item?.viewState === "function" ? item.viewState() :
                                                                             JSON.parse(
                                                                                 tab.viewState
                                                                                 || "{}")
                      });
        }
        UiState.setValue("workspace.tabs", tabs);
        UiState.setValue("workspace.currentTab", current);
    }

    // A query tab with text asks first: closing it discards the buffer.
    function closeTab(index: int, confirmed = false) {
        if (index < 0 || index >= tabsModel.count)
            return;
        const tab = tabsModel.get(index);
        if (tab.kind === "query") {
            const loader = tabRepeater.itemAt(index) as Loader;
            const queryTab = loader ? loader.item : null;
            queryTab?.save();
            // An open transaction: commit or roll it back first (closing would roll it back).
            if (!confirmed && (queryTab?.txState ?? "idle") !== "idle") {
                closeTxDialog.index = index;
                closeTxDialog.queryTab = queryTab;
                closeTxDialog.text = queryTab.txState === "failed" ? qsTr(
                                                                         "“%1” has a failed transaction. Roll it back and close the tab?").arg(
                                                                         tab.title) : qsTr(
                                                                         "“%1” has an open transaction (%n statement(s)). Commit or roll it back before closing; the tab's SQL is discarded.",
                                                                         "", queryTab.txStatements).arg(
                                                                         tab.title);
                closeTxDialog.open();
                return;
            }
            const staged = queryTab?.changeCount ?? 0;
            if (!confirmed && ((Buffers.load(tab.bufferId).content ?? "").trim() !== "" || staged
                               > 0)) {
                closeQueryDialog.index = index;
                closeQueryDialog.text = staged > 0 ? qsTr(
                                                         "Close “%1”? Its SQL and %n staged change(s) are discarded.",
                                                         "", staged).arg(tab.title) : qsTr(
                                                         "Close “%1”? Its SQL is discarded.").arg(
                                                         tab.title);
                closeQueryDialog.open();
                return;
            }
            queryTab?.release(); // closes its connection
            Buffers.remove(tab.bufferId);
        } else if (tab.kind === "find") {
            ((tabRepeater.itemAt(index) as Loader)?.item ?? null)?.release(); // its connection
        } else if (tab.kind === "plugin") {
            ((tabRepeater.itemAt(index) as Loader)?.item ?? null)?.release(); // its model
        } else if (["object", "structure", "object-editor"].includes(tab.kind) && !confirmed) {
            const loader = tabRepeater.itemAt(index) as Loader;
            const changes = loader?.item?.changeCount ?? 0;
            if (changes > 0) {
                closeQueryDialog.index = index;
                closeQueryDialog.text = qsTr("Close “%1”? Its %n staged change(s) are discarded.",
                                             "", changes).arg(tab.title);
                closeQueryDialog.open();
                return;
            }
        }
        tabsModel.remove(index);
        currentTab = Math.min(currentTab, tabsModel.count - 1);
        saveTabs();
    }

    onCurrentTabChanged: {
        UiState.setValue("workspace.currentTab", currentTab);
        reconnectCurrent();
    }
    onSidebarVisibleChanged: {
        UiState.setValue("layout.sidebarVisible", sidebarVisible);
        reconnectTree();
    }
    onBottomPanelVisibleChanged: UiState.setValue("layout.bottomPanelVisible", bottomPanelVisible)
    onWidthChanged: if (visibility === Window.Windowed)
                        UiState.setValue("window.width", width)
    onHeightChanged: if (visibility === Window.Windowed)
                         UiState.setValue("window.height", height)
    onVisibilityChanged: () => {
        if (window.visibility === Window.Maximized || window.visibility === Window.Windowed)
            UiState.setValue("window.maximized", window.visibility === Window.Maximized);
    }

    Component.onCompleted: {
        const tabs = UiState.value("workspace.tabs", ["welcome"]);
        if (!tabs.includes("welcome"))
            tabsModel.clear();
        for (const tab of tabs) {
            // A plugin's tab comes back even without its plugin (a placeholder keeps its state).
            if (typeof tab === "object" && tab.kind === "plugin" && tab.path) {
                tabsModel.append({
                                     kind: "plugin",
                                     title: tab.title ?? "",
                                     icon: tab.icon || "puzzle",
                                     sessionId: "",
                                     path: tab.path,
                                     bufferId: "",
                                     viewState: JSON.stringify(tab.viewState ?? {})
                                 });
                continue;
            }
            if (typeof tab !== "object" || !tab.sessionId || Sessions.info(tab.sessionId).id
                    === undefined)
                continue;
            if (["object", "structure", "object-editor"].includes(tab.kind))
                tabsModel.append({
                                     kind: tab.kind,
                                     title: tab.title ?? "",
                                     icon: tab.icon ?? (tab.kind === "object" ? "table" : tab.kind
                                                                                === "object-editor"
                                                                                ? "eye" : "list-details"),
                                     sessionId: tab.sessionId,
                                     path: tab.path ?? "[]",
                                     bufferId: "",
                                     viewState: JSON.stringify(tab.viewState ?? {})
                                 });
            else if (tab.kind === "find")
                tabsModel.append({
                                     kind: "find",
                                     title: tab.title ?? qsTr("Find"),
                                     icon: "search",
                                     sessionId: tab.sessionId,
                                     path: tab.path ?? "",
                                     bufferId: window.newFindId(),
                                     viewState: JSON.stringify(tab.viewState ?? {})
                                 });
            else if (tab.kind === "query" && tab.bufferId && Buffers.load(tab.bufferId).id
                     !== undefined)
                tabsModel.append({
                                     kind: "query",
                                     title: tab.title ?? "",
                                     icon: tab.icon ?? "terminal-2",
                                     sessionId: tab.sessionId,
                                     path: "",
                                     bufferId: tab.bufferId,
                                     viewState: JSON.stringify(tab.viewState ?? {})
                                 });
        }
        // Sessions open at quit reconnect when one of their tabs is shown (decision 090).
        window.reconnectSessions = UiState.value("workspace.openSessions", []);
        bottomPanel.currentIndex = UiState.value("layout.bottomPanelTab", 0);
        currentTab = Math.max(0, Math.min(UiState.value("workspace.currentTab", 0), tabsModel.count
                                          - 1));
        if (UiState.value("window.maximized", false))
            showMaximized();
        Qt.callLater(window.reconnectCurrent);
        Qt.callLater(window.reconnectTree);
    }

    Connections {
        target: Commands

        function onTriggered(id: string) {
            window.handleCommand(id);
        }
    }

    // Feature plugins' commands (specs/plugins.md §3.2): window actions for their shortcuts and
    // the command palette; Plugins runs them.
    Repeater {
        model: Plugins.commands

        delegate: Item {
            id: pluginCommand

            required property string modelData

            CommandAction {
                command: pluginCommand.modelData
            }
        }
    }

    Binding {
        target: Plugins
        property: "currentTab"
        value: window.currentTabItem
    }

    Connections {
        target: Plugins

        function onMessageRequested(title: string, text: string) {
            pluginMessage.title = title;
            pluginMessage.text = text;
            pluginMessage.open();
        }

        // A plugin opened one of its workspace tabs.
        function onWorkspaceTabOpened(uid: string, kind: string, state: string, key: string, title: string, icon:
                                      string) {
            tabsModel.append({
                                 kind: "plugin",
                                 title: title,
                                 icon: icon || "puzzle",
                                 sessionId: "",
                                 path: kind,
                                 bufferId: uid,
                                 viewState: JSON.stringify({
                                                               state: state,
                                                               key: key
                                                           })
                             });
            window.currentTab = tabsModel.count - 1;
            window.saveTabs();
        }

        // A plugin asked again for a tab it has open (the same key): show it.
        function onWorkspaceTabShown(uid: string) {
            for (let i = 0; i < tabsModel.count; ++i) {
                const item = (tabRepeater.itemAt(i) as Loader)?.item ?? null;
                if ((item as PluginTab)?.content?.uid === uid) {
                    window.currentTab = i;
                    return;
                }
            }
        }

        // A plugin's query tab (openQueryTab()): its text, not run.
        function onQueryTabRequested(sessionId: string, database: string, sql: string) {
            window.newQueryOn(sessionId, sql, database);
        }

        // A statement on a plugin's own connection that the guard asks about (a query tab's own
        // are asked in the tab).
        function onGuardRequested(requestId: int, tabId: string, sessionId: string, review: var) {
            if (tabId !== "")
                return;
            if (pluginGuard.requestId >= 0) {
                Plugins.answerGuard(requestId, false); // one question at a time
                return;
            }
            pluginGuard.requestId = requestId;
            pluginGuard.ask(review, Sessions.info(sessionId).name ?? "");
        }
    }

    RunGuardDialog {
        id: pluginGuard

        property int requestId: -1

        objectName: "pluginGuardDialog"
        anchors.centerIn: parent
        onConfirmed: {
            Plugins.answerGuard(requestId, true);
            requestId = -1;
        }
        onRejected: {
            Plugins.answerGuard(requestId, false);
            requestId = -1;
        }
    }

    Dialog {
        id: pluginMessage

        property string text

        objectName: "pluginMessage"
        modal: true
        width: 400
        anchors.centerIn: parent
        standardButtons: Dialog.Ok

        Label {
            anchors.left: parent.left
            anchors.right: parent.right
            text: pluginMessage.text
            wrapMode: Text.Wrap
        }
    }

    ListModel {
        id: tabsModel

        ListElement {
            kind: "welcome"
            title: qsTr("Welcome")
            icon: "home"
            sessionId: ""
            path: ""
            bufferId: ""
            viewState: "" // JSON: the tab's view (scroll, split, filter), restored with it
        }
    }

    // Window-level actions own the shortcuts; menu items reuse them.
    CommandAction {
        id: quitAction

        command: "app.quit"
    }
    CommandAction {
        id: toggleSidebarAction

        command: "view.toggleSidebar"
        checkable: true
        checked: window.sidebarVisible
    }
    CommandAction {
        id: toggleBottomPanelAction

        command: "view.toggleBottomPanel"
        checkable: true
        checked: window.bottomPanelVisible
    }
    CommandAction {
        id: refreshTreeAction

        command: "tree.refresh"
    }
    CommandAction {
        id: filterTreeAction

        command: "tree.filter"
    }
    CommandAction {
        id: showSystemAction

        command: "tree.toggleSystem"
        checkable: true
        checked: ObjectTree.showSystem
    }
    CommandAction {
        id: toggleThemeAction

        command: "view.toggleTheme"
    }
    CommandAction {
        id: themeSystemAction

        command: "view.themeSystem"
        checkable: true
        checked: Theme.mode === Theme.System
    }
    CommandAction {
        id: themeLightAction

        command: "view.themeLight"
        checkable: true
        checked: Theme.mode === Theme.Light
    }
    CommandAction {
        id: themeDarkAction

        command: "view.themeDark"
        checkable: true
        checked: Theme.mode === Theme.Dark
    }
    CommandAction {
        id: zoomInAction

        command: "view.zoomIn"
        enabled: Theme.zoom < 200
    }
    CommandAction {
        id: zoomOutAction

        command: "view.zoomOut"
        enabled: Theme.zoom > 50
    }
    CommandAction {
        id: zoomResetAction

        command: "view.zoomReset"
        enabled: Theme.zoom !== 100
    }
    // Ctrl++ (Shift on most layouts, or the keypad) zooms in too.
    Shortcut {
        sequences: ["Ctrl++"]
        onActivated: window.handleCommand("view.zoomIn")
    }
    CommandAction {
        id: showWelcomeAction

        command: "workspace.showWelcome"
    }
    CommandAction {
        id: newSessionAction

        command: "session.new"
        enabled: Sessions.available
    }
    CommandAction {
        id: importSessionsAction

        command: "session.import"
        enabled: Sessions.available
    }
    CommandAction {
        id: disconnectAction

        command: "session.disconnect"
        enabled: Sessions.activeSession !== ""
    }
    CommandAction {
        id: closeTabAction

        command: "workspace.closeTab"
        enabled: window.tabCount > 0
    }
    CommandAction {
        id: nextTabAction

        command: "workspace.nextTab"
    }
    CommandAction {
        id: previousTabAction

        command: "workspace.previousTab"
    }
    CommandAction {
        id: pluginsAction

        command: "help.plugins"
    }
    CommandAction {
        id: aboutAction

        command: "help.about"
    }
    CommandAction {
        id: newQueryAction

        command: "query.new"
        enabled: Sessions.activeSession !== ""
    }
    CommandAction {
        id: runStatementAction

        command: "query.runStatement"
        enabled: tabsModel.get(window.currentTab)?.kind === "query"
    }
    CommandAction {
        id: completeAction

        command: "editor.complete"
        enabled: tabsModel.get(window.currentTab)?.kind === "query"
    }
    CommandAction {
        id: runAllAction

        command: "query.runAll"
        enabled: tabsModel.get(window.currentTab)?.kind === "query"
    }
    CommandAction {
        id: runSelectionAction

        command: "query.runSelection"
        enabled: tabsModel.get(window.currentTab)?.kind === "query"
    }
    CommandAction {
        id: cancelQueryAction

        command: "query.cancel"
        enabled: tabsModel.get(window.currentTab)?.kind === "query"
    }
    CommandAction {
        id: settingsAction

        command: "app.settings"
    }
    CommandAction {
        id: openSettingsFileAction

        command: "app.openSettingsFile"
    }
    CommandAction {
        id: openKeybindingsFileAction

        command: "app.openKeybindingsFile"
    }
    CommandAction {
        id: insertSnippetAction

        command: "snippet.insert"
    }
    CommandAction {
        id: saveSnippetAction

        command: "snippet.save"
        enabled: tabsModel.get(window.currentTab)?.kind === "query"
    }
    CommandAction {
        id: findInDatabaseAction

        command: "database.findText"
        enabled: (tabsModel.get(window.currentTab)?.sessionId ?? "") !== ""
                 || sidebar.currentSession !== ""
    }
    CommandAction {
        id: manageSnippetsAction

        command: "snippet.manage"
    }
    CommandAction {
        id: paletteAction

        command: "palette.open"
    }
    // Ctrl+Shift+P opens the palette too, as in VS Code and JetBrains IDEs.
    Shortcut {
        sequences: ["Ctrl+Shift+P"]
        onActivated: window.handleCommand("palette.open")
    }
    CommandAction {
        id: structureAction

        command: "object.structure"
    }
    CommandAction {
        command: "changes.apply"
        enabled: (window.currentTabItem?.changeCount ?? 0) > 0
    }
    CommandAction {
        command: "changes.discard"
        enabled: (window.currentTabItem?.changeCount ?? 0) > 0
    }
    CommandAction {
        command: "changes.preview"
        enabled: (window.currentTabItem?.changeCount ?? 0) > 0
    }
    // The grid's own keys (Ctrl+Insert, Delete…) stay with the grid: these have no window
    // shortcut, only the palette and menus run them.
    CommandAction {
        command: "grid.insertRow"
        enabled: (window.currentGrid?.editable ?? false) && window.currentGrid.model.canInsert
    }
    CommandAction {
        command: "grid.duplicateRows"
        enabled: (window.currentGrid?.editable ?? false) && window.currentGrid.model.canInsert
    }
    CommandAction {
        command: "grid.deleteRows"
        enabled: (window.currentGrid?.editable ?? false) && window.currentGrid.model.canDelete
    }
    CommandAction {
        command: "grid.setNull"
        enabled: window.currentGrid?.editable ?? false
    }
    CommandAction {
        id: importCsvAction

        command: "table.importCsv"
        enabled: window.currentTabItem?.isTable === true
    }
    CommandAction {
        id: exportAction

        command: "grid.export"
        enabled: window.currentGrid !== null && window.currentTabItem?.exportData !== undefined
    }
    CommandAction {
        command: "transaction.commit"
        enabled: window.currentTabItem?.txState === "open"
    }
    CommandAction {
        command: "transaction.rollback"
        enabled: ["open", "failed"].includes(window.currentTabItem?.txState ?? "")
    }
    CommandAction {
        command: "transaction.toggleAutocommit"
        enabled: window.currentTabItem?.txState === "idle"
    }

    menuBar: MenuBar {
        Menu {
            title: qsTr("&File")

            MenuItem {
                action: newSessionAction
            }
            MenuItem {
                action: newQueryAction
            }
            MenuItem {
                action: importSessionsAction
            }
            MenuItem {
                action: disconnectAction
            }
            MenuSeparator {}
            MenuItem {
                action: closeTabAction
            }
            MenuSeparator {}
            MenuItem {
                action: importCsvAction
            }
            MenuItem {
                action: exportAction
            }
            MenuSeparator {}
            MenuItem {
                action: settingsAction
            }
            MenuSeparator {}
            MenuItem {
                action: quitAction
            }
        }

        Menu {
            title: qsTr("&View")

            MenuItem {
                action: paletteAction
            }
            MenuSeparator {}

            MenuItem {
                action: toggleSidebarAction
            }
            MenuItem {
                action: toggleBottomPanelAction
            }
            MenuSeparator {}
            MenuItem {
                action: filterTreeAction
            }
            MenuItem {
                action: refreshTreeAction
            }
            MenuItem {
                action: showSystemAction
            }
            MenuSeparator {}
            Menu {
                title: qsTr("Theme")

                MenuItem {
                    action: themeSystemAction
                }
                MenuItem {
                    action: themeLightAction
                }
                MenuItem {
                    action: themeDarkAction
                }
                MenuSeparator {}
                MenuItem {
                    action: toggleThemeAction
                }
            }
            MenuSeparator {}
            MenuItem {
                action: zoomInAction
            }
            MenuItem {
                action: zoomOutAction
            }
            MenuItem {
                action: zoomResetAction
            }
            MenuSeparator {}
            MenuItem {
                action: showWelcomeAction
            }
        }

        Menu {
            title: qsTr("&Query")

            MenuItem {
                action: runStatementAction
            }
            MenuItem {
                action: runAllAction
            }
            MenuItem {
                action: runSelectionAction
            }
            MenuItem {
                action: cancelQueryAction
            }
            MenuSeparator {}
            MenuItem {
                action: findInDatabaseAction
            }
            MenuSeparator {}
            MenuItem {
                action: insertSnippetAction
            }
            MenuItem {
                action: saveSnippetAction
            }
            MenuItem {
                action: manageSnippetsAction
            }
        }

        Menu {
            title: qsTr("&Help")

            MenuItem {
                action: openSettingsFileAction
            }
            MenuItem {
                action: openKeybindingsFileAction
            }
            MenuSeparator {}
            MenuItem {
                action: pluginsAction
            }
            MenuItem {
                action: aboutAction
            }
        }
    }

    SplitView {
        anchors.fill: parent
        orientation: Qt.Horizontal
        onResizingChanged: if (!resizing)
                               UiState.setValue("layout.sidebarWidth", sidebar.width)

        Sidebar {
            id: sidebar

            objectName: "sidebar"
            onObjectOpened: (sessionId, path, title, icon) => window.openObject(sessionId, path,
                                                                                title, icon, "")
            onNewTableRequested: (sessionId, tables) => window.newTable(sessionId, tables)
            onNewObjectRequested: (sessionId, group, kind) => window.newObject(sessionId, group,
                                                                               kind)
            onObjectActionRequested: (sessionId, path, action) => objectActionDialog.show(sessionId,
                                                                                          path, action)
            onImportRequested: (sessionId, path) => csvImportDialog.open(sessionId, path)
            onImportNewRequested: (sessionId, tables) => csvImportDialog.openNew(sessionId, tables)
            onFindRequested: (sessionId, database, options) => window.openFind(sessionId, database
                                                                               || Sessions.currentDatabase(
                                                                                   sessionId),
                                                                               options)
            onStructureRequested: (sessionId, path, name) => window.openStructure(sessionId, path,
                                                                                  name)
            onQueryRequested: (sessionId, database) => window.newQueryOn(sessionId, "", database
                                                                         || Sessions.currentDatabase(
                                                                             sessionId))
            visible: window.sidebarVisible
            SplitView.preferredWidth: UiState.value("layout.sidebarWidth", 260)
            SplitView.minimumWidth: 180
            SplitView.maximumWidth: 600
        }

        SplitView {
            SplitView.fillWidth: true
            orientation: Qt.Vertical
            onResizingChanged: if (!resizing)
                                   UiState.setValue("layout.bottomPanelHeight", bottomPanel.height)

            ColumnLayout {
                SplitView.fillHeight: true
                spacing: 0

                WorkspaceTabBar {
                    Layout.fillWidth: true
                    model: tabsModel
                    currentIndex: window.currentTab
                    onActivated: index => window.currentTab = index
                    onCloseRequested: index => window.closeTab(index)
                }

                Item {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    visible: window.tabCount > 0

                    WelcomePage {
                        id: welcomePage

                        objectName: "welcomePage"
                        anchors.fill: parent
                        visible: tabsModel.get(window.currentTab)?.kind === "welcome"
                    }

                    Repeater {
                        id: tabRepeater

                        model: tabsModel

                        delegate: Loader {
                            id: tabLoader

                            required property int index
                            required property string kind
                            required property string sessionId
                            required property string path
                            required property string bufferId

                            anchors.fill: parent
                            required property string viewState

                            active: ["object", "query", "structure", "find", "object-editor",
                                "plugin"].includes(kind)

                            visible: index === window.currentTab
                            sourceComponent: kind === "plugin" ? pluginTab : kind === "query"
                                                                 ? queryTab : kind === "structure"
                                                                   ? structureTab : kind === "find"
                                                                     ? findTab : kind
                                                                       === "object-editor"
                                                                       ? objectEditorTab : objectTab

                            Component {
                                id: pluginTab

                                PluginTab {
                                    objectName: "pluginTab"
                                    kind: tabLoader.path
                                    uid: tabLoader.bufferId
                                    savedState: JSON.parse(tabLoader.viewState || "{}").state ?? ""
                                    savedKey: JSON.parse(tabLoader.viewState || "{}").key ?? ""
                                }
                            }

                            Component {
                                id: objectEditorTab

                                ObjectEditorTab {
                                    objectName: "objectEditorTab"
                                    sessionId: tabLoader.sessionId
                                    path: JSON.parse(tabLoader.path)
                                    onOpenData: {
                                        const last = path[path.length - 1];
                                        window.openObject(sessionId, path, last.name, last.kind
                                                          === "matview" ? "table-shortcut" : "eye",
                                                          "");
                                    }
                                    onOpenInQuery: sql => window.newQueryWith(sessionId, sql)
                                    onApplied: newPath => window.objectMoved(sessionId,
                                                                             tabLoader.path,
                                                                             newPath)
                                    onRenameRequested: objectActionDialog.show(sessionId, path,
                                                                               "rename")
                                    onDropRequested: objectActionDialog.show(sessionId, path,
                                                                             "drop")
                                    onRefreshRequested: objectActionDialog.show(sessionId, path,
                                                                                "refresh")
                                    onSetValueRequested: objectActionDialog.show(sessionId, path,
                                                                                 "restart")
                                    onOpenDependency: target => window.openDependency(sessionId,
                                                                                      target)
                                    onRetitled: title => tabsModel.setProperty(tabLoader.index,
                                                                               "title", title)
                                }
                            }

                            Component {
                                id: findTab

                                FindTab {
                                    objectName: "findTab"
                                    sessionId: tabLoader.sessionId
                                    database: tabLoader.path
                                    tabId: tabLoader.bufferId
                                    initialView: JSON.parse(tabLoader.viewState || "{}")
                                    onSearched: text => tabsModel.setProperty(tabLoader.index,
                                                                              "title", qsTr(
                                                                                  "Find: %1").arg(
                                                                                  text))
                                    onOpenRequested: (path, title, icon, filter)
                                                     => window.openObject(sessionId, path, title,
                                                                          icon, filter)
                                }
                            }

                            Component {
                                id: objectTab

                                ObjectTab {
                                    objectName: "objectTab"
                                    sessionId: tabLoader.sessionId
                                    path: JSON.parse(tabLoader.path)
                                    initialView: JSON.parse(tabLoader.viewState || "{}")
                                    onOpenReference: (path, title, filter) => window.openObject(
                                                                                  sessionId, path,
                                                                                  title, "table",
                                                                                  filter)
                                    onOpenStructure: window.openStructure(sessionId, path,
                                                                          path[path.length
                                                                               - 1].name)
                                    onExportRequested: request => exportDialog.open(request)
                                    onImportRequested: csvImportDialog.open(sessionId, path)
                                }
                            }

                            Component {
                                id: structureTab

                                StructureTab {
                                    id: structureView

                                    objectName: "structureTab"
                                    sessionId: tabLoader.sessionId
                                    path: JSON.parse(tabLoader.path)
                                    onOpenData: {
                                        const last = path[path.length - 1];
                                        window.openObject(sessionId, path, last.name, last.kind
                                                          === "table" ? "table" : "eye", "");
                                    }
                                    onOpenInQuery: sql => window.newQueryWith(sessionId, sql)
                                    onApplyRequested: window.applyStructure(structureView, sessionId,
                                                                            tabLoader.path)
                                    onApplied: newPath => window.objectMoved(sessionId,
                                                                             tabLoader.path,
                                                                             newPath)
                                }
                            }

                            Component {
                                id: queryTab

                                QueryTab {
                                    objectName: "queryTab"
                                    sessionId: tabLoader.sessionId
                                    bufferId: tabLoader.bufferId
                                    initialView: JSON.parse(tabLoader.viewState || "{}")
                                    onExportRequested: request => exportDialog.open(request)
                                }
                            }
                        }
                    }
                }

                Rectangle {
                    Layout.fillWidth: true
                    Layout.fillHeight: true
                    visible: window.tabCount === 0
                    color: Theme.color.bgCanvas

                    EmptyState {
                        anchors.fill: parent
                        iconName: "layout-sidebar"
                        title: qsTr("No open tabs")
                        text: qsTr("Open a connection or show the Welcome tab.")
                        actionText: Commands.title("workspace.showWelcome")
                        onActionTriggered: Commands.trigger("workspace.showWelcome")
                    }
                }
            }

            BottomPanel {
                id: bottomPanel

                objectName: "bottomPanel"
                visible: window.bottomPanelVisible
                SplitView.preferredHeight: UiState.value("layout.bottomPanelHeight", 200)
                SplitView.minimumHeight: 120
                onOpenInQueryRequested: (sessionId, sql) => window.newQueryWith(sessionId, sql)
            }
        }
    }

    footer: StatusBar {
        // tabCount: re-read once a tab's loader has its item.
        queryTab: window.tabCount >= 0 && window.currentTab >= 0 ? window.currentQueryTab() : null
        exporter: exportDialog
    }

    // Import CSV into a table, or a new one; the table's open tab reloads after.
    CsvImportDialog {
        id: csvImportDialog

        objectName: "csvImportDialogHost"
        onOpenRequested: (sessionId, path, title) => window.openObject(sessionId, path, title,
                                                                       "table", "")
        onImported: (sessionId, path) => {
            const key = JSON.stringify(path);
            for (let i = 0; i < tabsModel.count; ++i) {
                const tab = tabsModel.get(i);
                if (tab.kind === "object" && tab.sessionId === sessionId && tab.path === key)
                    tabRepeater.itemAt(i)?.item?.reloadData();
            }
        }
    }

    // One export at a time; Close keeps it running behind the status bar's item.
    ExportDialog {
        id: exportDialog

        objectName: "exportDialogHost"
    }

    // Prod session active: a 2 px danger frame around the window content (decision 063).
    Rectangle {
        anchors.fill: parent
        z: 1000
        visible: Sessions.activeInfo.level === "prod" && ["connecting", "connected"].includes(
                     Sessions.activeInfo.state)
        color: "transparent"
        border.width: 2
        border.color: Theme.color.danger
        Accessible.ignored: true
    }

    ObjectActionDialog {
        id: objectActionDialog

        anchors.centerIn: parent
        onDone: (action, sessionId, oldPath, path) => action === "drop" ? window.objectDropped(sessionId,
                                                                                               JSON.stringify(
                                                                                                   oldPath)) :
                                                                          window.objectMoved(
                                                                              sessionId,
                                                                              JSON.stringify(
                                                                                  oldPath), path)
    }

    CommandPalette {
        id: palette

        onOpenObject: (sessionId, path, name, icon, structure) => {
            if (structure)
                window.openStructure(sessionId, path, name);
            else
                window.openObject(sessionId, path, name, icon, "");
        }
        onOpenQuery: (sessionId, sql) => window.newQueryWith(sessionId, sql)
        onInsertSnippet: body => window.insertSnippet(body)
    }

    SnippetsDialog {
        id: snippetsDialog

        objectName: "snippetsDialog"
        anchors.centerIn: parent
        onInsertRequested: body => window.insertSnippet(body)
    }

    AboutDialog {
        id: aboutDialog

        anchors.centerIn: parent
    }

    PluginsDialog {
        id: pluginsDialog

        objectName: "pluginsDialog"
        anchors.centerIn: parent
    }

    SettingsDialog {
        id: settingsDialog

        objectName: "settingsDialog"
        anchors.centerIn: parent
    }

    PasswordDialog {
        id: passwordDialog

        objectName: "passwordDialog"
        anchors.centerIn: parent
    }

    HostKeyDialog {
        id: hostKeyDialog

        objectName: "hostKeyDialog"
        anchors.centerIn: parent
    }

    Connections {
        target: Sessions

        function onPasswordRequested(sessionId: string, name: string, title: string) {
            passwordDialog.ask(sessionId, name, title);
        }

        function onHostKeyRequested(requestId: string, name: string, host: string, keyType: string, fingerprint:
                                    string) {
            hostKeyDialog.ask(requestId, name, host, keyType, fingerprint);
        }

        function onCloseConfirmationNeeded(sessionId: string, open: int) {
            disconnectDialog.sessionId = sessionId;
            disconnectDialog.text = qsTr(
                        "“%1” has %n open transaction(s). Disconnecting rolls them back.", "",
                        open).arg(Sessions.info(sessionId).name ?? "");
            disconnectDialog.open();
        }
    }

    ConfirmDialog {
        id: disconnectDialog

        property string sessionId

        objectName: "disconnectTxDialog"
        title: qsTr("Disconnect")
        confirmText: qsTr("Roll Back and Disconnect")
        anchors.centerIn: parent
        onConfirmed: Sessions.close(sessionId)
    }

    // Quitting with open transactions asks first; they are rolled back.
    onClosing: close => {
        const open = Sessions.openTransactions("");
        if (open === 0 || quitConfirmed) {
            saveWorkspace();
            return;
        }
        close.accepted = false;
        quitDialog.text = qsTr("%n transaction(s) are open. Quitting rolls them back.", "", open);
        quitDialog.open();
    }

    ConfirmDialog {
        id: quitDialog

        objectName: "quitTxDialog"
        title: qsTr("Quit")
        confirmText: qsTr("Roll Back and Quit")
        anchors.centerIn: parent
        onConfirmed: {
            window.quitConfirmed = true;
            window.close();
        }
    }

    TransactionDialog {
        id: closeTxDialog

        property int index: -1
        property var queryTab: null

        objectName: "closeTxDialog"
        title: qsTr("Close Tab")
        canCommit: queryTab?.txState === "open"
        anchors.centerIn: parent
        onCommitRequested: queryTab.endTransaction(true, () => window.closeTab(index, true))
        onRollbackRequested: queryTab.endTransaction(false, () => window.closeTab(index, true))
    }

    ConfirmDialog {
        id: structureBlockedDialog

        property int index: -1

        objectName: "structureBlockedDialog"
        title: qsTr("Staged Row Edits")
        confirmText: qsTr("Go to Data Tab")
        anchors.centerIn: parent
        onConfirmed: window.currentTab = index
    }

    ConfirmDialog {
        id: closeQueryDialog

        property int index: -1

        title: qsTr("Close Tab")
        confirmText: qsTr("Close")
        onConfirmed: window.closeTab(index, true)
    }
}
