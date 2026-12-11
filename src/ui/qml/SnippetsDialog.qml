// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// Snippets (decision 224): the list on the left, the chosen one's name, engine and SQL on the
// right. Edits save as you type (like settings); a new snippet is stored once it has a name and
// SQL. Insert puts it into the current query tab (or a new one).
//   snippetsDialog.manage()            the list
//   snippetsDialog.saveNew(sql, "pg")  a new snippet from a query tab's SQL
Dialog {
    id: root

    // What the editor shows: { id ("" until stored), name, body, driverId }.
    property var draft: null
    property string filter: ""
    property bool loading: false
    readonly property var shown: {
        const q = root.filter.trim().toLowerCase();
        return Snippets.all.filter(s => q === "" || (s.name + " " + s.body).toLowerCase().includes(
                                            q));
    }
    // "Any engine" and the drivers, for the engine picker.
    readonly property var engines: [
        {
            id: "",
            name: qsTr("Any engine")
        }
    ].concat(Sessions.drivers.map(d => ({
        id: d.id,
        name: d.name
    })))

    // Insert chosen: Main puts `body` into the current query tab.
    signal insertRequested(string body)

    function manage() {
        root.filter = "";
        root.open();
        const first = Snippets.all[0];
        root.edit(first ? Snippets.get(first.id) : null);
    }

    function saveNew(body: string, driverId: string) {
        root.filter = "";
        root.open();
        const base = Snippets.nameFor(body);
        root.edit({
                      id: "",
                      name: Snippets.uniqueName(base !== "" ? base : qsTr("New snippet")),
                      body: body,
                      driverId: driverId
                  });
        root.store(); // with SQL from the tab it can be stored at once
        nameField.forceActiveFocus();
        nameField.selectAll();
    }

    function edit(snippet: var) {
        root.flush();
        root.loading = true;
        root.draft = snippet;
        editor.text = snippet?.body ?? "";
        root.loading = false;
    }

    function setDraft(field: string, value: var) {
        if (root.loading || !root.draft)
            return;
        const d = Object.assign({}, root.draft);
        d[field] = value;
        root.draft = d;
        saveTimer.restart();
    }

    // Saves now if a change is waiting.
    function flush() {
        if (saveTimer.running) {
            saveTimer.stop();
            root.store();
        }
    }

    function store() {
        if (!root.draft)
            return;
        const id = Snippets.save(root.draft);
        if (id !== "" && root.draft.id !== id) {
            const d = Object.assign({}, root.draft);
            d.id = id;
            root.draft = d;
        }
    }

    title: qsTr("Snippets")
    modal: true
    width: Math.min(860, parent ? parent.width - 2 * Theme.space.xl : 860)
    height: Math.min(580, parent ? parent.height - 2 * Theme.space.xl : 580)
    standardButtons: Dialog.Close
    onClosed: root.flush()

    Timer {
        id: saveTimer

        interval: 400
        onTriggered: root.store()
    }

    ConfirmDialog {
        id: deleteDialog

        title: qsTr("Delete Snippet")
        text: qsTr("Delete the snippet “%1”?").arg(root.draft?.name ?? "")
        anchors.centerIn: parent
        onConfirmed: {
            saveTimer.stop();
            const at = root.shown.findIndex(s => s.id === root.draft.id);
            Snippets.remove(root.draft.id);
            const next = root.shown[Math.min(at, root.shown.length - 1)];
            root.edit(next ? Snippets.get(next.id) : null);
        }
    }

    RowLayout {
        anchors.fill: parent
        spacing: Theme.space.l

        // The snippets.
        ColumnLayout {
            Layout.fillWidth: false
            Layout.preferredWidth: 240
            Layout.fillHeight: true
            spacing: Theme.space.s

            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.space.xs

                TextField {
                    objectName: "snippetFilter"
                    Layout.fillWidth: true
                    placeholderText: qsTr("Filter")
                    text: root.filter
                    onTextEdited: root.filter = text
                }
                ToolButton {
                    objectName: "newSnippet"
                    icon.name: "plus"
                    ToolTip.text: qsTr("New snippet")
                    onClicked: {
                        root.edit({
                                      id: "",
                                      name: Snippets.uniqueName(qsTr("New snippet")),
                                      body: "",
                                      driverId: ""
                                  });
                        nameField.forceActiveFocus();
                        nameField.selectAll();
                    }
                }
            }

            ListView {
                id: list

                objectName: "snippetList"
                Layout.fillWidth: true
                Layout.fillHeight: true
                clip: true
                model: root.shown
                boundsBehavior: Flickable.StopAtBounds
                ScrollBar.vertical: ScrollBar {}

                delegate: ItemDelegate {
                    id: item

                    required property var modelData

                    width: ListView.view.width
                    highlighted: root.draft?.id === modelData.id
                    onClicked: root.edit(Snippets.get(item.modelData.id))

                    contentItem: ColumnLayout {
                        spacing: 0

                        Label {
                            Layout.fillWidth: true
                            text: item.modelData.name
                            elide: Text.ElideRight
                        }
                        Label {
                            Layout.fillWidth: true
                            text: item.modelData.body.split("\n").map(l => l.trim()).filter(l => l
                                                                                                 !== "").join(
                                      " ")
                            font: Theme.font.uiSmall
                            color: Theme.color.textMuted
                            elide: Text.ElideRight
                        }
                    }
                }

                Label {
                    anchors.centerIn: parent
                    width: parent.width - 2 * Theme.space.m
                    visible: list.count === 0
                    horizontalAlignment: Text.AlignHCenter
                    wrapMode: Text.Wrap
                    color: Theme.color.textMuted
                    text: Snippets.all.length === 0 ? qsTr(
                                                          "No snippets yet. Select SQL in a query tab and choose Snippets → Save as Snippet, or click +.") :
                                                      qsTr("No snippets match.")
                }
            }
        }

        Rectangle {
            Layout.fillHeight: true
            implicitWidth: 1
            color: Theme.color.borderSubtle
        }

        // The chosen snippet.
        ColumnLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: Theme.space.s
            enabled: root.draft !== null
            opacity: enabled ? 1 : 0.5

            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.space.s

                TextField {
                    id: nameField

                    objectName: "snippetName"
                    Layout.fillWidth: true
                    placeholderText: qsTr("Name")
                    text: root.draft?.name ?? ""
                    Accessible.name: qsTr("Name")
                    onTextEdited: root.setDraft("name", text)
                }
                ComboBox {
                    objectName: "snippetEngine"
                    Layout.preferredWidth: 180
                    model: root.engines
                    textRole: "name"
                    valueRole: "id"
                    currentIndex: root.engines.findIndex(e => e.id === (root.draft?.driverId ?? ""))
                    Accessible.name: qsTr("Engine")
                    ToolTip.visible: hovered
                    ToolTip.delay: 500
                    ToolTip.text: qsTr("Offered in query tabs of this engine only")
                    onActivated: root.setDraft("driverId", currentValue)
                }
            }

            Rectangle {
                Layout.fillWidth: true
                Layout.fillHeight: true
                radius: Theme.radius.control
                color: Theme.color.bgCanvas
                border.color: Theme.color.borderSubtle

                SqlEditor {
                    id: editor

                    objectName: "snippetBody"
                    anchors.fill: parent
                    anchors.margins: 1
                    driverId: root.draft?.driverId || "postgres"
                    onTextChanged: root.setDraft("body", text)
                }
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.space.s

                Button {
                    objectName: "deleteSnippet"
                    small: true
                    variant: "danger"
                    icon.name: "trash"
                    text: qsTr("Delete")
                    enabled: (root.draft?.id ?? "") !== ""
                    onClicked: deleteDialog.open()
                }
                Label {
                    Layout.fillWidth: true
                    visible: root.draft !== null
                    text: (root.draft?.name ?? "").trim() === "" ? qsTr("Give it a name to save it.") :
                                                                   (root.draft?.body ?? "").trim()
                                                                   === "" ? qsTr(
                                                                                "Write the SQL to save it.") :
                                                                            qsTr("Saved as you type.")
                    font: Theme.font.uiSmall
                    color: Theme.color.textMuted
                    elide: Text.ElideRight
                }
                Button {
                    objectName: "insertSnippet"
                    small: true
                    variant: "primary"
                    text: qsTr("Insert")
                    enabled: (root.draft?.body ?? "").trim() !== ""
                    ToolTip.visible: hovered
                    ToolTip.delay: 500
                    ToolTip.text: qsTr("Insert into the current query tab")
                    onClicked: {
                        const body = root.draft.body;
                        root.close();
                        root.insertRequested(body);
                    }
                }
            }
        }
    }
}
