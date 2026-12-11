// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Dialogs
import QtQuick.Layouts
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// Import connections (decisions 170, 222): from another tool's file found on this computer
// (DBeaver, MySQL Workbench, ~/.pgpass…) or a chosen file in any supported format (OwlSql,
// HeidiSQL, pgAdmin 4, DBeaver, MySQL Workbench, .pgpass, .my.cnf). Shows what the file holds,
// asks what to do with sessions that already exist, then imports.
Item {
    id: root

    property var preview: ({})
    property var candidates: []
    readonly property bool choosing: root.preview.ok === undefined

    signal imported(int count)

    function start() {
        root.preview = {};
        root.candidates = Sessions.importCandidates();
        dialog.open();
    }

    function inspect(path: string) {
        root.preview = Sessions.inspectImportPath(path);
        dialog.open();
    }

    // Beside the dialog, not in it: a file dialog inside a closed popup doesn't open.
    FileDialog {
        id: fileDialog

        objectName: "importFileDialog"
        title: qsTr("Choose a connections file")
        nameFilters: Sessions.importFilters()
        onAccepted: root.inspect(Sessions.localPath(selectedFile))
    }

    Dialog {
        id: dialog

        objectName: "importDialog"
        parent: Overlay.overlay
        anchors.centerIn: parent
        title: qsTr("Import connections")
        modal: true
        width: 520

        ColumnLayout {
            anchors.left: parent.left
            anchors.right: parent.right
            spacing: Theme.space.m

            // Step 1: a file found here, or one to choose.
            Label {
                Layout.fillWidth: true
                visible: root.choosing && root.candidates.length > 0
                text: qsTr("Connections found on this computer:")
                wrapMode: Text.Wrap
            }

            // The files found, on the content background (a list, as in the main window).
            Rectangle {
                Layout.fillWidth: true
                visible: root.choosing && root.candidates.length > 0
                implicitHeight: candidateList.implicitHeight + 2 * Theme.space.s
                radius: Theme.radius.control
                color: Theme.color.bgCanvas
                border.color: Theme.color.borderSubtle

                ColumnLayout {
                    id: candidateList

                    anchors.fill: parent
                    anchors.margins: Theme.space.s
                    spacing: Theme.space.s

                    Repeater {
                        model: root.choosing ? root.candidates : []

                        delegate: RowLayout {
                            id: candidate

                            required property var modelData

                            objectName: "importCandidate"
                            Layout.fillWidth: true
                            spacing: Theme.space.s

                            ColumnLayout {
                                Layout.fillWidth: true
                                spacing: 0

                                Label {
                                    text: candidate.modelData.name
                                    font.bold: true
                                }

                                Label {
                                    Layout.fillWidth: true
                                    text: candidate.modelData.path
                                    font: Theme.font.uiSmall
                                    color: Theme.color.textMuted
                                    elide: Text.ElideMiddle
                                }
                            }

                            Button {
                                text: qsTr("Import…")
                                onClicked: root.inspect(candidate.modelData.path)
                            }
                        }
                    }
                }
            }

            Label {
                Layout.fillWidth: true
                visible: root.choosing
                text: qsTr("Or choose a file:")
                wrapMode: Text.Wrap
            }

            Repeater {
                model: root.choosing ? Sessions.importFormats() : []

                delegate: Label {
                    required property var modelData

                    Layout.fillWidth: true
                    text: "• <b>" + modelData.name + "</b> — " + modelData.hint
                    textFormat: Text.StyledText
                    font: Theme.font.uiSmall
                    color: Theme.color.textSecondary
                    wrapMode: Text.Wrap
                }
            }

            Button {
                objectName: "chooseImportFile"
                visible: root.choosing
                text: qsTr("Choose a file…")
                onClicked: {
                    dialog.close();
                    fileDialog.open();
                }
            }

            // Step 2: what the file holds.
            Label {
                Layout.fillWidth: true
                visible: root.preview.ok === false
                text: root.preview.error ?? ""
                color: Theme.color.danger
                wrapMode: Text.Wrap
            }

            Label {
                Layout.fillWidth: true
                visible: root.preview.ok === true
                text: qsTr("%1: %n session(s) found.", "", root.preview.sessions ?? 0).arg(
                          root.preview.sourceName ?? "")
                wrapMode: Text.Wrap
            }

            Repeater {
                model: root.preview.warnings ?? []

                delegate: Label {
                    required property string modelData

                    Layout.fillWidth: true
                    text: "• " + modelData
                    font: Theme.font.uiSmall
                    color: Theme.color.warning
                    wrapMode: Text.Wrap
                }
            }

            ColumnLayout {
                Layout.fillWidth: true
                visible: (root.preview.conflicts ?? 0) > 0
                spacing: Theme.space.xs

                Label {
                    Layout.fillWidth: true
                    text: qsTr("%n session(s) already exist here:", "", root.preview.conflicts ?? 0)
                    wrapMode: Text.Wrap
                }

                RadioButton {
                    id: keepBoth

                    checked: true
                    text: qsTr("Keep both")
                }

                RadioButton {
                    id: replace

                    text: qsTr("Replace mine")
                }

                RadioButton {
                    text: qsTr("Skip them")
                }
            }
        }

        footer: DialogButtonBox {
            Button {
                text: qsTr("Cancel")
                DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
            }

            Button {
                visible: !root.choosing
                text: qsTr("Import")
                variant: "primary"
                enabled: root.preview.ok === true && (root.preview.sessions ?? 0) > 0
                DialogButtonBox.buttonRole: DialogButtonBox.AcceptRole
            }
        }

        onAccepted: {
            const r = Sessions.applyImport(keepBoth.checked ? "keepBoth" : replace.checked
                                                              ? "replace" : "skip");
            if (r.ok)
                root.imported(r.imported);
        }
    }
}
