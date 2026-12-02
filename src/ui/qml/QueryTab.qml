// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// A query tab (roadmap 1.12a, specs/sql-editor.md): the SQL editor over an autosaved buffer
// (decision 087) and, below it, the rows of the last statement that returned some, with a status
// line. Statements run on the tab's own connection (decision 043), one after another; a failed
// one stops the run and puts the cursor where the server says the error is.
Rectangle {
    id: root

    required property string sessionId
    required property string bufferId

    property var session: Sessions.info(sessionId)
    property string sessionState: Sessions.state(sessionId)
    readonly property bool connected: sessionState === "connected"
    property var pendingRun: null // statements waiting for the session to connect

    function run(scope: string) {
        const statements = editor.statements(scope);
        if (statements.length === 0 || runner.running)
            return;
        if (!connected) {
            pendingRun = statements;
            Sessions.open(sessionId);
            return;
        }
        runner.run(statements);
    }

    function cancel() {
        pendingRun = null;
        runner.cancel();
    }

    function release() {
        saveTimer.stop();
        save();
        runner.release();
    }

    function focusEditor() {
        editor.focusEditor();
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
        const shown = runner.shownResult >= 0 ? results[runner.shownResult] : null;
        let text = shown ? qsTr("%n row(s)", "", shown.rows) + (runner.hasMore ? "+" : "") : "";
        const affected = results.reduce((sum, r) => sum + Math.max(0, r.affected), 0);
        if (!shown && results.some(r => r.affected >= 0))
            text = qsTr("%n row(s) affected", "", affected);
        if (results.length > 1)
            text = qsTr("%n statement(s)", "", results.length) + (text !== "" ? " · " + text : "");
        if (text === "")
            text = qsTr("Done");
        return text + " · " + qsTr("%1 ms").arg(ms);
    }

    color: Theme.color.bgCanvas

    Component.onCompleted: {
        const buffer = Buffers.load(bufferId);
        editor.text = buffer.content ?? "";
        editor.cursorPosition = Math.min(buffer.cursorPos ?? 0, editor.text.length);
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

        onFinished: {
            const failed = results.find(r => r.state === "failed");
            if (failed && failed.errorPosition >= 0)
                editor.goTo(failed.errorPosition);
        }
    }

    Connections {
        target: Sessions

        function onSessionStateChanged(sessionId: string) {
            if (sessionId !== root.sessionId)
                return;
            root.session = Sessions.info(sessionId);
            root.sessionState = Sessions.state(sessionId);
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
                    enabled: !runner.running
                    ToolTip.text: qsTr("Run Statement (%1)").arg(Commands.shortcutText(
                                                                     "query.runStatement"))
                    onClicked: root.run(editor.hasSelection ? "selection" : "current")
                }

                ToolButton {
                    icon.name: "list-numbers"
                    enabled: !runner.running
                    ToolTip.text: qsTr("Run All (%1)").arg(Commands.shortcutText("query.runAll"))
                    onClicked: root.run("all")
                }

                ToolButton {
                    icon.name: "player-stop"
                    enabled: runner.running || root.pendingRun !== null
                    ToolTip.text: qsTr("Cancel (Esc)")
                    onClicked: root.cancel()
                }

                Item {
                    Layout.fillWidth: true
                }

                TagDot {
                    tag: root.session.tag ?? ""
                }

                Label {
                    text: root.session.name ?? qsTr("No session")
                    font: Theme.font.uiSmall
                    color: Theme.color.textSecondary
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
                onTextChanged: saveTimer.restart()
                onCursorPositionChanged: saveTimer.restart()
                onRunRequested: scope => root.run(scope)
                onCancelRequested: root.cancel()
            }

            ColumnLayout {
                SplitView.preferredHeight: Math.round(root.height * 0.4)
                SplitView.minimumHeight: Theme.size.toolbar * 2
                spacing: 0

                // The run's outcome.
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
                        anchors.leftMargin: Theme.space.m
                        anchors.rightMargin: Theme.space.s
                        spacing: Theme.space.s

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
                            visible: runner.hasMore
                            text: qsTr("Fetch more")
                            small: true
                            variant: "ghost"
                            onClicked: runner.fetchMore()
                        }

                        Label {
                            visible: grid.visible && grid.stats.count > 1
                            text: grid.stats.numeric ? qsTr("Sel %1 · Σ %2").arg(
                                                           grid.stats.count).arg(grid.stats.sum) :
                                                       qsTr("Sel %1").arg(grid.stats.count)
                            font: Theme.font.uiSmall
                            color: Theme.color.textSecondary
                        }
                    }
                }

                Item {
                    Layout.fillWidth: true
                    Layout.fillHeight: true

                    DataGrid {
                        id: grid

                        anchors.fill: parent
                        model: runner.model
                        visible: runner.model.columnCount > 0
                    }

                    EmptyState {
                        readonly property var failed: runner.results.find(r => r.state === "failed")

                        anchors.fill: parent
                        visible: !grid.visible && !runner.running
                        iconName: failed ? "alert-circle" : runner.results.length === 0
                                           ? "player-play" : "circle-check"
                        title: failed ? qsTr("The statement failed") : runner.results.length === 0
                                        ? qsTr("Run a statement") : qsTr("No rows returned")
                        text: failed ? failed.error : runner.results.length === 0 ? qsTr(
                                                                                        "%1 runs the statement at the cursor, %2 runs them all.").arg(
                                                                                        Commands.shortcutText(
                                                                                            "query.runStatement")).arg(
                                                                                        Commands.shortcutText(
                                                                                            "query.runAll")) :
                                                                                    ""
                    }
                }
            }
        }
    }
}
