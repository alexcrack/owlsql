// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import OwlSql.Style
import OwlSql.Theme

// The columns of a key, index or foreign key as ordered chips (decision 217): × (or Delete)
// takes one out, dragging one onto another moves it there, Ctrl+Left / Ctrl+Right moves the
// focused one; the field below adds a column from `choices` or whatever is typed (an expression,
// where the engine takes one). Every change is `edited(list)` at once.
//   ColumnChips { value: item.columns; choices: names; onEdited: list => … }
ColumnLayout {
    id: root

    property var value: []
    property var choices: []
    property bool editable: true
    property string placeholderText: qsTr("Add a column…")

    signal edited(var list)

    function moved(from: int, to: int) {
        const list = (root.value ?? []).slice();
        if (from === to || from < 0 || to < 0 || from >= list.length || to >= list.length)
            return;
        list.splice(to, 0, list.splice(from, 1)[0]);
        root.edited(list);
        Qt.callLater(() => (chips.itemAt(to) as Chip)?.forceActiveFocus());
    }

    function removed(index: int) {
        const list = (root.value ?? []).slice();
        list.splice(index, 1);
        root.edited(list);
    }

    component Chip: Item {
        id: chip

        required property string modelData
        required property int index

        implicitWidth: body.implicitWidth
        implicitHeight: body.implicitHeight
        z: drag.active ? 10 : 0
        activeFocusOnTab: root.editable
        Accessible.name: modelData

        Keys.onPressed: event => {
            if (!root.editable)
                return;
            if ((event.modifiers & Qt.ControlModifier) && event.key === Qt.Key_Left) {
                root.moved(chip.index, chip.index - 1);
                event.accepted = true;
            } else if ((event.modifiers & Qt.ControlModifier) && event.key === Qt.Key_Right) {
                root.moved(chip.index, chip.index + 1);
                event.accepted = true;
            } else if (event.key === Qt.Key_Delete || event.key === Qt.Key_Backspace) {
                root.removed(chip.index);
                event.accepted = true;
            }
        }

        DropArea {
            anchors.fill: parent
            onDropped: drop => {
                const source = drop.source as Chip;
                if (source)
                    root.moved(source.index, chip.index);
            }
        }

        Rectangle {
            id: body

            implicitWidth: row.implicitWidth + Theme.space.s + Theme.space.xxs
            implicitHeight: Theme.size.controlSmall
            width: implicitWidth
            height: implicitHeight
            radius: Theme.radius.control
            color: chip.activeFocus ? Theme.color.accentSubtle : Theme.color.bgSunken
            border.color: chip.activeFocus ? Theme.color.accentLine : Theme.color.borderDefault

            Drag.source: chip
            Drag.hotSpot.x: width / 2
            Drag.hotSpot.y: height / 2

            DragHandler {
                id: drag

                enabled: root.editable
                cursorShape: Qt.ClosedHandCursor
                onActiveChanged: {
                    if (active) {
                        body.Drag.active = true;
                    } else {
                        body.Drag.drop();
                        body.Drag.active = false;
                        body.x = 0;
                        body.y = 0;
                    }
                }
            }

            RowLayout {
                id: row

                anchors.left: parent.left
                anchors.leftMargin: Theme.space.s
                anchors.verticalCenter: parent.verticalCenter
                spacing: 0

                Label {
                    text: chip.modelData
                    font: Theme.font.code
                }

                ToolButton {
                    objectName: "chipRemove"
                    visible: root.editable
                    focusPolicy: Qt.NoFocus
                    implicitWidth: Theme.size.controlSmall
                    implicitHeight: Theme.size.controlSmall
                    icon.name: "x"
                    ToolTip.text: qsTr("Remove %1").arg(chip.modelData)
                    onClicked: root.removed(chip.index)
                }
            }
        }
    }

    spacing: Theme.space.xs

    Flow {
        Layout.fillWidth: true
        visible: (root.value ?? []).length > 0
        spacing: Theme.space.xs

        Repeater {
            id: chips

            model: root.value ?? []

            delegate: Chip {}
        }
    }

    ChoiceField {
        objectName: "chipsAdd"
        Layout.fillWidth: true
        visible: root.editable
        font: Theme.font.code
        placeholderText: root.placeholderText
        commitOnFocusOut: false
        clearOnAccept: true
        choices: (root.choices ?? []).filter(c => !(root.value ?? []).includes(c))
        onAccepted: text => {
            const name = text.trim();
            if (name !== "")
                root.edited((root.value ?? []).concat([name]));
        }
    }
}
