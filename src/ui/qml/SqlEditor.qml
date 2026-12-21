// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Templates as T
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// The SQL editor (specs/sql-editor.md §1, §3): a plain-text TextArea with line numbers, syntax
// highlighting for the session's engine and the statement under the cursor tinted with a ▶
// marker in the gutter — what Ctrl+Enter runs (decision 092). The logic lives in
// EditorController; this file only draws.
//   SqlEditor { driverId: "postgres"; onRunRequested: scope => runner.run(statements(scope)) }
Item {
    id: root

    property alias text: area.text
    property alias cursorPosition: area.cursorPosition
    property alias contentY: flick.contentY
    property alias readOnly: area.readOnly
    // A scroll to restore once the text is laid out (the tab reopened, decision 228); -1: none.
    property real pendingScroll: -1
    property string driverId
    // Completion's names (sql-editor.md §4): this session's catalog for `database` (empty: the
    // session's own); without a session, keywords only.
    property string sessionId
    property string database
    readonly property EditorController controller: editorController
    readonly property bool hasSelection: area.selectionEnd > area.selectionStart
    readonly property string selectedText: area.selectedText

    // "current", "all" or "selection" (F9 / Shift+F9 / Ctrl+Enter inside the editor).
    signal runRequested(string scope)
    signal cancelRequested

    // [{ sql, start }] for a run.
    function statements(scope: string): var {
        return editorController.statementsFor(scope, area.selectionStart, area.selectionEnd);
    }

    function scrollTo(y: real) {
        pendingScroll = y;
        applyPendingScroll();
    }

    function applyPendingScroll() {
        // The text area sizes the flickable's content (TextArea.flickable).
        const scrollable = area.contentHeight + area.topPadding + area.bottomPadding - flick.height;
        if (pendingScroll < 0 || flick.height <= 0 || scrollable < pendingScroll)
            return;
        flick.contentY = pendingScroll;
        // Kept while the layout settles (sizes change a few times as the tab is laid out, and
        // the text area scrolls to the cursor in between); done once it's quiet.
        scrollSettle.restart();
    }

    Timer {
        id: scrollSettle

        interval: 300
        onTriggered: root.pendingScroll = -1
    }

    function focusEditor() {
        area.forceActiveFocus();
    }

    // Ctrl+Space (editor.complete): what can be typed here.
    function complete() {
        area.forceActiveFocus();
        editorController.completer.complete();
    }

    function acceptCompletion(row: int) {
        const position = editorController.completer.accept(row);
        if (position >= 0)
            area.cursorPosition = position;
    }

    // Replaces the selection (or inserts at the cursor) with `text`, as typing would: one undo
    // step, the cursor after it (a snippet, decision 224).
    function insertText(text: string) {
        const start = area.selectionStart;
        if (area.selectionEnd > start)
            area.remove(start, area.selectionEnd);
        area.insert(start, text);
        area.cursorPosition = start + text.length;
        area.forceActiveFocus();
    }

    function goTo(position: int) {
        area.cursorPosition = Math.max(0, Math.min(position, area.length));
        area.forceActiveFocus();
    }

    // A server error (sql-editor.md §6): underlined at `position` (-1: the gutter only).
    function markError(position: int, statementStart: int, statementEnd: int, message: string) {
        editorController.markError(position, statementStart, statementEnd, message);
    }

    function clearError() {
        editorController.clearError();
    }

    EditorController {
        id: editorController

        textDocument: area.textDocument
        driverId: root.driverId
        dark: Theme.dark
        cursorPosition: area.cursorPosition
        sessionId: root.sessionId
        database: root.database
    }

    CompletionPopup {
        id: completion

        // Below the word being completed, or above it when there is no room below.
        readonly property rect word: editorController.completer.active && area.length >= 0
                                     ? area.positionToRectangle(
                                           editorController.completer.position) : Qt.rect(0, 0, 0,
                                                                                          0)
        readonly property point at: area.mapToItem(root, word.x, word.y)
        readonly property bool below: at.y + word.height + height <= root.height || at.y < height

        completer: editorController.completer
        parent: root
        visible: editorController.completer.active && editorController.completer.count > 0
                 && area.activeFocus
        x: Math.max(0, Math.min(at.x - Theme.space.s, root.width - width))
        y: below ? at.y + word.height : at.y - height
        onChosen: row => root.acceptCompletion(row)
    }

    Rectangle {
        anchors.fill: parent
        color: Theme.color.bgCanvas
    }

    // Line numbers and the ▶ marker, for the visible lines only.
    Rectangle {
        id: gutter

        readonly property real lineHeight: area.lineCount > 0 ? (area.contentHeight
                                                                 / area.lineCount) : metrics.height
        readonly property int firstLine: Math.max(0, Math.floor((flick.contentY - area.topPadding)
                                                                / lineHeight))
        readonly property int statementLine: editorController.statementStart >= 0
                                             ? editorController.lineAt(
                                                   editorController.statementStart) : -1

        anchors.left: parent.left
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        width: metrics.advanceWidth(String(Math.max(99, area.lineCount))) + Theme.size.iconSmall + 3
               * Theme.space.s
        color: Theme.color.bgSurface
        clip: true

        Rectangle {
            anchors.right: parent.right
            width: 1
            height: parent.height
            color: Theme.color.borderSubtle
        }

        Repeater {
            model: Math.ceil(gutter.height / gutter.lineHeight) + 1

            Item {
                id: lineNumber

                required property int index
                readonly property int line: gutter.firstLine + index

                x: 0
                y: area.topPadding + line * gutter.lineHeight - flick.contentY
                width: gutter.width - Theme.space.s
                height: gutter.lineHeight
                visible: line < area.lineCount

                OwlIcon {
                    readonly property bool error: lineNumber.line === editorController.errorLine

                    anchors.left: parent.left
                    anchors.leftMargin: Theme.space.xs
                    anchors.verticalCenter: parent.verticalCenter
                    visible: error || lineNumber.line === gutter.statementLine
                    name: error ? "alert-circle" : "player-play"
                    size: Theme.size.iconSmall
                    color: error ? Theme.color.danger : Theme.color.success

                    ToolTip.visible: error && gutterHover.hovered
                    ToolTip.text: editorController.errorMessage

                    HoverHandler {
                        id: gutterHover
                    }
                }

                Text {
                    anchors.right: parent.right
                    anchors.verticalCenter: parent.verticalCenter
                    text: lineNumber.line + 1
                    font: Theme.font.code
                    color: lineNumber.line === gutter.statementLine ? Theme.color.textSecondary :
                                                                      Theme.color.textMuted
                }
            }
        }
    }

    FontMetrics {
        id: metrics

        font: Theme.font.code
    }

    Flickable {
        id: flick

        anchors.left: gutter.right
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.bottom: parent.bottom
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        // contentWidth / contentHeight: set by the text area (TextArea.flickable). A binding here
        // would shrink them to the view on every resize and scroll back to the top.
        onContentHeightChanged: root.applyPendingScroll()
        onHeightChanged: root.applyPendingScroll()
        onMovementStarted: root.pendingScroll = -1
        ScrollBar.vertical: ScrollBar {}
        ScrollBar.horizontal: ScrollBar {}

        // The statement Ctrl+Enter runs.
        Rectangle {
            readonly property rect first: editorController.statementStart >= 0 && area.length >= 0
                                          ? area.positionToRectangle(Math.min(
                                                                         editorController.statementStart,
                                                                         area.length)) : Qt.rect(0,
                                                                                                 0, 0, 0)
            readonly property rect last: editorController.statementEnd >= 0 && area.length >= 0
                                         ? area.positionToRectangle(Math.min(
                                                                        editorController.statementEnd,
                                                                        area.length)) : Qt.rect(0, 0,
                                                                                                0, 0)

            visible: editorController.statementStart >= 0 && editorController.statementCount > 1
            x: 0
            y: first.y
            width: flick.contentWidth
            height: last.y + last.height - first.y
            color: Theme.color.accentSubtle
            opacity: 0.5
        }

        // The server error's place: a red underline with the message on hover.
        Item {
            id: errorMark

            readonly property rect first: editorController.errorStart >= 0 && area.length >= 0
                                          ? area.positionToRectangle(editorController.errorStart) :
                                            Qt.rect(0, 0, 0, 0)
            readonly property rect last: editorController.errorEnd >= 0 && area.length >= 0 ? area.positionToRectangle(
                                                                                                  editorController.errorEnd) :
                                                                                              Qt.rect(0,
                                                                                                      0, 0, 0)

            objectName: "errorMark"
            visible: editorController.errorStart >= 0
            x: first.x
            y: first.y
            z: 1
            width: Math.max(metrics.averageCharacterWidth, last.y === first.y ? last.x - first.x :
                                                                                metrics.averageCharacterWidth
                                                                                * 4)
            height: first.height

            Rectangle {
                anchors.fill: parent
                color: Theme.color.dangerSubtle
                opacity: 0.6
            }

            Rectangle {
                anchors.bottom: parent.bottom
                width: parent.width
                height: 2
                color: Theme.color.danger
            }

            ToolTip.visible: errorHover.hovered
            ToolTip.text: editorController.errorMessage

            HoverHandler {
                id: errorHover
            }
        }

        T.TextArea.flickable: T.TextArea {
            id: area

            objectName: "sqlEditorArea"
            // The template leaves these to a style; the flickable's content size follows them.
            implicitWidth: contentWidth + leftPadding + rightPadding
            implicitHeight: contentHeight + topPadding + bottomPadding
            padding: Theme.space.s
            onContentHeightChanged: root.applyPendingScroll()
            leftPadding: Theme.space.m
            font: Theme.font.code
            color: Theme.color.textPrimary
            selectionColor: Theme.color.bgSelected
            selectedTextColor: Theme.color.textPrimary
            selectByMouse: true
            persistentSelection: true
            wrapMode: TextEdit.NoWrap
            textFormat: TextEdit.PlainText
            tabStopDistance: 4 * metrics.averageCharacterWidth
            Accessible.name: qsTr("SQL editor")
            background: null

            onActiveFocusChanged: {
                if (!activeFocus)
                    editorController.completer.close();
            }

            Keys.onPressed: event => {
                const ctrl = event.modifiers & Qt.ControlModifier;
                const shift = event.modifiers & Qt.ShiftModifier;
                if (completion.visible && !ctrl) {
                    const pageSize = 9;
                    switch (event.key) {
                    case Qt.Key_Down:
                        completion.move(1);
                        event.accepted = true;
                        return;
                    case Qt.Key_Up:
                        completion.move(-1);
                        event.accepted = true;
                        return;
                    case Qt.Key_PageDown:
                        completion.move(pageSize);
                        event.accepted = true;
                        return;
                    case Qt.Key_PageUp:
                        completion.move(-pageSize);
                        event.accepted = true;
                        return;
                    case Qt.Key_Return:
                    case Qt.Key_Enter:
                    case Qt.Key_Tab:
                        root.acceptCompletion(completion.currentIndex);
                        event.accepted = true;
                        return;
                    case Qt.Key_Escape:
                        editorController.completer.close();
                        event.accepted = true;
                        return;
                    }
                }
                if (event.key === Qt.Key_F9) {
                    root.runRequested(shift ? "selection" : "all");
                    event.accepted = true;
                } else if (ctrl && (event.key === Qt.Key_Return || event.key === Qt.Key_Enter)) {
                    root.runRequested(shift ? "all" : root.hasSelection ? "selection" : "current");
                    event.accepted = true;
                } else if (event.key === Qt.Key_Escape) {
                    root.cancelRequested();
                    event.accepted = false;
                } else if (event.key === Qt.Key_Tab && !shift && !root.hasSelection) {
                    area.insert(area.cursorPosition, "    ");
                    event.accepted = true;
                }
            }
        }
    }
}
