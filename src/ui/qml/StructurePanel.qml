// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// The side panel of a structure tab's column, key, foreign key or check (decisions 214, 217): one
// editor per field of `fields` — [{ field, label, kind, name (objectName; "panel_<field>" by
// default), enabled, visible, placeholder, value (shown instead of item[field]), options (combo),
// choices (choice, chips) }]. Kinds:
//   text, code   one line (code: monospace)
//   sql          SQL, highlighted for `language`; Enter takes it, Shift+Enter adds a line
//   choice       one line with choices to pick from, or typed (ChoiceField)
//   chips        an ordered list of columns (ColumnChips); edited at once
//   check, combo edited at once
// Typed fields are taken with Enter, OK, or when they lose focus, for the row they were opened
// on (the selection may have moved).
ScrollView {
    id: root

    property var item: null
    property int row: -1
    property var fields: []
    property string title
    // Shown under the fields (why something can't be edited, what goes with a column…).
    property string note
    // "sql:<driver>" for the highlighter.
    property string language: "sql"
    property string revertText: root.item?.state === "new" ? qsTr("Remove") : qsTr("Revert")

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

    // OK: every typed field is taken as it stands.
    function commitAll() {
        for (let i = 0; i < editors.count; ++i)
            (editors.itemAt(i) as FieldEditor)?.flush();
    }

    component FieldEditor: ColumnLayout {
        id: fieldItem

        required property var modelData

        readonly property string kind: modelData.kind
        readonly property bool editable: (modelData.enabled ?? true) && root.item?.state
                                         !== "removed"
        readonly property string editorName: modelData.name ?? "panel_" + modelData.field
        // The row the typed text belongs to: where the panel was when editing started.
        property int row: -1

        function flush() {
            const r = fieldItem.row >= 0 ? fieldItem.row : root.row;
            if (fieldItem.kind === "text" || fieldItem.kind === "code")
                root.commit(r, fieldItem.modelData, textField.text);
            else if (fieldItem.kind === "sql")
                root.commit(r, fieldItem.modelData, sqlArea.text);
            else if (fieldItem.kind === "choice")
                root.commit(r, fieldItem.modelData, choiceField.text);
        }

        function started(focused: bool) {
            if (focused)
                fieldItem.row = root.row;
            else
                fieldItem.flush();
        }

        Layout.fillWidth: true
        Layout.leftMargin: Theme.space.m
        Layout.rightMargin: Theme.space.m
        visible: modelData.visible ?? true
        spacing: Theme.space.xxs

        Label {
            visible: fieldItem.kind !== "check"
            text: fieldItem.modelData.label
        }

        TextField {
            id: textField

            objectName: visible ? fieldItem.editorName : ""
            Layout.fillWidth: true
            visible: fieldItem.kind === "text" || fieldItem.kind === "code"
            enabled: fieldItem.editable
            font: fieldItem.kind === "code" ? Theme.font.code : Theme.font.ui
            placeholderText: fieldItem.modelData.placeholder ?? ""
            text: root.display(fieldItem.modelData)
            onActiveFocusChanged: fieldItem.started(activeFocus)
            onAccepted: fieldItem.flush()
        }

        ChoiceField {
            id: choiceField

            objectName: visible ? fieldItem.editorName : ""
            Layout.fillWidth: true
            visible: fieldItem.kind === "choice"
            enabled: fieldItem.editable
            font: Theme.font.code
            placeholderText: fieldItem.modelData.placeholder ?? ""
            choices: fieldItem.modelData.choices ?? []
            text: root.display(fieldItem.modelData)
            onEditingStarted: fieldItem.row = root.row
            onAccepted: fieldItem.flush()
        }

        // SQL: a few lines, growing with the text.
        ScrollView {
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(Math.max(sqlArea.implicitHeight, Theme.size.control),
                                             160)
            visible: fieldItem.kind === "sql"

            TextArea {
                id: sqlArea

                objectName: visible ? fieldItem.editorName : ""
                enabled: fieldItem.editable
                font: Theme.font.code
                wrapMode: TextEdit.Wrap
                placeholderText: fieldItem.modelData.placeholder ?? ""
                text: root.display(fieldItem.modelData)
                onActiveFocusChanged: fieldItem.started(activeFocus)
                Keys.onReturnPressed: event => {
                    if (event.modifiers & Qt.ShiftModifier)
                        event.accepted = false;
                    else
                        fieldItem.flush();
                }
                Keys.onEnterPressed: event => {
                    if (event.modifiers & Qt.ShiftModifier)
                        event.accepted = false;
                    else
                        fieldItem.flush();
                }
            }
        }

        CodeHighlighter {
            textDocument: sqlArea.textDocument
            language: fieldItem.kind === "sql" ? root.language : ""
            dark: Theme.dark
        }

        ColumnChips {
            objectName: visible ? fieldItem.editorName : ""
            Layout.fillWidth: true
            visible: fieldItem.kind === "chips"
            editable: fieldItem.editable
            placeholderText: fieldItem.modelData.placeholder ?? qsTr("Add a column…")
            value: fieldItem.kind === "chips" ? (root.item?.[fieldItem.modelData.field] ?? []) : []
            choices: fieldItem.modelData.choices ?? []
            onEdited: list => root.edited(root.row, fieldItem.modelData.field, list)
        }

        CheckBox {
            objectName: visible ? fieldItem.editorName : ""
            visible: fieldItem.kind === "check"
            enabled: fieldItem.editable
            text: fieldItem.modelData.label
            checked: root.item?.[fieldItem.modelData.field] ?? false
            onToggled: root.edited(root.row, fieldItem.modelData.field, checked)
        }

        ComboBox {
            objectName: visible ? fieldItem.editorName : ""
            Layout.fillWidth: true
            visible: fieldItem.kind === "combo"
            enabled: fieldItem.editable
            model: fieldItem.modelData.options ?? []
            currentIndex: Math.max(0, (fieldItem.modelData.options ?? []).indexOf(root.display(
                                                                                      fieldItem.modelData)))
            onActivated: index => root.edited(root.row, fieldItem.modelData.field,
                                              fieldItem.modelData.options[index])
        }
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
            id: editors

            model: root.fields

            delegate: FieldEditor {}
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

        RowLayout {
            Layout.leftMargin: Theme.space.m
            Layout.rightMargin: Theme.space.m
            spacing: Theme.space.s

            Button {
                objectName: "panelOk"
                small: true
                variant: "primary"
                visible: root.item?.state !== "removed"
                text: qsTr("OK")
                ToolTip.text: qsTr("Take what is typed (Enter in a field does too)")
                onClicked: root.commitAll()
            }

            Button {
                objectName: "panelRevert"
                small: true
                visible: (root.item?.state ?? "") !== ""
                text: root.revertText
                onClicked: root.revertRequested(root.row)
            }
        }

        Item {
            implicitHeight: Theme.space.s
        }
    }
}
