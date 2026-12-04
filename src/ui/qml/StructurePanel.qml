// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import OwlSql.Style
import OwlSql.Theme

// The side panel of a structure tab's key, foreign key or check (decision 214): one editor per
// field of `fields` — [{ field, label, kind: "text" | "code" | "area" | "check" | "combo",
// options (combo), enabled, placeholder, value (shown instead of item[field]) }]. A text field
// commits when editing finishes, to the row it was opened on (the selection may have moved).
ScrollView {
    id: root

    property var item: null
    property int row: -1
    property var fields: []
    property string title
    // Shown under the fields (why something can't be edited, what goes with a column…).
    property string note

    signal edited(int row, string field, var value)
    signal revertRequested(int row)

    function display(spec: var): string {
        const value = spec.value !== undefined ? spec.value : root.item?.[spec.field];
        return Array.isArray(value) ? value.join(", ") : String(value ?? "");
    }

    function commit(row: int, spec: var, value: var) {
        if (row >= 0 && value !== root.display(spec))
            root.edited(row, spec.field, value);
    }

    visible: item !== null
    contentWidth: availableWidth

    ColumnLayout {
        width: root.availableWidth
        spacing: Theme.space.s

        Item {
            implicitHeight: Theme.space.xs
        }

        Label {
            Layout.leftMargin: Theme.space.m
            text: root.title
            font: Theme.font.uiSmall
            color: Theme.color.textMuted
        }

        Repeater {
            model: root.fields

            delegate: ColumnLayout {
                id: fieldItem

                required property var modelData

                readonly property bool editable: (modelData.enabled ?? true) && root.item?.state
                                                 !== "removed"

                Layout.fillWidth: true
                Layout.leftMargin: Theme.space.m
                Layout.rightMargin: Theme.space.m
                spacing: Theme.space.xxs

                Label {
                    visible: fieldItem.modelData.kind !== "check"
                    text: fieldItem.modelData.label
                }

                TextField {
                    property int row: -1

                    objectName: "panel_" + fieldItem.modelData.field
                    Layout.fillWidth: true
                    visible: fieldItem.modelData.kind === "text" || fieldItem.modelData.kind
                             === "code"
                    enabled: fieldItem.editable
                    font: fieldItem.modelData.kind === "code" ? Theme.font.code : Theme.font.ui
                    placeholderText: fieldItem.modelData.placeholder ?? ""
                    text: root.display(fieldItem.modelData)
                    onActiveFocusChanged: if (activeFocus)
                                              row = root.row
                    onEditingFinished: root.commit(row, fieldItem.modelData, text)
                }

                ScrollView {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 96
                    visible: fieldItem.modelData.kind === "area"

                    TextArea {
                        property int row: -1

                        objectName: "panel_" + fieldItem.modelData.field
                        enabled: fieldItem.editable
                        font: Theme.font.code
                        wrapMode: TextEdit.Wrap
                        placeholderText: fieldItem.modelData.placeholder ?? ""
                        text: root.display(fieldItem.modelData)
                        onActiveFocusChanged: {
                            if (activeFocus)
                                row = root.row;
                            else
                                root.commit(row, fieldItem.modelData, text);
                        }
                    }
                }

                CheckBox {
                    objectName: "panel_" + fieldItem.modelData.field
                    visible: fieldItem.modelData.kind === "check"
                    enabled: fieldItem.editable
                    text: fieldItem.modelData.label
                    checked: root.item?.[fieldItem.modelData.field] ?? false
                    onToggled: root.edited(root.row, fieldItem.modelData.field, checked)
                }

                ComboBox {
                    objectName: "panel_" + fieldItem.modelData.field
                    Layout.fillWidth: true
                    visible: fieldItem.modelData.kind === "combo"
                    enabled: fieldItem.editable
                    model: fieldItem.modelData.options ?? []
                    currentIndex: Math.max(0, (fieldItem.modelData.options ?? []).indexOf(root.display(
                                                                                              fieldItem.modelData)))
                    onActivated: index => root.edited(root.row, fieldItem.modelData.field,
                                                      fieldItem.modelData.options[index])
                }
            }
        }

        Label {
            Layout.fillWidth: true
            Layout.leftMargin: Theme.space.m
            Layout.rightMargin: Theme.space.m
            visible: text !== ""
            wrapMode: Text.Wrap
            font: Theme.font.uiSmall
            color: Theme.color.textMuted
            text: root.note
        }

        Button {
            objectName: "panelRevert"
            Layout.leftMargin: Theme.space.m
            small: true
            visible: (root.item?.state ?? "") !== ""
            text: root.item?.state === "new" ? qsTr("Remove") : qsTr("Revert")
            onClicked: root.revertRequested(root.row)
        }
    }
}
