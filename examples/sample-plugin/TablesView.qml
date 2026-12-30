// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import OwlSql.Style
import OwlSql.Theme

// The sample plugin's workspace tab: the tables of a schema or database, with their column and
// index counts. A restored tab reads only when asked (it would connect the session).
Rectangle {
    id: root

    // The plugin's TablesModel: where, busy, message, tables [{name, kind, columns, indexes}],
    // load().
    required property var model

    color: Theme.color.bgCanvas

    ColumnLayout {
        anchors.fill: parent
        anchors.margins: Theme.space.m
        spacing: Theme.space.s

        RowLayout {
            Layout.fillWidth: true
            spacing: Theme.space.m

            Label {
                Layout.fillWidth: true
                text: root.model?.where ?? ""
                font: Theme.font.heading
                elide: Text.ElideRight
            }

            Button {
                objectName: "sampleTablesLoad"
                text: (root.model?.tables.length ?? 0) > 0 ? qsTr("Reload") : qsTr("Read Tables")
                enabled: !(root.model?.busy ?? true)
                onClicked: root.model.load()
            }
        }

        Label {
            objectName: "sampleTablesMessage"
            Layout.fillWidth: true
            visible: text !== ""
            text: root.model?.message ?? ""
            color: Theme.color.textSecondary
            wrapMode: Text.Wrap
        }

        ListView {
            objectName: "sampleTablesList"
            Layout.fillWidth: true
            Layout.fillHeight: true
            clip: true
            model: root.model?.tables ?? []

            delegate: RowLayout {
                id: row

                required property var modelData

                width: ListView.view.width
                spacing: Theme.space.m

                Label {
                    Layout.preferredWidth: 280
                    text: row.modelData.name
                    font: Theme.font.code
                    elide: Text.ElideRight
                }

                Label {
                    Layout.fillWidth: true
                    text: qsTr("%1 · %2 columns · %3 indexes").arg(row.modelData.kind).arg(
                              row.modelData.columns).arg(row.modelData.indexes)
                    color: Theme.color.textSecondary
                    elide: Text.ElideRight
                }
            }
        }
    }
}
