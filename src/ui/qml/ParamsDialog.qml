// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import OwlSql.Style
import OwlSql.Theme

// Values for the placeholders of a run (driver-api.md §6.4, decision 052): one row per distinct
// placeholder, text or NULL. They are bound as parameters, never pasted into the SQL; the
// server converts the text like a literal.
Dialog {
    id: root

    // [{ key, label }] from QueryRunner.placeholders().
    property var placeholders: []
    // { key: { value, isNull } } — remembered values in, the answers out.
    property var values: ({})

    signal confirmed(var values)

    function ask(placeholders: var, remembered: var) {
        root.placeholders = placeholders;
        root.values = remembered ?? {};
        open();
    }

    title: qsTr("Parameters")
    modal: true
    width: 460
    standardButtons: Dialog.Ok | Dialog.Cancel
    onOpened: Qt.callLater(() => {
        const first = rows.itemAt(0) as ParamRow;
        first?.focusValue();
    })
    onAccepted: {
        const answers = {};
        for (let i = 0; i < rows.count; ++i) {
            const row = rows.itemAt(i) as ParamRow;
            answers[row.key] = {
                value: row.value,
                isNull: row.isNull
            };
        }
        root.confirmed(answers);
    }

    component ParamRow: RowLayout {
        id: paramRow

        required property var modelData
        readonly property string key: modelData.key
        property alias value: valueField.text
        property alias isNull: nullBox.checked

        function focusValue() {
            valueField.forceActiveFocus();
        }

        width: parent.width
        spacing: Theme.space.s

        Label {
            text: paramRow.modelData.label
            font: Theme.font.code
            Layout.preferredWidth: 120
            elide: Text.ElideRight
        }

        TextField {
            id: valueField

            objectName: "paramValue"
            Layout.fillWidth: true
            enabled: !nullBox.checked
            font: Theme.font.code
            text: root.values[paramRow.key]?.value ?? ""
            placeholderText: qsTr("Value")
            Accessible.name: paramRow.modelData.label
            onAccepted: root.accept()
        }

        CheckBox {
            id: nullBox

            text: "NULL"
            checked: root.values[paramRow.key]?.isNull ?? false
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: Theme.space.s

        Label {
            Layout.fillWidth: true
            text: qsTr("Values are sent as parameters; the server reads them like literals.")
            font: Theme.font.uiSmall
            color: Theme.color.textMuted
            wrapMode: Text.Wrap
        }

        Repeater {
            id: rows

            model: root.placeholders

            delegate: ParamRow {}
        }
    }
}
