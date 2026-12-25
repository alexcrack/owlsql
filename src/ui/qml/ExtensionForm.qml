// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// A PostgreSQL extension's Definition tab in its object editor (specs/database-objects.md §3.5,
// decision 263): the extension (picked from what the server has while creating, fixed after), its
// schema (moved only when it is relocatable), its version (the default or another while creating,
// an update after), Cascade while creating, and the comment. Each field goes to ObjectEditor.set().
// Read-only while the object is locked or its DDL is edited by hand.
Item {
    id: root

    required property ObjectEditor editor
    readonly property bool editable: editor.lockReason === "" && !editor.handEdited
    readonly property var values: editor.values
    readonly property bool creating: editor.creating
    // The picked extension as the server offers it ({} until one is picked).
    readonly property var available: editor.extensions.find(e => e.name === (values.name ?? "")) ?? (
                                         {})
    // The schema its control file fixes ("" when it can go in any).
    readonly property string fixedSchema: creating ? available.schema ?? "" : ""
    readonly property bool schemaEditable: editable && (creating ? fixedSchema === "" : (
                                                                       values.relocatable ?? false))
    // Versions to pick: while creating "" (the default) and the versions it has; after, the
    // installed one and those an update reaches.
    readonly property var versions: creating ? [""].concat(available.versions ?? []) : [original.version
                                                                                        ?? ""].concat(
                                                   original.updates ?? [])
    readonly property var original: editor.original

    function focusName() {
        nameField.forceActiveFocus();
    }

    function versionText(version: string): string {
        if (root.creating)
            return version === "" ? qsTr("Default (%1)").arg(root.available.defaultVersion ?? "…") :
                                    version;
        return version === (root.original.version ?? "") ? qsTr("%1 (installed)").arg(version) : qsTr(
                                                               "Update to %1").arg(version);
    }

    GridLayout {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.margins: Theme.space.l
        columns: 2
        columnSpacing: Theme.space.m
        rowSpacing: Theme.space.s

        Label {
            text: qsTr("Extension")
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: Theme.space.m

            ChoiceField {
                id: nameField

                objectName: "extensionNameField"
                Layout.preferredWidth: 260
                enabled: root.editable && root.creating
                font: Theme.font.code
                // Not the ones already created.
                choices: root.editor.extensions.filter(e => (e.installedVersion ?? "") === "").map(
                e => e.name)
                filtering: true
                text: root.values.name ?? ""
                placeholderText: qsTr("Pick an extension")
                onAccepted: value => {
                    if (value.trim() === (root.values.name ?? ""))
                        return;
                    root.editor.set("name", value);
                    // Its own default version, in the schema its control file fixes if any.
                    root.editor.set("version", "");
                    root.editor.set("schema", root.fixedSchema);
                }
            }

            Label {
                objectName: "extensionDescription"
                Layout.fillWidth: true
                text: root.available.comment ?? ""
                color: Theme.color.textMuted
                font: Theme.font.uiSmall
                elide: Text.ElideRight
            }
        }

        Label {
            text: qsTr("Schema")
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: Theme.space.m

            ChoiceField {
                objectName: "extensionSchema"
                Layout.preferredWidth: 260
                enabled: root.schemaEditable
                font: Theme.font.code
                choices: root.editor.schemas
                filtering: true
                text: root.values.schema ?? ""
                placeholderText: qsTr("First schema of the search path")
                onAccepted: value => {
                    if (value.trim() !== (root.values.schema ?? ""))
                        root.editor.set("schema", value);
                }
            }

            Label {
                objectName: "extensionSchemaNote"
                Layout.fillWidth: true
                text: root.fixedSchema !== "" ? qsTr("Its control file puts it in this schema") :
                                                !root.creating && !(root.values.relocatable
                                                                    ?? false) ? qsTr(
                                                                                    "Not relocatable: it stays in its schema") :
                                                                                ""
                color: Theme.color.textMuted
                font: Theme.font.uiSmall
                elide: Text.ElideRight
            }
        }

        Label {
            text: qsTr("Version")
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: Theme.space.m

            ComboBox {
                objectName: "extensionVersion"
                Layout.preferredWidth: 260
                enabled: root.editable && root.versions.length > 1
                model: root.versions.map(v => root.versionText(v))
                currentIndex: Math.max(0, root.versions.indexOf(root.values.version ?? ""))
                Accessible.name: qsTr("Version")
                onActivated: index => root.editor.set("version", root.versions[index])
            }

            Label {
                objectName: "extensionVersionNote"
                Layout.fillWidth: true
                visible: !root.creating
                text: (root.original.updates ?? []).length > 0 ? qsTr(
                                                                     "Updating runs the extension's update scripts") :
                                                                 qsTr("No update available")
                color: Theme.color.textMuted
                font: Theme.font.uiSmall
                elide: Text.ElideRight
            }
        }

        Item {
            visible: root.creating
            implicitWidth: 1
        }

        CheckBox {
            objectName: "extensionCascade"
            visible: root.creating
            enabled: root.editable
            text: qsTr("Cascade: create the extensions it requires too")
            checked: root.values.cascade ?? false
            onToggled: root.editor.set("cascade", checked)
        }

        Label {
            text: qsTr("Comment")
        }

        TextField {
            objectName: "extensionCommentField"
            Layout.fillWidth: true
            enabled: root.editable
            text: root.values.comment ?? ""
            placeholderText: qsTr("Comment")
            Accessible.name: qsTr("Comment")
            onEditingFinished: root.editor.set("comment", text)
        }
    }
}
