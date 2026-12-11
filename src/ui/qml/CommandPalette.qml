// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// The command palette (Ctrl+K / Ctrl+Shift+P; design-system.md §8.6, decisions 220, 221): type to
// find an action that can run now or a table / view of a connected session; ">" actions only,
// "@" objects only, "#" the query history. Up / Down to choose, Enter to run or open,
// Shift+Enter for an object's structure, Esc to close. With nothing typed: the recent picks and
// the last statements. Focus goes back where it was.
Popup {
    id: root

    component PaletteRow: ItemDelegate {
        id: row

        required property int index
        required property string kind
        required property string key
        required property string title
        required property string detail
        required property string shortcut
        required property string iconName
        required property var matches

        width: ListView.view.width
        height: Theme.size.row + Theme.space.xs
        focusPolicy: Qt.NoFocus
        highlighted: ListView.isCurrentItem
        onClicked: root.run(row.index, false)

        contentItem: RowLayout {
            spacing: Theme.space.s

            OwlIcon {
                name: row.iconName
                size: Theme.size.iconSmall
                color: row.kind === "object" ? Theme.color[Theme.objectColorKey(row.iconName)]
                                               ?? Theme.color.textSecondary :
                                               Theme.color.textSecondary
            }

            Label {
                Layout.fillWidth: true
                textFormat: Text.StyledText
                text: root.emphasized(row.title, row.matches)
                font: row.kind === "history" ? Theme.font.code : Theme.font.ui
                elide: Text.ElideRight
            }

            Label {
                Layout.maximumWidth: row.width * 0.4
                visible: row.detail !== ""
                text: row.detail
                font: Theme.font.uiSmall
                color: Theme.color.textMuted
                elide: Text.ElideMiddle
            }

            KeyChip {
                text: row.shortcut
            }
        }
    }

    property Item returnFocus: null
    // The selection is kept by key while results arrive for the same text (sessions answer one
    // by one); new text selects the best match.
    property string keptKey
    property string resetQuery

    // A table or view chosen: its data tab (structure: its structure tab).
    signal openObject(string sessionId, var path, string name, string icon, bool structure)
    // A statement from the history chosen: a new query tab with it.
    signal openQuery(string sessionId, string sql)
    // A snippet chosen: into the current query tab.
    signal insertSnippet(string body)

    // The current query tab's engine: snippets for others are left out.
    property alias driverId: palette.driverId

    // Opens over `window`, giving the focus back to its current item when closed.
    // `text` starts the search ("!" lists the snippets).
    function show(window: var, text: string) {
        root.returnFocus = window?.activeFocusItem ?? null;
        field.text = text ?? "";
        root.open();
    }

    function run(row: int, alternate: bool) {
        if (row < 0 || row >= palette.count)
            return;
        root.close();
        // After the focus is back: a command may move it (Filter Objects, New Query).
        Qt.callLater(() => palette.activate(row, alternate));
    }

    // The title with the matched characters emphasized (StyledText).
    function emphasized(title: string, matches: var): string {
        const escape = c => c === "&" ? "&amp;" : c === "<" ? "&lt;" : c === ">" ? "&gt;" : c;
        const marked = new Set(matches ?? []);
        let out = "";
        for (let i = 0; i < title.length; ++i) {
            const c = escape(title[i]);
            out += marked.has(i) ? "<b><font color=\"" + Theme.color.accentText + "\">" + c
                                   + "</font></b>" : c;
        }
        return out;
    }

    parent: Overlay.overlay
    x: Math.round((parent.width - width) / 2)
    y: Math.round(parent.height * 0.12)
    width: Math.min(640, parent.width - 2 * Theme.space.xl)
    height: Math.min(implicitHeight, parent.height * 0.7)
    padding: 0
    modal: true
    focus: true
    closePolicy: Popup.CloseOnEscape | Popup.CloseOnPressOutside
    onOpened: field.forceActiveFocus()
    onClosed: {
        if (root.returnFocus)
            root.returnFocus.forceActiveFocus();
        root.returnFocus = null;
    }

    PaletteModel {
        id: palette

        query: field.text
        Component.onCompleted: palette.recent = UiState.value("palette.recent", [])
        onRecentChanged: UiState.setValue("palette.recent", palette.recent)
        onModelAboutToBeReset: root.keptKey = palette.query === root.resetQuery ? ((
                                                                                       list.currentItem as PaletteRow)
                                                                                   ?.key ?? "") : ""
        onModelReset: {
            root.resetQuery = palette.query;
            const kept = root.keptKey === "" ? -1 : palette.rowOf(root.keptKey);
            list.currentIndex = kept >= 0 ? kept : palette.count > 0 ? 0 : -1;
        }
        onObjectChosen: (sessionId, path, name, icon, structure) => root.openObject(sessionId, path, name,
                                                                                    icon, structure)
        onHistoryChosen: (sessionId, sql) => root.openQuery(sessionId, sql)
        onSnippetChosen: body => root.insertSnippet(body)
    }

    contentItem: ColumnLayout {
        spacing: 0

        TextField {
            id: field

            objectName: "paletteField"
            Layout.fillWidth: true
            Layout.margins: Theme.space.s
            placeholderText: qsTr("Find an action, a table, a past query, a snippet…")
            Accessible.name: qsTr("Command palette")
            onAccepted: root.run(list.currentIndex, false)
            Keys.onDownPressed: list.currentIndex = Math.min(list.currentIndex + 1, palette.count
                                                             - 1)
            Keys.onUpPressed: list.currentIndex = Math.max(list.currentIndex - 1, 0)
            Keys.onPressed: event => {
                const page = Math.max(1, Math.floor(list.height / Theme.size.row) - 1);
                if ((event.key === Qt.Key_Return || event.key === Qt.Key_Enter) && (event.modifiers
                                                                                    & Qt.ShiftModifier)) {
                    root.run(list.currentIndex, true);
                    event.accepted = true;
                } else if (event.key === Qt.Key_PageDown) {
                    list.currentIndex = Math.min(list.currentIndex + page, palette.count - 1);
                    event.accepted = true;
                } else if (event.key === Qt.Key_PageUp) {
                    list.currentIndex = Math.max(list.currentIndex - page, 0);
                    event.accepted = true;
                }
            }
        }

        Rectangle {
            Layout.fillWidth: true
            implicitHeight: 1
            color: Theme.color.borderSubtle
        }

        // The results, on the content background (as the main window's lists and grids).
        Rectangle {
            Layout.fillWidth: true
            implicitHeight: results.implicitHeight
            color: Theme.color.bgCanvas

            ColumnLayout {
                id: results

                anchors.left: parent.left
                anchors.right: parent.right
                spacing: 0

                ListView {
                    id: list

                    objectName: "paletteList"
                    Layout.fillWidth: true
                    Layout.preferredHeight: Math.min(contentHeight, 420)
                    Layout.topMargin: Theme.space.xxs
                    Layout.bottomMargin: Theme.space.xxs
                    visible: palette.count > 0
                    clip: true
                    model: palette
                    currentIndex: 0
                    boundsBehavior: Flickable.StopAtBounds
                    highlightMoveDuration: 0
                    ScrollBar.vertical: ScrollBar {}

                    section.property: "section"
                    section.delegate: Label {
                        required property string section

                        width: ListView.view.width
                        leftPadding: Theme.space.m
                        topPadding: Theme.space.xs
                        bottomPadding: Theme.space.xxs
                        text: section.toUpperCase()
                        font: Theme.font.uiTiny
                        color: Theme.color.textMuted
                    }

                    delegate: PaletteRow {}
                }

                Label {
                    objectName: "paletteEmpty"
                    Layout.fillWidth: true
                    Layout.margins: Theme.space.m
                    visible: palette.count === 0
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    color: Theme.color.textMuted
                    text: palette.emptyText
                }
            }
        }

        Rectangle {
            Layout.fillWidth: true
            implicitHeight: 1
            color: Theme.color.borderSubtle
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.margins: Theme.space.s
            Layout.leftMargin: Theme.space.m
            spacing: Theme.space.m

            Label {
                font: Theme.font.uiSmall
                color: Theme.color.textMuted
                readonly property string kind: (list.currentItem as PaletteRow)?.kind ?? ""

                text: kind === "object" ? qsTr(
                                              "↑↓ choose · Enter open · Shift+Enter structure · Esc close") :
                                          kind === "history" ? qsTr(
                                                                   "↑↓ choose · Enter open in a new query · Esc close") :
                                                               kind === "snippet" ? qsTr(
                                                                                        "↑↓ choose · Enter insert · Esc close") :
                                                                                    qsTr("↑↓ choose · Enter run · Esc close")
            }

            Item {
                Layout.fillWidth: true
            }

            Label {
                font: Theme.font.uiSmall
                color: Theme.color.textMuted
                text: qsTr("> actions   @ objects   # history   ! snippets")
            }
        }
    }
}
