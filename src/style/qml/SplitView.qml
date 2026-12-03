// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Templates as T
import OwlSql.Theme

// 1px divider with a wider invisible grab area (Theme.size.splitterHit); while hovered or dragged
// it shows as a 3px accent line.
T.SplitView {
    id: control

    implicitWidth: Math.max(implicitBackgroundWidth + leftInset + rightInset, implicitContentWidth
                            + leftPadding + rightPadding)
    implicitHeight: Math.max(implicitBackgroundHeight + topInset + bottomInset,
                             implicitContentHeight + topPadding + bottomPadding)

    handle: Rectangle {
        id: handleDelegate

        implicitWidth: control.orientation === Qt.Horizontal ? 1 : control.width
        implicitHeight: control.orientation === Qt.Horizontal ? control.height : 1
        readonly property bool active: T.SplitHandle.pressed || T.SplitHandle.hovered

        color: Theme.color.borderDefault

        Rectangle {
            anchors.centerIn: parent
            width: control.orientation === Qt.Horizontal ? 3 : parent.width
            height: control.orientation === Qt.Horizontal ? parent.height : 3
            visible: handleDelegate.active
            color: Theme.color.accentLine
        }

        containmentMask: Item {
            x: control.orientation === Qt.Horizontal ? (handleDelegate.width - width) / 2 : 0
            y: control.orientation === Qt.Horizontal ? 0 : (handleDelegate.height - height) / 2
            width: control.orientation === Qt.Horizontal ? Theme.size.splitterHit :
                                                           handleDelegate.width
            height: control.orientation === Qt.Horizontal ? handleDelegate.height :
                                                            Theme.size.splitterHit
        }
    }
}
