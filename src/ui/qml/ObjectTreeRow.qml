// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import OwlSql.Style
import OwlSql.Theme

// One row of the object tree (design-system.md §7): chevron, icon, name, badge. Folders, sessions
// (server icon in the tag colour, level, connection state), catalog objects (system ones muted) and placeholder rows
// ("Loading…", errors).
Item {
    id: root

    // TreeView
    required property TreeView treeView
    required property bool isTreeNode
    required property bool expanded
    required property bool hasChildren
    required property int depth
    required property int row
    required property int column
    required property bool current

    // ObjectTreeModel
    required property string nodeType
    required property string name
    required property string icon
    required property string kind
    required property string badge
    required property string tooltip
    required property bool isSystem
    required property string level
    required property string tag
    required property string sessionState
    required property bool isError
    required property bool isLoading

    readonly property bool isSession: nodeType === "session"
    readonly property bool isMessage: nodeType === "message"

    signal contextMenuRequested(point position)
    signal activated // double-click

    implicitWidth: treeView.width
    implicitHeight: Theme.size.row
    Accessible.role: Accessible.TreeItem
    Accessible.name: name
    Accessible.selected: current

    Rectangle {
        anchors.fill: parent
        anchors.leftMargin: Theme.space.xxs
        anchors.rightMargin: Theme.space.xxs
        radius: Theme.radius.control
        color: root.current ? root.treeView.activeFocus ? Theme.color.bgSelected : Theme.color.bgSelectedInactive :
                                                          hover.hovered ? Theme.color.bgHover :
                                                                          "transparent"
    }

    HoverHandler {
        id: hover
    }

    TapHandler {
        acceptedButtons: Qt.LeftButton
        onDoubleTapped: root.activated()
    }

    TapHandler {
        acceptedButtons: Qt.RightButton
        onTapped: point => root.contextMenuRequested(point.position)
    }

    ToolTip.visible: hover.hovered && (root.tooltip !== "" || nameLabel.truncated)
    ToolTip.delay: 700
    ToolTip.text: root.tooltip !== "" && !root.isMessage ? root.name + "\n" + root.tooltip :
                                                           root.name

    RowLayout {
        anchors.fill: parent
        anchors.leftMargin: Theme.space.s + root.depth * Theme.size.treeIndent
        anchors.rightMargin: Theme.space.s
        spacing: Theme.space.xs

        Item {
            Layout.preferredWidth: Theme.size.iconSmall
            Layout.preferredHeight: Theme.size.iconSmall

            OwlIcon {
                anchors.centerIn: parent
                visible: root.hasChildren
                name: root.expanded ? "chevron-down" : "chevron-right"
                size: Theme.size.iconSmall
                color: Theme.color.textMuted
            }

            TapHandler {
                enabled: root.hasChildren
                onTapped: root.treeView.toggleExpanded(root.row)
            }
        }

        ServerIcon {
            visible: root.isSession
            tag: root.tag !== "" ? root.tag : "green"
        }

        BusyIndicator {
            visible: root.isLoading
            running: visible
            Layout.preferredWidth: Theme.size.iconSmall
            Layout.preferredHeight: Theme.size.iconSmall
        }

        OwlIcon {
            visible: !root.isSession && !root.isLoading && root.icon !== "" || root.isMessage
                     && root.isError
            name: root.isMessage ? "alert-circle" : root.nodeType === "folder" && root.expanded
                                   ? "folder-open" : root.icon
            size: Theme.size.iconSmall
            color: root.isError ? Theme.color.danger : root.isSystem ? Theme.color.textMuted :
                                                                       Theme.color[Theme.objectColorKey(
                                                                                       root.icon)]
                                                                       ?? Theme.color.textSecondary
        }

        Label {
            id: nameLabel

            Layout.fillWidth: true
            text: root.name
            elide: Text.ElideRight
            font.italic: root.isMessage
            font.weight: root.isSession && root.sessionState === "connected" ? Font.DemiBold :
                                                                               Font.Normal
            color: root.isError ? Theme.color.danger : root.isMessage || root.isSystem
                                  ? Theme.color.textMuted : Theme.color.textPrimary
        }

        Label {
            visible: root.badge !== ""
            Layout.maximumWidth: root.width / 3
            text: root.badge
            elide: Text.ElideRight
            font: Theme.font.uiSmall
            color: Theme.color.textMuted
        }

        SafetyBadge {
            visible: root.isSession && root.level !== "" && root.level !== "dev"
            level: root.level !== "" ? root.level : "dev"
        }

        Rectangle {
            visible: root.isSession && (root.sessionState === "connected" || root.sessionState
                                        === "failed")
            Layout.preferredWidth: 6
            Layout.preferredHeight: 6
            radius: 3
            color: root.sessionState === "failed" ? Theme.color.danger : Theme.color.success
            Accessible.ignored: true
        }
    }
}
