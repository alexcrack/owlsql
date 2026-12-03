// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// The JSON editor's constructor mode (decision 022, design-system.md §8.5): the document as a
// tree of rows — key, type, value — where members and items are added, removed, renamed,
// retyped and moved. Object keys keep their order and numbers their digits (JsonTreeModel).
// Read-only shows the same tree without the controls.
Item {
    id: root

    property bool readOnly: false
    // A value the model refused (a number that is not one); cleared by the next edit.
    property string notice
    readonly property alias json: document

    // Loads `text`; false (json.error set, the tree unchanged) when it is not JSON.
    function load(text: string): bool {
        if (!document.load(text))
            return false;
        notice = "";
        // Everything open, unless the document is large: then the first two levels.
        tree.expandRecursively(-1, document.nodeCount > 2000 ? 2 : -1);
        tree.contentY = 0;
        return true;
    }

    JsonTreeModel {
        id: document
    }

    Rectangle {
        anchors.fill: parent
        color: Theme.color.bgSunken
        radius: Theme.radius.control
        border.color: Theme.color.borderSubtle
    }

    TreeView {
        id: tree

        objectName: "jsonTree"
        anchors.fill: parent
        anchors.margins: 1
        clip: true
        model: document
        keyNavigationEnabled: false
        pointerNavigationEnabled: false
        boundsBehavior: Flickable.StopAtBounds
        columnWidthProvider: () => tree.width
        ScrollBar.vertical: ScrollBar {}
        Accessible.role: Accessible.Tree
        Accessible.name: qsTr("JSON document")

        onWidthChanged: forceLayout()

        delegate: Item {
            id: node

            // TreeView
            required property TreeView treeView
            required property bool expanded
            required property bool hasChildren
            required property int depth
            required property int row

            // JsonTreeModel
            required property string key
            required property string type
            required property string value
            required property int count
            required property bool keyEditable
            required property bool removable

            readonly property bool container: type === "object" || type === "array"
            readonly property var modelIndex: treeView.index(row, 0)
            readonly property bool editing: !root.readOnly
            // The key column narrows with depth, so types and values line up.
            readonly property int keyWidth: Math.max(80, 200 - depth * Theme.size.treeIndent)

            function add() {
                const added = document.addChild(modelIndex, "string");
                tree.expandToIndex(added);
            }

            implicitWidth: treeView.width
            implicitHeight: Theme.size.controlSmall + Theme.space.xs
            Accessible.role: Accessible.TreeItem
            Accessible.name: key

            Rectangle {
                anchors.fill: parent
                color: hover.hovered ? Theme.color.bgHover : "transparent"
            }

            HoverHandler {
                id: hover
            }

            RowLayout {
                anchors.fill: parent
                anchors.leftMargin: Theme.space.s + node.depth * Theme.size.treeIndent
                anchors.rightMargin: Theme.space.s
                spacing: Theme.space.xs

                Item {
                    Layout.preferredWidth: Theme.size.iconSmall
                    Layout.preferredHeight: Theme.size.iconSmall

                    OwlIcon {
                        anchors.centerIn: parent
                        visible: node.hasChildren
                        name: node.expanded ? "chevron-down" : "chevron-right"
                        size: Theme.size.iconSmall
                        color: Theme.color.textMuted
                    }

                    TapHandler {
                        enabled: node.hasChildren
                        onTapped: node.treeView.toggleExpanded(node.row)
                    }
                }

                // Key: a name inside an object, the position inside an array; the document
                // itself has none.
                TextField {
                    objectName: "jsonKey"
                    visible: node.keyEditable && node.editing
                    text: node.key
                    font: Theme.font.code
                    Layout.preferredWidth: node.keyWidth
                    Layout.preferredHeight: Theme.size.controlSmall
                    Accessible.name: qsTr("Key")
                    onEditingFinished: {
                        if (text !== node.key)
                            document.setKey(node.modelIndex, text);
                    }
                }

                Label {
                    visible: !node.keyEditable || !node.editing
                    text: node.key
                    font: Theme.font.code
                    color: node.keyEditable ? Theme.color.textPrimary : Theme.color.textMuted
                    elide: Text.ElideRight
                    Layout.preferredWidth: node.depth === 0 ? 0 : node.keyWidth
                }

                ComboBox {
                    objectName: "jsonType"
                    visible: node.editing
                    model: ["object", "array", "string", "number", "boolean", "null"]
                    currentIndex: model.indexOf(node.type)
                    font: Theme.font.uiSmall
                    Layout.preferredWidth: 104
                    Layout.preferredHeight: Theme.size.controlSmall
                    Accessible.name: qsTr("Type")
                    onActivated: index => {
                        document.setType(node.modelIndex, model[index]);
                        if (model[index] === "object" || model[index] === "array")
                            node.treeView.expand(node.row);
                    }
                }

                Label {
                    visible: !node.editing
                    text: node.type
                    font: Theme.font.uiSmall
                    color: Theme.color.textMuted
                    Layout.preferredWidth: 64
                }

                TextField {
                    objectName: "jsonValue"
                    visible: node.type === "string" || node.type === "number"
                    readOnly: !node.editing
                    text: node.value
                    font: Theme.font.code
                    color: node.type === "number" ? Theme.color.gridReal : Theme.color.gridText
                    Layout.fillWidth: true
                    Layout.preferredHeight: Theme.size.controlSmall
                    Accessible.name: qsTr("Value")
                    onEditingFinished: {
                        if (text === node.value)
                            return;
                        if (document.setValue(node.modelIndex, text)) {
                            root.notice = "";
                        } else {
                            root.notice = qsTr("Not a JSON number: %1").arg(text);
                            text = node.value;
                        }
                    }
                }

                CheckBox {
                    objectName: "jsonBool"
                    visible: node.type === "boolean"
                    enabled: node.editing
                    checked: node.value === "true"
                    text: node.value
                    Layout.fillWidth: true
                    onToggled: document.setValue(node.modelIndex, checked ? "true" : "false")
                }

                Label {
                    visible: node.type === "null" || node.container
                    text: node.type === "null" ? "null" : node.type === "object" ? qsTr("{%n key(s)}",
                                                                                        "", node.count) :
                                                                                   qsTr("[%n item(s)]",
                                                                                        "", node.count)
                    font: Theme.font.code
                    color: Theme.color.textMuted
                    Layout.fillWidth: true
                }

                ToolButton {
                    objectName: "jsonAdd"
                    visible: node.container && node.editing
                    icon.name: "plus"
                    Layout.preferredHeight: Theme.size.controlSmall
                    Layout.preferredWidth: Theme.size.controlSmall
                    ToolTip.text: node.type === "object" ? qsTr("Add a key") : qsTr("Add an item")
                    onClicked: node.add()
                }

                ToolButton {
                    visible: node.removable && node.editing
                    icon.name: "chevron-up"
                    Layout.preferredHeight: Theme.size.controlSmall
                    Layout.preferredWidth: Theme.size.controlSmall
                    ToolTip.text: qsTr("Move up")
                    onClicked: document.move(node.modelIndex, -1)
                }

                ToolButton {
                    visible: node.removable && node.editing
                    icon.name: "chevron-down"
                    Layout.preferredHeight: Theme.size.controlSmall
                    Layout.preferredWidth: Theme.size.controlSmall
                    ToolTip.text: qsTr("Move down")
                    onClicked: document.move(node.modelIndex, 1)
                }

                ToolButton {
                    objectName: "jsonRemove"
                    visible: node.removable && node.editing
                    icon.name: "trash"
                    Layout.preferredHeight: Theme.size.controlSmall
                    Layout.preferredWidth: Theme.size.controlSmall
                    ToolTip.text: qsTr("Remove")
                    onClicked: document.remove(node.modelIndex)
                }
            }
        }
    }
}
