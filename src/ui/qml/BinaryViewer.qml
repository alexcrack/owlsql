// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// The value editor's view of bytes (specs/data-grid.md §6, BLOB editor): hex lines (offset,
// 16 bytes, ASCII), the bytes as text, or the picture they hold. Read-only: new bytes come from
// a file.
Item {
    id: root

    required property BinaryValue value
    property string mode: "hex" // hex | text | image
    property bool wrap: true

    Rectangle {
        anchors.fill: parent
        color: Theme.color.bgSunken
        radius: Theme.radius.control
        border.color: Theme.color.borderSubtle
    }

    ListView {
        id: hexView

        objectName: "hexView"
        anchors.fill: parent
        anchors.margins: Theme.space.s
        visible: root.mode === "hex"
        clip: true
        model: visible ? root.value.lineCount : 0
        boundsBehavior: Flickable.StopAtBounds
        ScrollBar.vertical: ScrollBar {}
        Accessible.role: Accessible.List
        Accessible.name: qsTr("Bytes in hex")

        delegate: Text {
            required property int index

            // Re-read when the bytes change (the line count may not).
            text: root.value.size >= 0 ? root.value.hexLine(index) : ""
            font: Theme.font.code
            color: Theme.color.textPrimary
            textFormat: Text.PlainText
        }
    }

    ScrollView {
        id: textScroll

        anchors.fill: parent
        anchors.margins: 1
        visible: root.mode === "text"

        TextArea {
            objectName: "binaryText"
            readOnly: true
            selectByMouse: true
            font: Theme.font.code
            wrapMode: root.wrap ? TextEdit.Wrap : TextEdit.NoWrap
            textFormat: TextEdit.PlainText
            text: textScroll.visible && root.value.size >= 0 ? root.value.text() : ""
            background: null
        }
    }

    Image {
        objectName: "binaryImage"
        anchors.centerIn: parent
        // Fitted, never enlarged.
        width: Math.min(parent.width - 2 * Theme.space.m, implicitWidth)
        height: Math.min(parent.height - 2 * Theme.space.m, implicitHeight)
        visible: root.mode === "image"
        source: visible ? root.value.imageSource : ""
        fillMode: Image.PreserveAspectFit
        asynchronous: true
        smooth: true
        mipmap: true
    }
}
