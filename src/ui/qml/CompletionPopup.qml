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
    width: 440
    implicitHeight: content.implicitHeight + topPadding + bottomPadding

    Connections {
        target: root.completer

        function onCountChanged() {
            list.currentIndex = 0;
            list.positionViewAtBeginning();
        }
    }

    FontMetrics {
        id: codeMetrics

        font: Theme.font.code
    }

    FontMetrics {
        id: smallMetrics

        font: Theme.font.uiSmall
    }

    component CompletionRow: ItemDelegate {
        id: row

        required property int index
        required property string label
        required property string detail
        required property string kind
        required property string iconName
        required property var matches
        required property string signature
        required property string description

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

    contentItem: ColumnLayout {
        id: content

        spacing: 0

        ListView {
            id: list

            objectName: "completionList"
            Layout.fillWidth: true
            Layout.preferredHeight: Math.min(count, 10) * Theme.size.row
            clip: true
            model: root.completer
            currentIndex: 0
            boundsBehavior: Flickable.StopAtBounds
            highlightMoveDuration: 0
            ScrollBar.vertical: ScrollBar {}
            delegate: CompletionRow {}
        }

        // The selected item's signature and description (a function's arguments, a column's
        // table, the foreign key a JOIN condition comes from). Its height stays put while the
        // selection moves, so the popup doesn't jump.
        Rectangle {
            Layout.fillWidth: true
            Layout.topMargin: Theme.space.xxs
            implicitHeight: 1
            visible: strip.visible
            color: Theme.color.borderSubtle
        }

        ColumnLayout {
            id: strip

            readonly property CompletionRow current: list.currentItem as CompletionRow

            objectName: "completionDetails"
            Layout.fillWidth: true
            Layout.margins: Theme.space.s
            Layout.preferredHeight: codeMetrics.height + 2 * smallMetrics.height + spacing
            visible: root.completer.hasDetails
            spacing: Theme.space.xxs

            Label {
                objectName: "completionSignature"
                Layout.fillWidth: true
                text: strip.current?.signature ?? ""
                font: Theme.font.code
                elide: Text.ElideRight
            }

            Label {
                Layout.fillWidth: true
                Layout.fillHeight: true
                text: strip.current?.description ?? ""
                font: Theme.font.uiSmall
                color: Theme.color.textSecondary
                wrapMode: Text.Wrap
                maximumLineCount: 2
                elide: Text.ElideRight
                verticalAlignment: Text.AlignTop
            }
        }
    }
}
