// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Layouts
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

Dialog {
    id: root

    title: qsTr("About OwlSql")
    modal: true
    standardButtons: Dialog.Ok
    width: 400

    RowLayout {
        anchors.fill: parent
        spacing: Theme.space.l

        Image {
            Layout.alignment: Qt.AlignTop
            source: "qrc:/owlsql/logo/owlsql.svg"
            sourceSize: Qt.size(48, 48)
        }

        ColumnLayout {
            Layout.fillWidth: true
            spacing: Theme.space.xs

            Label {
                text: qsTr("OwlSql %1").arg(AppInfo.version)
                font: Theme.font.title
            }
            // Which build: the commit count and hash, to match a build to its release.
            Label {
                objectName: "aboutBuild"
                text: qsTr("Build %1, %2 (%3)").arg(AppInfo.build).arg(AppInfo.commit).arg(
                          AppInfo.date)
                color: Theme.color.textMuted
                font: Theme.font.uiSmall
                textFormat: Text.PlainText
            }
            Label {
                Layout.fillWidth: true
                text: qsTr(
                          "A fast, modern database client for PostgreSQL, MySQL / MariaDB and SQLite.")
                color: Theme.color.textSecondary
                wrapMode: Text.Wrap
            }
            Label {
                Layout.fillWidth: true
                Layout.topMargin: Theme.space.s
                text: qsTr("Free software under the GNU General Public License v3 or later.")
                color: Theme.color.textMuted
                font: Theme.font.uiSmall
                wrapMode: Text.Wrap
            }
        }
    }
}
