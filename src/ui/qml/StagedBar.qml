// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Layouts
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// Staged grid edits (specs/data-grid.md §5.2): how many, undo / redo, Preview SQL, Discard and
// Apply; or why the last Apply failed. Shared by object tabs and query results.
Rectangle {
    id: root

    required property ResultModel model
    property bool applying
    property string applyError
    // A passing message from the grid (paste results).
    property string notice
    readonly property int changeCount: model ? model.changeCount : 0

    signal applyRequested
    signal discardRequested
    signal previewRequested

    objectName: "stagedBar"
    implicitHeight: Math.max(stagedRow.implicitHeight, Theme.size.toolbar)
    visible: changeCount > 0 || applyError !== "" || notice !== ""
    color: applyError !== "" ? Theme.color.dangerSubtle : Theme.color.warningSubtle

    RowLayout {
        id: stagedRow

        anchors.fill: parent
        anchors.leftMargin: Theme.space.s
        anchors.rightMargin: Theme.space.s
        spacing: Theme.space.s

        OwlIcon {
            name: root.applyError !== "" ? "alert-circle" : "pencil"
            size: Theme.size.iconSmall
            color: root.applyError !== "" ? Theme.color.danger : Theme.color.warning
        }

        Label {
            objectName: "stagedText"
            Layout.fillWidth: true
            text: {
                if (root.applyError !== "")
                    return qsTr("Apply failed: %1").arg(root.applyError);
                const staged = root.changeCount > 0 ? qsTr("%n change(s) staged", "",
                                                           root.changeCount) : "";
                return [staged, root.notice].filter(t => t !== "").join(" · ");
            }
            color: root.applyError !== "" ? Theme.color.danger : Theme.color.textPrimary
            wrapMode: Text.Wrap
            maximumLineCount: 3
            elide: Text.ElideRight
        }

        BusyIndicator {
            visible: root.applying
            running: visible
            Layout.preferredWidth: Theme.size.iconSmall
            Layout.preferredHeight: Theme.size.iconSmall
        }

        ToolButton {
            icon.name: "arrow-back-up"
            enabled: root.model !== null && root.model.canUndo && !root.applying
            ToolTip.text: qsTr("Undo (Ctrl+Z)")
            onClicked: root.model.undo()
        }

        ToolButton {
            icon.name: "arrow-forward-up"
            enabled: root.model !== null && root.model.canRedo && !root.applying
            ToolTip.text: qsTr("Redo (Ctrl+Shift+Z)")
            onClicked: root.model.redo()
        }

        Button {
            objectName: "previewChanges"
            text: qsTr("Preview SQL")
            small: true
            variant: "ghost"
            enabled: root.changeCount > 0
            onClicked: root.previewRequested()
        }

        Button {
            objectName: "discardChanges"
            text: qsTr("Discard")
            small: true
            enabled: root.changeCount > 0 && !root.applying
            onClicked: root.discardRequested()
        }

        Button {
            objectName: "applyChanges"
            text: qsTr("Apply")
            small: true
            variant: "primary"
            enabled: root.changeCount > 0 && !root.applying
            ToolTip.visible: hovered
            ToolTip.delay: 500
            ToolTip.text: qsTr("Run the changes in one transaction (Ctrl+S)")
            onClicked: root.applyRequested()
        }
    }
}
