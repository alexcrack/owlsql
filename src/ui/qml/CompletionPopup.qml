// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// The SQL editor's completion list (sql-editor.md §4.6): what can be typed at the cursor, best
// first, the typed characters in bold. It never takes the focus: the editor keeps it and moves
// the selection with ↑ ↓ (SqlEditor's keys). The completer decides when it opens and closes.
Popup {
    id: root

    required property SqlCompleter completer
    readonly property alias currentIndex: list.currentIndex

    // A row was clicked.
    signal chosen(int row)

    function move(delta: int) {
        if (list.count > 0)
            list.currentIndex = Math.max(0, Math.min(list.count - 1, list.currentIndex + delta));
    }

    function emphasized(label: string, matches: var): string {
        const escape = c => c === "&" ? "&amp;" : c === "<" ? "&lt;" : c === ">" ? "&gt;" : c;
        const marked = new Set(matches ?? []);
        let out = "";
        for (let i = 0; i < label.length; ++i) {
            const c = escape(label[i]);
            out += marked.has(i) ? "<b><font color=\"" + Theme.color.accentText + "\">" + c
                                   + "</font></b>" : c;
        }
        return out;
    }

    objectName: "completionPopup"
    padding: Theme.space.xxs
    focus: false
    closePolicy: Popup.NoAutoClose
    width: 380
    implicitHeight: list.implicitHeight + topPadding + bottomPadding

    Connections {
        target: root.completer

        function onCountChanged() {
            list.currentIndex = 0;
            list.positionViewAtBeginning();
        }
    }

    contentItem: ListView {
        id: list

        objectName: "completionList"
        implicitHeight: Math.min(count, 10) * (Theme.size.row)
        clip: true
        model: root.completer
        currentIndex: 0
        boundsBehavior: Flickable.StopAtBounds
        highlightMoveDuration: 0
        ScrollBar.vertical: ScrollBar {}

        delegate: ItemDelegate {
            id: row

            required property int index
            required property string label
            required property string detail
            required property string kind
            required property string iconName
            required property var matches

            width: ListView.view.width
            height: Theme.size.row
            focusPolicy: Qt.NoFocus
            highlighted: ListView.isCurrentItem
            onClicked: root.chosen(row.index)

            contentItem: RowLayout {
                spacing: Theme.space.s

                OwlIcon {
                    name: row.iconName
                    size: Theme.size.iconSmall
                    color: row.kind === "keyword" ? Theme.color.textMuted :
                                                    Theme.color[Theme.objectColorKey(row.iconName)]
                                                    ?? Theme.color.textSecondary
                }

                Label {
                    Layout.fillWidth: true
                    textFormat: Text.StyledText
                    text: root.emphasized(row.label, row.matches)
                    font: Theme.font.code
                    elide: Text.ElideRight
                }

                Label {
                    Layout.maximumWidth: row.width * 0.45
                    visible: row.detail !== ""
                    text: row.detail
                    font: Theme.font.uiSmall
                    color: Theme.color.textMuted
                    elide: Text.ElideMiddle
                }
            }
        }
    }
}
