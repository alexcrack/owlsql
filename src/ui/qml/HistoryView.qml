// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// The History tab of the bottom panel (app-store.md §4, decisions 037, 199): the statements the
// user ran, newest first, kept in history.db. The filter matches words of the SQL by prefix;
// a statement run again right after shows ×N. Double-click (or the menu) opens one in a new
// query tab on its session — or the active one when that session is gone.
Item {
    id: root

    signal openInQueryRequested(string sessionId, string sql)

    function openEntry(row: int) {
        const entry = History.entry(row);
        if (entry.sql === undefined)
            return;
        const known = Sessions.info(entry.sessionId).id !== undefined;
        root.openInQueryRequested(known ? entry.sessionId : Sessions.activeSession, entry.sql);
    }

    function outcome(status: string, durationMs: int, rows: int): string {
        if (status === "cancelled")
            return qsTr("cancelled");
        const parts = [];
        if (status === "ok" && rows >= 0)
            parts.push(qsTr("%n row(s)", "", rows));
        if (durationMs >= 0)
            parts.push(qsTr("%1 ms").arg(durationMs));
        return parts.join(" · ");
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        RowLayout {
            Layout.fillWidth: true
            Layout.preferredHeight: Theme.size.toolbar
            Layout.leftMargin: Theme.space.s
            Layout.rightMargin: Theme.space.s
            spacing: Theme.space.xs
            enabled: History.available

            TextField {
                objectName: "historySearch"
                Layout.preferredWidth: 260
                placeholderText: qsTr("Search history")
                text: History.search
                onTextChanged: History.search = text
            }

            Button {
                objectName: "historyThisSession"
                small: true
                variant: "ghost"
                checkable: true
                text: qsTr("This session")
                enabled: Sessions.activeSession !== ""
                checked: History.sessionId !== ""
                onToggled: History.sessionId = checked ? Sessions.activeSession : ""
                ToolTip.text: Sessions.activeInfo.name ?? ""
            }

            Button {
                small: true
                variant: "ghost"
                checkable: true
                text: qsTr("Errors only")
                checked: History.errorsOnly
                onToggled: History.errorsOnly = checked
            }

            Item {
                Layout.fillWidth: true
            }

            Label {
                text: History.count >= 500 ? qsTr("newest 500") : qsTr("%n statement(s)", "",
                                                                       History.count)
                font: Theme.font.uiSmall
                color: Theme.color.textMuted
            }

            ToolButton {
                icon.name: "trash"
                enabled: History.count > 0 && History.search === "" && History.sessionId === "" &&
                         !History.errorsOnly
                ToolTip.text: qsTr("Clear history…")
                onClicked: clearDialog.open()
            }
        }

        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: 1
            color: Theme.color.borderSubtle
        }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true

            ListView {
                id: list

                objectName: "historyList"
                anchors.fill: parent
                clip: true
                model: History
                currentIndex: -1
                boundsBehavior: Flickable.StopAtBounds
                ScrollBar.vertical: ScrollBar {}

                delegate: ItemDelegate {
                    id: row

                    required property int index
                    required property string time
                    required property string sessionName
                    required property string sqlLine
                    required property string status
                    required property string error
                    required property int durationMs
                    required property int rows
                    required property int runCount
                    required property string source

                    width: ListView.view.width
                    height: Theme.size.row
                    highlighted: ListView.isCurrentItem
                    onClicked: list.currentIndex = index
                    onDoubleClicked: root.openEntry(index)

                    ToolTip.visible: hover.hovered && (row.error !== "" || sqlLabel.truncated)
                    ToolTip.delay: 700
                    ToolTip.text: row.error !== "" ? row.error : row.sqlLine

                    HoverHandler {
                        id: hover
                    }

                    TapHandler {
                        acceptedButtons: Qt.RightButton
                        onTapped: point => {
                            list.currentIndex = row.index;
                            entryMenu.row = row.index;
                            entryMenu.popup(row, point.position);
                        }
                    }

                    contentItem: RowLayout {
                        spacing: Theme.space.s

                        Label {
                            text: row.time
                            font: Theme.font.uiSmall
                            color: Theme.color.textMuted
                            Layout.preferredWidth: 104
                        }

                        Item {
                            Layout.preferredWidth: Theme.size.iconSmall
                            Layout.preferredHeight: Theme.size.iconSmall

                            OwlIcon {
                                anchors.centerIn: parent
                                visible: row.status === "error"
                                name: "alert-circle"
                                size: Theme.size.iconSmall
                                color: Theme.color.danger
                            }
                        }

                        Label {
                            text: row.sessionName
                            font: Theme.font.uiSmall
                            color: Theme.color.textSecondary
                            elide: Text.ElideRight
                            Layout.preferredWidth: 110
                        }

                        // A statement a feature plugin ran for the user: its name.
                        Label {
                            visible: row.source !== ""
                            text: row.source
                            font: Theme.font.uiSmall
                            color: Theme.color.accentText
                            ToolTip.visible: sourceHover.hovered
                            ToolTip.text: qsTr("Run by the %1 plugin").arg(row.source)

                            HoverHandler {
                                id: sourceHover
                            }
                        }

                        Label {
                            id: sqlLabel

                            Layout.fillWidth: true
                            text: row.sqlLine
                            font: Theme.font.code
                            color: row.status === "error" ? Theme.color.danger :
                                                            Theme.color.textPrimary
                            elide: Text.ElideRight
                            maximumLineCount: 1
                        }

                        Label {
                            visible: row.runCount > 1
                            text: "×" + row.runCount
                            font: Theme.font.uiSmall
                            color: Theme.color.accentText
                            ToolTip.text: qsTr("Run %n time(s) in a row", "", row.runCount)
                        }

                        Label {
                            text: root.outcome(row.status, row.durationMs, row.rows)
                            font: Theme.font.uiSmall
                            color: Theme.color.textMuted
                            horizontalAlignment: Text.AlignRight
                        }
                    }
                }
            }

            EmptyState {
                anchors.fill: parent
                visible: History.count === 0
                iconName: "history"
                title: !History.available ? qsTr("History is off") : History.search !== ""
                                            || History.sessionId !== "" || History.errorsOnly ? qsTr(
                                                                                                    "Nothing matches") :
                                                                                                qsTr("No history yet")
                text: !History.available ? qsTr("history.db could not be opened; see the log.") :
                                           qsTr("Queries you run are kept here and can be searched.")
            }
        }
    }

    Menu {
        id: entryMenu

        property int row: -1

        MenuItem {
            text: qsTr("Copy")
            icon.name: "copy"
            onTriggered: History.copySql(entryMenu.row)
        }
        MenuItem {
            text: qsTr("Open in New Query Tab")
            icon.name: "terminal-2"
            onTriggered: root.openEntry(entryMenu.row)
        }
        MenuSeparator {}
        MenuItem {
            text: qsTr("Delete from History")
            icon.name: "trash"
            onTriggered: History.remove(entryMenu.row)
        }
    }

    ConfirmDialog {
        id: clearDialog

        title: qsTr("Clear History")
        text: qsTr("Delete every statement in the query history? This cannot be undone.")
        confirmText: qsTr("Clear")
        onConfirmed: History.clear()
    }
}
