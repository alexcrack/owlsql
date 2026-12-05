// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import OwlSql.Style
import OwlSql.Theme

// A text field with choices to pick from (decision 217): typing filters them (names that start
// with the text first), the arrow button lists them all, Up / Down move through the list, Enter
// or a click takes the highlighted one, and anything typed is taken as it is. `accepted(text)`
// when a value is taken: a pick, Enter, or leaving the field (`commitOnFocusOut`).
//   ChoiceField { choices: structure.typeChoices; text: column.type; onAccepted: t => … }
FocusScope {
    id: root

    property var choices: []
    property alias text: field.text
    property alias placeholderText: field.placeholderText
    property alias font: field.font
    property bool commitOnFocusOut: true
    // Empty the field once a value is taken (adding chips).
    property bool clearOnAccept: false
    // The typed text filters the list; opened with the button, the list is whole.
    property bool filtering: false

    readonly property var shown: {
        const all = root.choices ?? [];
        const needle = root.filtering ? field.text.trim().toLowerCase() : "";
        if (needle === "")
            return all;
        const starts = all.filter(c => c.toLowerCase().startsWith(needle));
        const contains = all.filter(c => !c.toLowerCase().startsWith(needle) && c.toLowerCase(
                                             ).includes(needle));
        return starts.concat(contains);
    }

    signal accepted(string text)
    // The field took the focus.
    signal editingStarted

    function take(value: string) {
        popup.close();
        root.filtering = false;
        field.text = value;
        root.accepted(value);
        if (root.clearOnAccept)
            field.clear();
    }

    function openList(filtered: bool) {
        root.filtering = filtered;
        list.currentIndex = -1;
        if (root.shown.length > 0)
            popup.open();
        else
            popup.close();
    }

    implicitWidth: field.implicitWidth
    implicitHeight: field.implicitHeight

    TextField {
        id: field

        anchors.fill: parent
        focus: true
        rightPadding: arrow.width + Theme.space.xs
        onTextEdited: root.openList(true)
        onAccepted: root.take(popup.visible && list.currentIndex >= 0 ? root.shown[list.currentIndex] :
                                                                        text)
        onActiveFocusChanged: {
            if (activeFocus) {
                root.editingStarted();
                return;
            }
            popup.close();
            if (root.commitOnFocusOut)
                root.accepted(text);
        }
        Keys.onDownPressed: {
            if (!popup.visible)
                root.openList(false);
            else
                list.currentIndex = Math.min(list.currentIndex + 1, list.count - 1);
        }
        Keys.onUpPressed: {
            if (popup.visible)
                list.currentIndex = Math.max(list.currentIndex - 1, -1);
        }
        Keys.onEscapePressed: event => {
            if (popup.visible)
                popup.close();
            else
                event.accepted = false;
        }
    }

    ToolButton {
        id: arrow

        anchors.right: parent.right
        anchors.verticalCenter: parent.verticalCenter
        height: parent.height
        width: height
        enabled: field.enabled && (root.choices ?? []).length > 0
        focusPolicy: Qt.NoFocus
        icon.name: "chevron-down"
        onClicked: {
            if (popup.visible) {
                popup.close();
            } else {
                field.forceActiveFocus();
                root.openList(false);
            }
        }
    }

    Popup {
        id: popup

        y: root.height + Theme.space.xxs
        width: root.width
        height: Math.min(list.contentHeight + topPadding + bottomPadding, 260)
        padding: Theme.space.xxs
        focus: false
        closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutsideParent

        contentItem: ListView {
            id: list

            objectName: "choiceList"
            clip: true
            model: root.shown
            currentIndex: -1
            boundsBehavior: Flickable.StopAtBounds
            highlightMoveDuration: 0
            ScrollBar.vertical: ScrollBar {}

            delegate: ItemDelegate {
                required property string modelData
                required property int index

                width: ListView.view.width
                focusPolicy: Qt.NoFocus
                highlighted: ListView.isCurrentItem
                text: modelData
                font: field.font
                onClicked: root.take(modelData)
            }
        }
    }
}
