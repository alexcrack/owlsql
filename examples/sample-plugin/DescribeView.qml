// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Layouts
import OwlSql.Style
import OwlSql.Theme

// The sample plugin's result tab: the columns a statement returns. OwlSql.Theme and OwlSql.Style
// come from the app, by name (docs/specs/plugins.md §2).
Rectangle {
    id: root

    // The plugin's DescribeModel: statement, columns [{name, type, nullable}].
    required property var model

    color: Theme.color.bgCanvas

    ListView {
        anchors.fill: parent
        anchors.margins: Theme.space.s
        clip: true
        model: root.model?.columns ?? []

        header: Label {
            bottomPadding: Theme.space.s
            readonly property int count: root.model?.columns.length ?? 0

            text: count === 1 ? qsTr("1 column") : qsTr("%1 columns").arg(count)
            font: Theme.font.uiSmall
            color: Theme.color.textSecondary
        }

        delegate: RowLayout {
            id: row

            required property var modelData

            width: ListView.view.width
            spacing: Theme.space.m

            Label {
                Layout.preferredWidth: 240
                text: row.modelData.name
                font: Theme.font.code
                elide: Text.ElideRight
            }

            Label {
                Layout.fillWidth: true
                text: row.modelData.type + (row.modelData.nullable ? "" : " NOT NULL")
                font: Theme.font.code
                color: Theme.color.textSecondary
                elide: Text.ElideRight
            }
        }
    }
}
