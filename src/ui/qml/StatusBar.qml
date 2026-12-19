// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// Session · transaction · metrics · cursor (decision 067). The session slot shows the active
// session (M1.9b), the transaction slot the current query tab's transaction (decision 211).
Rectangle {
    id: root

    property var queryTab: null // the current query tab, if any
    property ExportDialog exporter: null // its running or finished export, if any

    implicitHeight: Theme.size.statusBar
    color: Theme.color.bgSunken

    Rectangle {
        width: parent.width
        height: 1
        color: Theme.color.borderDefault
    }

    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: Theme.space.m
        anchors.rightMargin: Theme.space.xs
        spacing: Theme.space.l

        RowLayout {
            id: sessionSlot

            readonly property var info: Sessions.activeInfo
            readonly property bool active: info.id !== undefined

            spacing: Theme.space.s

            SafetyBadge {
                visible: sessionSlot.active && sessionSlot.info.level === "prod"
                level: "prod"
            }

            ServerIcon {
                tag: sessionSlot.active ? sessionSlot.info.tag : ""
            }

            Label {
                Layout.maximumWidth: 420
                elide: Text.ElideRight
                font: Theme.font.uiSmall
                color: sessionSlot.info.state === "failed" ? Theme.color.danger :
                                                             Theme.color.textSecondary
                text: {
                    const i = sessionSlot.info;
                    const name = i.name ?? "";
                    if (!sessionSlot.active)
                        return qsTr("Not connected");
                    switch (i.state ?? "") {
                    case "connected":
                        return qsTr("%1 · %2 %3").arg(name).arg(i.product ?? "").arg(i.version
                                                                                     ?? "");
                    case "connecting":
                        return qsTr("%1 · connecting…").arg(name);
                    case "needsPassword":
                        return qsTr("%1 · waiting for the password").arg(name);
                    case "needsHostKey":
                        return qsTr("%1 · waiting for the SSH host key to be trusted").arg(name);
                    case "failed":
                        return qsTr("%1 · %2").arg(name).arg(i.error ?? "");
                    default:
                        return name;
                    }
                }
                // The error, or the SSH server a tunneled session goes through.
                ToolTip.visible: hoverHandler.hovered && ToolTip.text !== ""
                ToolTip.text: {
                    const i = sessionSlot.info;
                    if (i.state === "failed")
                        return i.error ?? "";
                    if (sessionSlot.active && (i.via ?? "") !== "")
                        return qsTr("Through the SSH server %1").arg(i.via);
                    return "";
                }

                HoverHandler {
                    id: hoverHandler
                }
            }
        }

        // Auto-commit toggle; with a transaction open: its statements, Commit and Rollback.
        RowLayout {
            id: txSlot

            readonly property var tab: root.queryTab
            readonly property string tx: tab?.txState ?? "idle"

            objectName: "transactionSlot"
            visible: tab !== null && tab.connected
            spacing: Theme.space.xs

            Button {
                objectName: "autocommitToggle"
                visible: txSlot.tx === "idle"
                small: true
                variant: "ghost"
                text: txSlot.tab?.autocommit ?? true ? qsTr("Auto-commit") : qsTr("Manual commit")
                ToolTip.visible: hovered
                ToolTip.text: txSlot.tab?.autocommit ?? true ? qsTr(
                                                                   "Each statement commits on its own. Click for manual commit.") :
                                                               qsTr("Statements open a transaction that waits for Commit. Click for auto-commit.")
                onClicked: txSlot.tab.setAutocommit(!txSlot.tab.autocommit)
            }

            Label {
                objectName: "transactionState"
                visible: txSlot.tx !== "idle"
                font: Theme.font.uiSmall
                color: txSlot.tx === "failed" || (txSlot.tab?.txIdleWarning ?? false)
                       ? Theme.color.danger : Theme.color.warning
                text: txSlot.tx === "failed" ? qsTr("Transaction failed") : qsTr(
                                                   "Transaction open · %n statement(s)", "",
                                                   txSlot.tab?.txStatements ?? 0)
                ToolTip.visible: txHover.hovered
                ToolTip.text: txSlot.tx === "failed" ? qsTr(
                                                           "A statement failed: only Rollback ends the transaction.") :
                                                       (txSlot.tab?.txIdleWarning ?? false) ? qsTr(
                                                                                                  "Open for over 5 minutes without activity: it holds locks on production.") :
                                                                                              qsTr("Changes are visible to other sessions after Commit.")

                HoverHandler {
                    id: txHover
                }
            }

            Button {
                objectName: "commitButton"
                visible: txSlot.tx !== "idle"
                enabled: txSlot.tx === "open"
                small: true
                text: qsTr("Commit")
                onClicked: txSlot.tab.requestCommit()
            }

            Button {
                objectName: "rollbackButton"
                visible: txSlot.tx !== "idle"
                small: true
                variant: "ghost"
                text: qsTr("Rollback")
                onClicked: txSlot.tab.rollback()
            }
        }

        Item {
            Layout.fillWidth: true
        }

        // An export closed while running, or its outcome until it's seen: click for the dialog.
        Button {
            objectName: "exportStatus"
            visible: (root.exporter?.statusText ?? "") !== ""
            small: true
            variant: "ghost"
            icon.name: root.exporter?.busy ? "file-export" : root.exporter?.exportOk ? "check" :
                                                                                       "alert-circle"
            text: root.exporter?.statusText ?? ""
            onClicked: root.exporter.reopen()
        }

        Label {
            text: "OwlSql " + Qt.application.version
            font: Theme.font.uiSmall
            color: Theme.color.textMuted
        }

        ToolButton {
            Layout.preferredHeight: Theme.size.statusBar - 2
            Layout.preferredWidth: Theme.size.statusBar - 2
            padding: Theme.space.xxs
            icon.name: Theme.dark ? "sun" : "moon"
            ToolTip.text: Commands.title("view.toggleTheme")
            onClicked: Commands.trigger("view.toggleTheme")
        }
    }
}
