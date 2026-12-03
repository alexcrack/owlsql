// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// The Log tab of the bottom panel (driver-api.md §8, decision 053): every statement OwlSql sends,
// newest last, with kind filters and a text filter. Follows new entries while scrolled to the
// end. Double-click (or the menu) opens a statement in a new query tab.
Item {
    id: root

    signal openInQueryRequested(string sessionId, string sql)

    function openEntry(row: int) {
        const entry = Log.entry(row);
        if (entry.sessionId !== undefined && entry.kind !== "notice")
            root.openInQueryRequested(entry.sessionId, entry.sql);
    }

    function kindText(kind: string): string {
        switch (kind) {
        case "user":
            return qsTr("user");
        case "browse":
            return qsTr("browse");
        case "internal":
            return qsTr("internal");
        default:
            return qsTr("notice");
        }
    }

    function outcome(status: string, durationMs: int, rows: int, affected: int): string {
        switch (status) {
        case "running":
            return qsTr("running…");
        case "cancelled":
            return qsTr("cancelled");
        case "notice":
        case "warning":
            return "";
        }
        const amount = affected >= 0 ? qsTr("%n affected", "", affected) : rows > 0 ? qsTr("%n row(s)",
                                                                                           "", rows) :
                                                                                      "";
        return (amount !== "" ? amount + " · " : "") + qsTr("%1 ms").arg(durationMs);
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        // Filters.
        RowLayout {
            Layout.fillWidth: true
            Layout.preferredHeight: Theme.size.toolbar
            Layout.leftMargin: Theme.space.s
            Layout.rightMargin: Theme.space.s
            spacing: Theme.space.xs

            FilterChip {
                objectName: "logShowUser"
                text: qsTr("User")
                checked: Log.showUser
                onToggled: Log.showUser = checked
            }
            FilterChip {
                text: qsTr("Browse")
                checked: Log.showBrowse
                onToggled: Log.showBrowse = checked
            }
            FilterChip {
                objectName: "logShowInternal"
                text: qsTr("Internal")
                checked: Log.showInternal
                onToggled: Log.showInternal = checked
            }
            FilterChip {
                text: qsTr("Notices")
                checked: Log.showNotices
                onToggled: Log.showNotices = checked
            }

            Rectangle {
                Layout.preferredWidth: 1
                Layout.preferredHeight: Theme.size.controlSmall - Theme.space.xs
                color: Theme.color.borderDefault
            }

            FilterChip {
                objectName: "logErrorsOnly"
                text: qsTr("Errors only")
                checked: Log.errorsOnly
                onToggled: Log.errorsOnly = checked
            }

            TextField {
                objectName: "logSearch"
                Layout.preferredWidth: 220
                placeholderText: qsTr("Filter")
                text: Log.search
                onTextChanged: Log.search = text
            }

            Item {
                Layout.fillWidth: true
            }

            Label {
                text: Log.count === Log.total ? qsTr("%n statement(s)", "", Log.total) : qsTr(
                                                    "%1 of %2").arg(Log.count).arg(Log.total)
                font: Theme.font.uiSmall
                color: Theme.color.textMuted
            }

            ToolButton {
                icon.name: "trash"
                enabled: Log.total > 0
                ToolTip.text: qsTr("Clear the log")
                onClicked: Log.clear()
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

                // Scrolled to the end: new entries keep it there.
                property bool following: true

                objectName: "logList"
                anchors.fill: parent
                clip: true
                model: Log
                currentIndex: -1
                boundsBehavior: Flickable.StopAtBounds
                ScrollBar.vertical: ScrollBar {}

                onMovementEnded: following = atYEnd
                onCountChanged: if (following)
                                    Qt.callLater(list.positionViewAtEnd)

                delegate: ItemDelegate {
                    id: row

                    required property int index
                    required property string time
                    required property string sessionName
                    required property string kind
                    required property string sqlLine
                    required property string status
                    required property int durationMs
                    required property int rows
                    required property int affected
                    required property string error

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
                            entryMenu.kind = row.kind;
                            entryMenu.popup(row, point.position);
                        }
                    }

                    contentItem: RowLayout {
                        spacing: Theme.space.s

                        Label {
                            text: row.time
                            font: Theme.font.uiSmall
                            color: Theme.color.textMuted
                            Layout.preferredWidth: 78
                        }

                        // Errors, warnings and notices get an icon; the column stays aligned.
                        Item {
                            Layout.preferredWidth: Theme.size.iconSmall
                            Layout.preferredHeight: Theme.size.iconSmall

                            OwlIcon {
                                anchors.centerIn: parent
                                visible: name !== ""
                                name: row.status === "error" || row.status === "warning"
                                      ? "alert-circle" : row.status === "notice" ? "info-circle" :
                                                                                   ""
                                size: Theme.size.iconSmall
                                color: row.status === "error" ? Theme.color.danger : row.status
                                                                === "warning" ? Theme.color.warning :
                                                                                Theme.color.info
                            }
                        }

                        Label {
                            text: root.kindText(row.kind)
                            font: Theme.font.uiTiny
                            color: row.kind === "user" ? Theme.color.accentText :
                                                         Theme.color.textMuted
                            Layout.preferredWidth: 56
                        }

                        Label {
                            text: row.sessionName
                            font: Theme.font.uiSmall
                            color: Theme.color.textSecondary
                            elide: Text.ElideRight
                            Layout.preferredWidth: 110
                        }

                        Label {
                            id: sqlLabel

                            Layout.fillWidth: true
                            text: row.sqlLine
                            font: Theme.font.code
                            color: row.status === "error" ? Theme.color.danger : row.kind === "internal"
                                                            || row.kind === "browse"
                                                            ? Theme.color.textSecondary :
                                                              Theme.color.textPrimary
                            elide: Text.ElideRight
                            maximumLineCount: 1
                        }

                        Label {
                            text: root.outcome(row.status, row.durationMs, row.rows, row.affected)
                            font: Theme.font.uiSmall
                            color: Theme.color.textMuted
                            horizontalAlignment: Text.AlignRight
                        }
                    }
                }
            }

            EmptyState {
                anchors.fill: parent
                visible: Log.count === 0
                iconName: "terminal-2"
                title: Log.total === 0 ? qsTr("No statements yet") : qsTr("Nothing matches")
                text: Log.total === 0 ? qsTr(
                                            "Every statement OwlSql sends to a server is logged here.") :
                                        qsTr("Change the filters to see more.")
            }
        }
    }

    component FilterChip: Button {
        small: true
        variant: "ghost"
        checkable: true
    }

    Menu {
        id: entryMenu

        property int row: -1
        property string kind

        MenuItem {
            text: qsTr("Copy")
            icon.name: "copy"
            onTriggered: Log.copySql(entryMenu.row)
        }
        MenuItem {
            text: qsTr("Open in New Query Tab")
            icon.name: "terminal-2"
            enabled: entryMenu.kind !== "notice"
            onTriggered: root.openEntry(entryMenu.row)
        }
    }
}
