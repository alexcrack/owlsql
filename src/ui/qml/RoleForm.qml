// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// A PostgreSQL role's Definition tab in its object editor (specs/database-objects.md §3.6,
// decision 265): name, Can log in, a new password (never shown back: the field empties once it is
// applied or discarded), Valid until, Connection limit, the attributes, the comment, and the
// roles it is a member of and its members, each with the admin option. Each field goes to
// ObjectEditor.set(). Read-only while the object is locked or its DDL is edited by hand.
Item {
    id: root

    required property ObjectEditor editor
    readonly property bool editable: editor.lockReason === "" && !editor.handEdited
    readonly property var values: editor.values

    function focusName() {
        nameField.forceActiveFocus();
    }

    // A password applied or discarded leaves the field.
    Connections {
        target: root.editor

        function onEditsChanged() {
            if ((root.values.password ?? "") === "" && passwordField.text !== "")
                passwordField.clear();
        }
    }

    // One side of the role's memberships: the roles listed, each with Admin option and Remove,
    // and a field adding another.
    component Memberships: ColumnLayout {
        id: list

        // "memberOf" or "members".
        required property string field
        required property string title
        required property string hint
        readonly property var rows: root.values[field] ?? []

        spacing: Theme.space.xs

        function update(rows: var) {
            root.editor.set(list.field, rows);
        }

        Label {
            text: list.title
        }

        Label {
            Layout.fillWidth: true
            text: list.hint
            color: Theme.color.textMuted
            font: Theme.font.uiSmall
            wrapMode: Text.Wrap
        }

        Rectangle {
            Layout.fillWidth: true
            implicitHeight: rowsColumn.implicitHeight + 2 * Theme.space.xs
            color: Theme.color.bgCanvas
            border.color: Theme.color.borderSubtle
            radius: 4

            ColumnLayout {
                id: rowsColumn

                anchors.fill: parent
                anchors.margins: Theme.space.xs
                spacing: 0

                Label {
                    Layout.margins: Theme.space.xs
                    visible: list.rows.length === 0
                    text: qsTr("None")
                    color: Theme.color.textMuted
                    font: Theme.font.uiSmall
                }

                Repeater {
                    model: list.rows

                    RowLayout {
                        id: entry

                        required property var modelData
                        required property int index

                        objectName: "roleMembership_" + list.field + "_" + modelData.role
                        Layout.fillWidth: true
                        Layout.leftMargin: Theme.space.xs
                        spacing: Theme.space.s

                        Label {
                            Layout.fillWidth: true
                            text: entry.modelData.role
                            font: Theme.font.code
                            elide: Text.ElideRight
                        }

                        CheckBox {
                            objectName: "roleMembershipAdmin"
                            enabled: root.editable
                            text: qsTr("Admin option")
                            checked: entry.modelData.admin
                            onToggled: list.update(list.rows.map((m, i) => ({
                                role: m.role,
                                admin: i === entry.index ? checked : m.admin
                            })))
                        }

                        ToolButton {
                            objectName: "roleMembershipRemove"
                            enabled: root.editable
                            icon.name: "x"
                            ToolTip.text: qsTr("Remove")
                            onClicked: list.update(list.rows.filter((m, i) => i !== entry.index))
                        }
                    }
                }
            }
        }

        ChoiceField {
            objectName: "roleMembershipAdd_" + list.field
            Layout.fillWidth: true
            enabled: root.editable
            font: Theme.font.code
            filtering: true
            clearOnAccept: true
            // Not the role itself, nor one listed already.
            choices: root.editor.roles.filter(r => r !== (root.values.name ?? "") && !list.rows.some(
                                                       m => m.role === r))
            placeholderText: qsTr("Add a role")
            onAccepted: value => {
                const role = value.trim();
                if (role !== "" && !list.rows.some(m => m.role === role))
                    list.update(list.rows.concat([
                                                     {
                                                         role: role,
                                                         admin: false
                                                     }
                                                 ]));
            }
        }
    }

    ColumnLayout {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.margins: Theme.space.l
        spacing: Theme.space.l

        GridLayout {
            Layout.fillWidth: true
            columns: 2
            columnSpacing: Theme.space.m
            rowSpacing: Theme.space.s

            Label {
                text: qsTr("Name")
            }

            TextField {
                id: nameField

                objectName: "roleNameField"
                Layout.preferredWidth: 260
                enabled: root.editable
                text: root.values.name ?? ""
                placeholderText: qsTr("Role name")
                Accessible.name: placeholderText
                onEditingFinished: root.editor.set("name", text)
            }

            Item {
                implicitWidth: 1
            }

            CheckBox {
                objectName: "roleCanLogin"
                enabled: root.editable
                text: qsTr("Can log in")
                checked: root.values.canLogin ?? false
                onToggled: root.editor.set("canLogin", checked)
            }

            Label {
                text: qsTr("Password")
            }

            RowLayout {
                Layout.fillWidth: true
                spacing: Theme.space.m

                TextField {
                    id: passwordField

                    objectName: "rolePasswordField"
                    Layout.preferredWidth: 260
                    enabled: root.editable
                    echoMode: TextInput.Password
                    placeholderText: root.editor.creating ? qsTr("No password") : qsTr("Unchanged")
                    Accessible.name: qsTr("Password")
                    onTextEdited: root.editor.set("password", text)
                }

                Label {
                    objectName: "rolePasswordNote"
                    Layout.fillWidth: true
                    text: qsTr("Sent hashed (SCRAM-SHA-256), shown as ••• and never stored")
                    color: Theme.color.textMuted
                    font: Theme.font.uiSmall
                    elide: Text.ElideRight
                }
            }

            Label {
                text: qsTr("Valid until")
            }

            TextField {
                objectName: "roleValidUntil"
                Layout.preferredWidth: 260
                enabled: root.editable
                font: Theme.font.code
                text: root.values.validUntil ?? ""
                placeholderText: qsTr("Always (or 2030-12-31)")
                Accessible.name: qsTr("Valid until")
                onEditingFinished: {
                    if (text.trim() !== (root.values.validUntil ?? ""))
                        root.editor.set("validUntil", text);
                }
            }

            Label {
                text: qsTr("Connection limit")
            }

            TextField {
                objectName: "roleConnectionLimit"
                Layout.preferredWidth: 120
                enabled: root.editable
                font: Theme.font.code
                text: (root.values.connectionLimit ?? -1) < 0 ? "" : String(
                                                                    root.values.connectionLimit)
                placeholderText: qsTr("No limit")
                validator: IntValidator {
                    bottom: -1
                }
                Accessible.name: qsTr("Connection limit")
                onEditingFinished: root.editor.set("connectionLimit", text)
            }

            Label {
                Layout.alignment: Qt.AlignTop
                Layout.topMargin: Theme.space.xs
                text: qsTr("Attributes")
            }

            GridLayout {
                columns: 3
                columnSpacing: Theme.space.l
                rowSpacing: 0

                Repeater {
                    model: [
                        {
                            field: "superuser",
                            text: qsTr("Superuser")
                        },
                        {
                            field: "createDb",
                            text: qsTr("Create databases")
                        },
                        {
                            field: "createRole",
                            text: qsTr("Create roles")
                        },
                        {
                            field: "inherit",
                            text: qsTr("Inherit privileges")
                        },
                        {
                            field: "replication",
                            text: qsTr("Replication")
                        },
                        {
                            field: "bypassRls",
                            text: qsTr("Bypass RLS")
                        }
                    ]

                    CheckBox {
                        required property var modelData

                        objectName: "role_" + modelData.field
                        enabled: root.editable
                        text: modelData.text
                        checked: root.values[modelData.field] ?? false
                        onToggled: root.editor.set(modelData.field, checked)
                    }
                }
            }

            Label {
                text: qsTr("Comment")
            }

            TextField {
                objectName: "roleCommentField"
                Layout.fillWidth: true
                enabled: root.editable
                text: root.values.comment ?? ""
                placeholderText: qsTr("Comment")
                Accessible.name: qsTr("Comment")
                onEditingFinished: root.editor.set("comment", text)
            }
        }

        RowLayout {
            Layout.fillWidth: true
            spacing: Theme.space.xl

            Memberships {
                objectName: "roleMemberOf"
                Layout.fillWidth: true
                Layout.preferredWidth: 1
                Layout.alignment: Qt.AlignTop
                field: "memberOf"
                title: qsTr("Member of")
                hint: qsTr("Roles whose privileges it has. Admin option: it can grant them too.")
            }

            Memberships {
                objectName: "roleMembers"
                Layout.fillWidth: true
                Layout.preferredWidth: 1
                Layout.alignment: Qt.AlignTop
                field: "members"
                title: qsTr("Members")
                hint: qsTr("Roles that have its privileges. Admin option: they can grant it too.")
            }
        }
    }
}
