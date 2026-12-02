// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// A table or view opened from the object tree (roadmap 1.11a): its rows page by page
// (specs/data-grid.md §2), with a pager, the row count and selection stats in the footer.
Rectangle {
    id: root

    required property string sessionId
    required property var path

    function formatCount(n: real): string {
        return Number(n).toLocaleString(Qt.locale(), "f", 0);
    }

    color: Theme.color.bgCanvas

    TableBrowser {
        id: browser

        sessionId: root.sessionId
        path: root.path
        pageSize: Math.max(1, Settings.value("grid.pageSize"))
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
                    icon.name: browser.loading ? "player-stop" : "refresh"
                    ToolTip.text: browser.loading ? qsTr("Cancel") : qsTr("Reload")
                    onClicked: browser.loading ? browser.cancel() : browser.reload()
                }

                Label {
                    Layout.fillWidth: true
                    text: browser.sql
                    font: Theme.font.code
                    color: Theme.color.textMuted
                    elide: Text.ElideRight
                }

                BusyIndicator {
                    visible: browser.loading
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

        // Inline error (a failed page keeps the previous rows).
        Rectangle {
            Layout.fillWidth: true
            Layout.preferredHeight: Math.max(errorText.implicitHeight, Theme.size.controlSmall) + 2
                                    * Theme.space.xs
            visible: browser.error !== "" && grid.model.columnCount > 0
            color: Theme.color.dangerSubtle

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: Theme.space.s
                anchors.rightMargin: Theme.space.s
                spacing: Theme.space.s

                Label {
                    id: errorText

                    Layout.fillWidth: true
                    text: browser.error
                    color: Theme.color.danger
                    wrapMode: Text.Wrap
                }

                Button {
                    text: browser.connected ? qsTr("Retry") : qsTr("Connect")
                    small: true
                    onClicked: browser.connected ? browser.reload() : Sessions.open(root.sessionId)
                }
            }
        }

        Item {
            Layout.fillWidth: true
            Layout.fillHeight: true

            DataGrid {
                id: grid

                anchors.fill: parent
                model: browser.model
                visible: browser.model.columnCount > 0
            }

            EmptyState {
                anchors.fill: parent
                visible: browser.model.columnCount === 0 && !browser.loading
                iconName: browser.error === "" ? "table" : "alert-circle"
                title: !browser.connected ? qsTr("Not connected") : browser.error !== "" ? qsTr(
                                                                                               "Could not load the rows") :
                                                                                           qsTr("No columns")
                text: !browser.connected ? qsTr("Connect the session to see the rows.") :
                                           browser.error
                actionText: !browser.connected ? qsTr("Connect") : browser.error !== "" ? qsTr(
                                                                                              "Retry") :
                                                                                          ""
                onActionTriggered: browser.connected ? browser.reload() : Sessions.open(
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
                    enabled: browser.offset > 0 && !browser.loading
                    ToolTip.text: qsTr("Previous page")
                    onClicked: browser.previousPage()
                }

                Label {
                    objectName: "pagerText"
                    text: {
                        const rows = browser.model.rowCount;
                        const range = rows === 0 ? qsTr("No rows") : qsTr("%1–%2").arg(root.formatCount(
                                                                                           browser.offset
                                                                                           + 1)).arg(
                                                       root.formatCount(browser.offset + rows));
                        if (rows === 0 && browser.totalExact)
                            return range;
                        if (browser.totalRows < 0)
                            return qsTr("%1 of ?").arg(range);
                        return qsTr("%1 of %2%3").arg(range).arg(browser.totalExact ? "" : "~").arg(
                                    root.formatCount(browser.totalRows));
                    }
                    font: Theme.font.uiSmall
                    color: Theme.color.textSecondary
                }

                ToolButton {
                    icon.name: "chevron-right"
                    enabled: browser.hasMore && !browser.loading
                    ToolTip.text: qsTr("Next page")
                    onClicked: browser.nextPage()
                }

                Button {
                    visible: !browser.totalExact
                    text: browser.counting ? qsTr("Counting…") : qsTr("Count rows")
                    small: true
                    variant: "ghost"
                    enabled: !browser.counting
                    onClicked: browser.countRows()
                }

                Label {
                    visible: !browser.loading && browser.model.columnCount > 0
                    text: qsTr("%1 ms").arg(browser.elapsedMs)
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
}
