// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQml
import QtQuick
import QtQuick.Layouts
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// A query tab (roadmap 1.12, specs/sql-editor.md): the SQL editor over an autosaved buffer
// (decision 087) and, below it, one result tab per statement that returned rows plus Messages.
// Statements run on the tab's own connection (decision 043), one after another. Before a run
// the tab asks for placeholder values and has risky statements confirmed (driver-api.md §6.4,
// §9); a failed statement is marked in the editor where the server says the error is.
Rectangle {
    id: root

    required property string sessionId
    required property string bufferId
    // { resultsHeight, scrollY }: the view when the app quit (decision 228).
    property var initialView: ({})
    // Whether the tab has been on screen (its view is worth remembering).
    property bool shown: false

    property var session: Sessions.info(sessionId)
    property string sessionState: Sessions.state(sessionId)
    readonly property bool connected: sessionState === "connected"
    property var pendingRun: null // statements waiting for the session to connect
    property var pendingAsk: null // statements waiting in the parameter or guard dialog
    // The entries of runner.results with rows, one result tab each; the tab after them is
    // Messages.
    property var resultTabs: []
    // Staged edits in the results (specs/data-grid.md §5.1 rule 2): Main asks before closing,
    // a run asks before dropping them.
    readonly property int changeCount: runner.changeCount
    // The grid the window's grid commands act on (decision 220).
    readonly property var activeGrid: gridLoader.item
    readonly property bool isProd: session.level === "prod"
    // The database the statements run in (empty: the session's).
    readonly property string database: runner.database
    // A passing message from the grid (paste results), shown in the staged bar for a while.
    property string notice
    // The tab's transaction (decision 211), shown in the status bar: manual commit by default on
    // production; an open transaction idle for a while there is flagged.
    readonly property bool autocommit: runner.autocommit
    readonly property string txState: runner.txState
    readonly property int txStatements: runner.txStatements
    readonly property bool txIdleWarning: isProd && txState !== "idle" && runner.txActivity.getTime(
                                              ) > 0 && clock.now - runner.txActivity.getTime() > 5
                                          * 60 * 1000
    property var afterTransaction: null // runs once the transaction has ended
    // Feature plugins' result tabs (specs/plugins.md §3.2), after the results: [{title, icon, qml,
    // model}]; the next run clears them.
    property var pluginTabs: []
    readonly property int shownPluginTab: resultBar.currentIndex >= resultTabs.length
                                          && resultBar.currentIndex < resultTabs.length
                                          + pluginTabs.length ? resultBar.currentIndex
                                                                - resultTabs.length : -1
    property int pluginGuardRequest: -1 // the plugin statement the guard dialog asks about
    readonly property int shownResult: resultBar.currentIndex < resultTabs.length ? (
                                                                                        resultTabs[resultBar.currentIndex]
                                                                                        ?? -1) : -1

    // Export… (specs/export-import.md §1): the shown result's statement run again, or the grid's
    // rows when it can't be (§3.2).
    signal exportRequested(var request)

    function exportData() {
        const index = root.shownResult;
        const model = index >= 0 ? runner.resultModel(index) : null;
        if (!model)
            return;
        const source = runner.exportSource(index);
        root.exportRequested({
                                 sessionId: root.sessionId,
                                 database: source.database,
                                 title: qsTr("Result"),
                                 fileBase: "result",
                                 statement: source.sql,
                                 params: source.params,
                                 model: model,
                                 rerun: source.rerun,
                                 reason: source.reason,
                                 complete: source.complete,
                                 columns: model.allColumns(),
                                 estimate: -1,
                                 fetchAll: () => runner.fetchAll(),
                                 isComplete: () => runner.results[index]?.complete !== false
                                                   || runner.results[index]?.state === "failed"
                             });
    }

    // Run flow: placeholder values → safety guard → connect → run.
    function run(scope: string) {
        if (runner.changeCount > 0 && !runner.running && !runner.applying && pendingAsk === null) {
            discardDialog.scope = scope;
            discardDialog.text = qsTr("The results have %n staged change(s). Running drops them.",
                                      "", runner.changeCount);
            discardDialog.open();
            return;
        }
        runDropping(scope);
    }

    // run() once staged changes in the results may go.
    function runDropping(scope: string) {
        const statements = editor.statements(scope);
        if (statements.length === 0 || runner.running || runner.applying || pendingAsk !== null)
            return;
        const placeholders = runner.placeholders(statements);
        if (placeholders.length > 0) {
            pendingAsk = statements;
            paramsDialog.ask(placeholders, rememberedValues());
            return;
        }
        guard(statements);
    }

    function guard(statements: var) {
        const review = runner.review(statements);
        if (review.confirm) {
            pendingAsk = statements;
            guardDialog.ask(review, session.name ?? "");
            return;
        }
        start(statements);
    }

    function start(statements: var) {
        pendingAsk = null;
        Plugins.clearResultTabs(bufferId);
        editor.clearError();
        if (!connected) {
            pendingRun = statements;
            Sessions.open(sessionId);
            return;
        }
        runner.run(statements);
    }

    // Apply (Ctrl+S) the shown result's changes: straight away, except on production where the
    // SQL is shown first.
    function requestApply() {
        const model = runner.resultModel(root.shownResult);
        if (!model || model.changeCount === 0 || runner.applying)
            return;
        if (root.isProd)
            previewDialog.show(runner.changeSql(root.shownResult), true);
        else
            runner.apply(root.shownResult);
    }

    // Window commands (decision 220): Discard Changes, Preview Changes SQL, the grid's edits.
    function discardChanges() {
        runner.discardChanges(root.shownResult);
    }

    function previewChanges() {
        if (root.changeCount > 0)
            previewDialog.show(runner.changeSql(root.shownResult), false);
    }

    // Commit: on production the statement count is confirmed first.
    function requestCommit() {
        if (txState !== "open")
            return;
        if (isProd)
            commitDialog.open();
        else
            runner.commit();
    }

    function rollback() {
        if (txState !== "idle")
            runner.rollback();
    }

    function setAutocommit(on: bool) {
        if (txState === "idle")
            runner.autocommit = on;
    }

    // Ends the transaction (commit or roll back), then calls `next` (closing the tab).
    function endTransaction(commit: bool, next: var) {
        afterTransaction = next;
        if (commit)
            runner.commit();
        else
            runner.rollback();
    }

    function setDatabase(name: string) {
        runner.database = name;
    }

    function cancel() {
        pendingRun = null;
        runner.cancel();
    }

    // Placeholder values are kept with the buffer (app-store.md §7) for the next run.
    function rememberedValues(): var {
        try {
            return JSON.parse(Buffers.load(bufferId).paramValues || "{}");
        } catch (e) {
            return {};
        }
    }

    function rememberValues(values: var) {
        const all = rememberedValues();
        for (const key in values) {
            if (!key.startsWith("?") || !key.includes("."))
                all[key] = values[key]; // bare `?`s are positional: not worth keeping
        }
        Buffers.save(bufferId, {
                         paramValues: JSON.stringify(all)
                     });
    }

    function updateResultTabs() {
        const tabs = [];
        runner.results.forEach((r, i) => {
            if (r.hasRows)
                tabs.push(i);
        });
        if (tabs.join() !== resultTabs.join())
            resultTabs = tabs;
    }

    function showMessages() {
        resultBar.setCurrentIndex(resultTabs.length + pluginTabs.length);
    }

    // What a feature plugin's command acts on (PluginManager::currentQueryTab()).
    function pluginContext(): var {
        const current = editor.statements(editor.hasSelection ? "selection" : "current");
        return {
            tabId: bufferId,
            sessionId: sessionId,
            sessionName: session.name ?? "",
            driver: session.driverId ?? "",
            database: runner.database,
            statement: current.length > 0 ? current[0].sql : "",
            selection: editor.selectedText
        };
    }

    function showEntry(index: int) {
        const entry = runner.results[index];
        if (entry)
            editor.goTo(entry.start);
    }

    function release() {
        saveTimer.stop();
        save();
        runner.release();
        Plugins.clearResultTabs(bufferId);
    }

    // Snippets (decision 224): insert at the cursor; the SQL to save as one (the selection, else
    // the statement under the cursor).
    function insertSnippet(body: string) {
        editor.insertText(body);
    }

    function snippetSource(): string {
        if (editor.hasSelection)
            return editor.selectedText;
        const current = editor.statements("current");
        // Statements come without their ";": a snippet keeps it, so it can go into a script.
        return current.length > 0 ? current[0].sql + ";" : editor.text;
    }

    function focusEditor() {
        editor.focusEditor();
    }

    // editor.complete (Ctrl+Space).
    function complete() {
        editor.complete();
    }

    // The view to restore with the tab, and saving what's pending (Main, before quitting).
    function viewState(): var {
        if (!root.shown) // never laid out: its sizes mean nothing
            return root.initialView;
        return {
            resultsHeight: Math.round(resultsPane.height),
            scrollY: Math.round(editor.contentY)
        };
    }

    function flush() {
        saveTimer.stop();
        save();
    }

    function save() {
        Buffers.save(bufferId, {
                         content: editor.text,
                         cursorPos: editor.cursorPosition
                     });
    }

    // One line about the last run.
    function summary(): string {
        const results = runner.results;
        if (results.length === 0)
            return "";
        if (runner.running) {
            const index = results.findIndex(r => r.state === "running");
            return results.length > 1 ? qsTr("Running statement %1 of %2…").arg(index + 1).arg(
                                            results.length) : qsTr("Running…");
        }
        const failed = results.find(r => r.state === "failed" || r.state === "cancelled");
        if (failed)
            return failed.state === "cancelled" ? qsTr("Cancelled") : failed.error;
        const ms = results.reduce((sum, r) => sum + r.ms, 0);
        const shown = root.shownResult >= 0 ? results[root.shownResult] : null;
        let text = shown ? qsTr("%n row(s)", "", shown.rows) + (shown.complete ? "" : "+") : "";
        const affected = results.reduce((sum, r) => sum + Math.max(0, r.affected), 0);
        if (!shown && results.some(r => r.affected >= 0))
            text = qsTr("%n row(s) affected", "", affected);
        if (results.length > 1)
            text = qsTr("%n statement(s)", "", results.length) + (text !== "" ? " · " + text : "");
        if (text === "")
            text = qsTr("Done");
        return text + " · " + qsTr("%1 ms").arg(ms);
    }

    function stateIcon(state: string): string {
        switch (state) {
        case "done":
            return "circle-check";
        case "failed":
            return "alert-circle";
        case "running":
            return "player-play";
        default:
            return "minus";
        }
    }

    // What came of one statement, for Messages.
    function outcome(entry: var): string {
        switch (entry.state) {
        case "queued":
            return qsTr("Queued");
        case "running":
            return qsTr("Running…");
        case "skipped":
            return qsTr("Skipped");
        case "cancelled":
            return qsTr("Cancelled");
        case "failed":
            return entry.error;
        }
        let text = entry.hasRows ? qsTr("%n row(s)", "", entry.rows) + (entry.complete ? "" : "+") :
                                   entry.affected >= 0 ? qsTr("%n row(s) affected", "",
                                                              entry.affected) : qsTr("Done");
        return text + " · " + qsTr("%1 ms").arg(entry.ms);
    }

    color: Theme.color.bgCanvas
    onVisibleChanged: if (visible)
                          shown = true

    Component.onCompleted: {
        shown = visible;
        const buffer = Buffers.load(bufferId);
        editor.text = buffer.content ?? "";
        editor.cursorPosition = Math.min(buffer.cursorPos ?? 0, editor.text.length);
        if (root.initialView.scrollY > 0)
            editor.scrollTo(root.initialView.scrollY);
        runner.database = buffer.database ?? "";
        runner.autocommit = !root.isProd;
        if (root.connected)
            runner.loadDatabases();
    }

    Timer {
        id: saveTimer

        interval: 1000 // app-store.md §7: autosaved, 1 s debounce
        onTriggered: root.save()
    }

    QueryRunner {
        id: runner

        sessionId: root.sessionId
        tabId: root.bufferId
        stopOnError: Settings.value("editor.stopOnError")

        onResultsChanged: root.updateResultTabs()
        onTransactionChanged: {
            if (txState !== "idle" || root.afterTransaction === null)
                return;
            const next = root.afterTransaction;
            root.afterTransaction = null;
            next();
        }
        onTransactionFailed: error => {
            root.afterTransaction = null;
            root.notice = error;
            noticeTimer.restart();
        }
        onDatabaseChanged: Buffers.save(root.bufferId, {
                                            database: database
                                        })
        onFinished: {
            root.updateResultTabs();
            const failed = results.find(r => r.state === "failed");
            if (failed) {
                editor.markError(failed.errorPosition, failed.start, failed.start
                                 + failed.sql.length, failed.error);
                editor.goTo(failed.errorPosition >= 0 ? failed.errorPosition : failed.start);
                root.showMessages();
            } else if (lastResult >= 0) {
                resultBar.setCurrentIndex(root.resultTabs.indexOf(lastResult));
            } else {
                root.showMessages();
            }
        }
    }

    ParamsDialog {
        id: paramsDialog

        objectName: "paramsDialog"
        onConfirmed: values => {
            root.rememberValues(values);
            const statements = runner.bind(root.pendingAsk, values);
            root.pendingAsk = null;
            root.guard(statements);
        }
        onRejected: root.pendingAsk = null
    }

    ConfirmDialog {
        id: discardDialog

        property string scope

        objectName: "discardRunDialog"
        title: qsTr("Staged Changes")
        confirmText: qsTr("Run")
        anchors.centerIn: parent
        onConfirmed: root.runDropping(scope)
    }

    ChangesPreview {
        id: previewDialog

        property int index: -1

        sessionName: root.session.name ?? ""
        applying: runner.applying
        width: Math.min(720, root.width - 2 * Theme.space.xl)
        height: Math.min(520, root.height - 2 * Theme.space.xl)
        anchors.centerIn: parent
        onAboutToShow: index = root.shownResult
        onAccepted: runner.apply(index)
    }

    // "Now" for the idle-transaction warning, refreshed while a transaction is open on prod.
    Timer {
        id: clock

        property double now: Date.now()

        interval: 30000
        repeat: true
        running: root.isProd && root.txState !== "idle"
        triggeredOnStart: true
        onTriggered: now = Date.now()
    }

    ConfirmDialog {
        id: commitDialog

        objectName: "commitDialog"
        title: qsTr("Commit")
        confirmText: qsTr("Commit")
        text: qsTr("Commit %n statement(s) on “%1”?", "", root.txStatements).arg(root.session.name
                                                                                 ?? "")
        anchors.centerIn: parent
        onConfirmed: runner.commit()
    }

    Timer {
        id: noticeTimer

        interval: 6000
        onTriggered: root.notice = ""
    }

    RunGuardDialog {
        id: guardDialog

        objectName: "runGuardDialog"
        onConfirmed: {
            if (root.pluginGuardRequest >= 0)
                Plugins.answerGuard(root.pluginGuardRequest, true);
            else
                root.start(root.pendingAsk);
            root.pluginGuardRequest = -1;
        }
        onRejected: {
            if (root.pluginGuardRequest >= 0)
                Plugins.answerGuard(root.pluginGuardRequest, false);
            root.pluginGuardRequest = -1;
            root.pendingAsk = null;
        }
    }

    Connections {
        target: Plugins

        function onResultTabsChanged(tabId: string, index: int) {
            if (tabId !== root.bufferId)
                return;
            root.pluginTabs = Plugins.resultTabs(tabId);
            if (index >= 0)
                resultBar.setCurrentIndex(root.resultTabs.length + index);
        }

        // A plugin's statement the guard asks about (always this tab's dialog, sql-editor.md §9).
        function onGuardRequested(requestId: int, tabId: string, sessionId: string, review: var) {
            if (tabId !== root.bufferId)
                return;
            if (root.pluginGuardRequest >= 0 || root.pendingAsk !== null) {
                Plugins.answerGuard(requestId, false); // one question at a time
                return;
            }
            root.pluginGuardRequest = requestId;
            guardDialog.ask(review, root.session.name ?? "");
        }
    }

    Connections {
        target: Sessions

        // The database expanded in the object tree (an idle tab follows it).
        function onCurrentDatabaseChanged(sessionId: string, database: string) {
            if (sessionId === root.sessionId)
                runner.followDatabase(database);
        }

        function onSessionStateChanged(sessionId: string) {
            if (sessionId !== root.sessionId)
                return;
            root.session = Sessions.info(sessionId);
            root.sessionState = Sessions.state(sessionId);
            if (root.sessionState === "connected")
                runner.loadDatabases();
            if (root.pendingRun === null)
                return;
            const state = Sessions.state(sessionId);
            if (state === "connected") {
                const statements = root.pendingRun;
                root.pendingRun = null;
                runner.run(statements);
            } else if (state === "" || state === "failed") {
                root.pendingRun = null;
            }
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        // Toolbar: run / stop, and where the statements go.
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
                    objectName: "runStatement"
                    icon.name: "player-play"
                    icon.color: Theme.color.success
                    enabled: !runner.running
                    ToolTip.text: qsTr("Run Statement (%1)").arg(Commands.shortcutText(
                                                                     "query.runStatement"))
                    onClicked: root.run(editor.hasSelection ? "selection" : "current")
                }

                ToolButton {
                    icon.name: "list-numbers"
                    icon.color: Theme.color.success
                    enabled: !runner.running
                    ToolTip.text: qsTr("Run All (%1)").arg(Commands.shortcutText("query.runAll"))
                    onClicked: root.run("all")
                }

                ToolButton {
                    icon.name: "player-stop"
                    icon.color: Theme.color.danger
                    enabled: runner.running || root.pendingRun !== null
                    ToolTip.text: qsTr("Cancel (Esc)")
                    onClicked: root.cancel()
                }

                // Snippets for this engine; save the selection or statement as one, manage them.
                ToolButton {
                    id: snippetsButton

                    // This engine's snippets and those for any engine.
                    readonly property var snippets: Snippets.all.filter(s => s.driverId === ""
                                                                             || s.driverId === (
                                                                                 root.session.driverId
                                                                                 ?? ""))

                    objectName: "snippetsButton"
                    icon.name: "code"
                    text: qsTr("Snippets")
                    display: AbstractButton.TextBesideIcon
                    font: Theme.font.uiSmall
                    ToolTip.text: qsTr("Insert a snippet, or save SQL as one")
                    onClicked: snippetMenu.open()

                    Menu {
                        id: snippetMenu

                        objectName: "snippetMenu"
                        y: snippetsButton.height

                        Instantiator {
                            model: snippetsButton.snippets
                            onObjectAdded: (index, object) => snippetMenu.insertItem(index, object)
                            onObjectRemoved: (index, object) => snippetMenu.removeItem(object)

                            delegate: MenuItem {
                                required property var modelData

                                text: modelData.name
                                onTriggered: root.insertSnippet(modelData.body)
                            }
                        }
                        MenuItem {
                            enabled: false
                            visible: snippetsButton.snippets.length === 0
                            height: visible ? implicitHeight : 0
                            text: qsTr("No snippets yet")
                        }
                        MenuSeparator {}
                        MenuItem {
                            objectName: "saveSnippet"
                            text: Commands.titles["snippet.save"] ?? ""
                            enabled: editor.text.trim() !== ""
                            onTriggered: Commands.trigger("snippet.save")
                        }
                        MenuItem {
                            text: Commands.titles["snippet.manage"] ?? ""
                            onTriggered: Commands.trigger("snippet.manage")
                        }
                    }
                }

                Item {
                    Layout.fillWidth: true
                }

                ServerIcon {
                    tag: root.session.tag ?? ""
                }

                Label {
                    text: root.session.name ?? qsTr("No session")
                    font: Theme.font.uiSmall
                    color: Theme.color.textSecondary
                }

                // The database the statements run in (kept with the buffer). Switching closes the
                // tab's connection; not while running or with staged changes.
                ComboBox {
                    id: databasePicker

                    readonly property string current: runner.database !== "" ? runner.database :
                                                                               runner.databaseName()

                    objectName: "databasePicker"
                    visible: runner.databases.length > 0 || runner.database !== ""
                    enabled: !runner.running && !runner.applying && runner.changeCount === 0
                    model: runner.databases.includes(current) || current === "" ? runner.databases :
                                                                                  [current].concat(
                                                                                      runner.databases)
                    currentIndex: model.indexOf(current)
                    font: Theme.font.uiSmall
                    Layout.preferredWidth: 180
                    Layout.preferredHeight: Theme.size.controlSmall
                    Accessible.name: qsTr("Database")
                    ToolTip.visible: hovered
                    ToolTip.delay: 500
                    ToolTip.text: runner.changeCount > 0 ? qsTr(
                                                               "Apply or discard the staged changes to switch databases") :
                                                           qsTr("The database statements run in")
                    onActivated: index => root.setDatabase(model[index])
                    popup.onAboutToShow: runner.loadDatabases()
                }

                Label {
                    visible: !root.connected
                    text: root.sessionState === "connecting" ? qsTr("connecting…") : qsTr(
                                                                   "not connected")
                    font: Theme.font.uiSmall
                    color: Theme.color.textMuted
                }
            }

            Rectangle {
                anchors.bottom: parent.bottom
                width: parent.width
                height: 1
                color: Theme.color.borderDefault
            }
        }

        SplitView {
            Layout.fillWidth: true
            Layout.fillHeight: true
            orientation: Qt.Vertical

            SqlEditor {
                id: editor

                objectName: "sqlEditor"
                SplitView.fillHeight: true
                SplitView.minimumHeight: 80
                driverId: root.session.driverId ?? ""
                sessionId: root.sessionId
                database: runner.database
                onTextChanged: saveTimer.restart()
                onCursorPositionChanged: saveTimer.restart()
                onRunRequested: scope => root.run(scope)
                onCancelRequested: root.cancel()
            }

            ColumnLayout {
                id: resultsPane

                SplitView.preferredHeight: root.initialView.resultsHeight > 0
                                           ? root.initialView.resultsHeight : Math.round(
                                                 root.height * 0.4)
                SplitView.minimumHeight: Theme.size.toolbar * 2
                spacing: 0

                // Result tabs, Messages and the run's outcome.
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
                        spacing: Theme.space.s

                        TabBar {
                            id: resultBar

                            objectName: "resultTabs"
                            visible: runner.results.length > 0 || root.pluginTabs.length > 0
                            Layout.maximumWidth: parent.width / 2

                            Repeater {
                                model: root.resultTabs.length + root.pluginTabs.length + 1

                                delegate: TabButton {
                                    required property int index
                                    readonly property var pluginTab: root.pluginTabs[index
                                                                                     - root.resultTabs.length]
                                                                     ?? null

                                    width: implicitWidth
                                    icon.name: pluginTab?.icon ?? ""
                                    text: pluginTab ? pluginTab.title : index
                                                      < root.resultTabs.length ? (
                                                                                     root.resultTabs.length
                                                                                     > 1 ? qsTr(
                                                                                               "Result %1").arg(
                                                                                               index + 1) :
                                                                                           qsTr("Result")) :
                                                                                 qsTr("Messages")
                                }
                            }
                        }

                        BusyIndicator {
                            visible: runner.running
                            running: visible
                            Layout.preferredWidth: Theme.size.iconSmall
                            Layout.preferredHeight: Theme.size.iconSmall
                        }

                        Label {
                            objectName: "runSummary"
                            Layout.fillWidth: true
                            text: root.summary()
                            font: Theme.font.uiSmall
                            color: runner.results.some(r => r.state === "failed") ? Theme.color.danger :
                                                                                    Theme.color.textSecondary
                            elide: Text.ElideRight
                            maximumLineCount: 1

                            ToolTip.visible: summaryHover.hovered && truncated
                            ToolTip.text: text

                            HoverHandler {
                                id: summaryHover
                            }
                        }

                        Button {
                            visible: runner.hasMore && root.shownResult === runner.results.length
                                     - 1
                            text: qsTr("Fetch more")
                            small: true
                            variant: "ghost"
                            onClicked: runner.fetchMore()
                        }

                        ToolButton {
                            objectName: "exportResultButton"
                            visible: root.shownResult >= 0 && !runner.running
                            icon.name: "file-export"
                            ToolTip.text: Commands.title("grid.export")
                            onClicked: root.exportData()
                        }

                        Label {
                            readonly property var stats: (gridLoader.item as DataGrid)?.stats
                                                         ?? null

                            visible: stats !== null && stats.count > 1
                            text: !stats ? "" : stats.numeric ? qsTr("Sel %1 · Σ %2").arg(
                                                                    stats.count).arg(stats.sum) :
                                                                qsTr("Sel %1").arg(stats.count)
                            font: Theme.font.uiSmall
                            color: Theme.color.textSecondary
                        }
                    }
                }

                // Staged edits of the shown result (§5.3): nothing runs until Apply.
                StagedBar {
                    Layout.fillWidth: true
                    model: runner.resultModel(root.shownResult)
                    applying: runner.applying
                    applyError: runner.applyError
                    notice: root.notice
                    onApplyRequested: root.requestApply()
                    onDiscardRequested: runner.discardChanges(root.shownResult)
                    onPreviewRequested: previewDialog.show(runner.changeSql(root.shownResult),
                                                           false)
                }

                Item {
                    Layout.fillWidth: true
                    Layout.fillHeight: true

                    Loader {
                        id: gridLoader

                        anchors.fill: parent
                        active: root.shownResult >= 0 && runner.resultModel(root.shownResult)
                                !== null
                        sourceComponent: DataGrid {
                            objectName: "queryGrid"
                            model: runner.resultModel(root.shownResult)
                            readOnly: runner.applying
                            copier: (indexes, format) => runner.copyAs(model, indexes, format)
                            onExportRequested: root.exportData()
                            onApplyRequested: root.requestApply()
                            onNotice: text => {
                                root.notice = text;
                                noticeTimer.restart();
                            }
                        }
                    }

                    // Messages: every statement of the run, what came of it and what the server
                    // said; a click puts the cursor on the statement.
                    ListView {
                        id: messages

                        objectName: "runMessages"
                        anchors.fill: parent
                        visible: root.shownResult < 0 && root.shownPluginTab < 0 && runner.results.length
                                 > 0
                        clip: true
                        model: runner.results
                        boundsBehavior: Flickable.StopAtBounds
                        ScrollBar.vertical: ScrollBar {}

                        delegate: ItemDelegate {
                            id: message

                            required property var modelData
                            required property int index

                            width: ListView.view.width
                            onClicked: root.showEntry(index)

                            contentItem: RowLayout {
                                spacing: Theme.space.s

                                OwlIcon {
                                    Layout.alignment: Qt.AlignTop
                                    name: root.stateIcon(message.modelData.state)
                                    size: Theme.size.iconSmall
                                    color: message.modelData.state === "failed"
                                           ? Theme.color.danger : message.modelData.state
                                             === "done" ? Theme.color.success :
                                                          Theme.color.textMuted
                                }

                                ColumnLayout {
                                    Layout.fillWidth: true
                                    spacing: Theme.space.xxs

                                    Label {
                                        Layout.fillWidth: true
                                        text: message.modelData.sql.split("\n")[0]
                                        font: Theme.font.code
                                        elide: Text.ElideRight
                                    }

                                    Label {
                                        Layout.fillWidth: true
                                        text: root.outcome(message.modelData)
                                        font: Theme.font.uiSmall
                                        color: message.modelData.state === "failed"
                                               ? Theme.color.danger : Theme.color.textSecondary
                                        wrapMode: Text.Wrap
                                    }

                                    Repeater {
                                        model: message.modelData.messages

                                        delegate: Label {
                                            required property var modelData

                                            Layout.fillWidth: true
                                            text: modelData.severity + ": " + modelData.text
                                            font: Theme.font.uiSmall
                                            color: Theme.color.textMuted
                                            wrapMode: Text.Wrap
                                        }
                                    }
                                }
                            }
                        }
                    }

                    // A feature plugin's tab: its own QML, given its model.
                    Loader {
                        id: pluginTabLoader

                        readonly property var tab: root.pluginTabs[root.shownPluginTab] ?? null

                        objectName: "pluginResultTab"
                        anchors.fill: parent
                        active: tab !== null
                        onTabChanged: {
                            if (tab)
                                setSource(tab.qml, {
                                              model: tab.model
                                          });
                        }
                    }

                    EmptyState {
                        anchors.fill: parent
                        visible: runner.results.length === 0 && root.pluginTabs.length === 0 &&
                                 !runner.running
                        iconName: "player-play"
                        title: qsTr("Run a statement")
                        text: qsTr("%1 runs the statement at the cursor, %2 runs them all.").arg(
                                  Commands.shortcutText("query.runStatement")).arg(
                                  Commands.shortcutText("query.runAll"))
                    }
                }
            }
        }
    }
}
