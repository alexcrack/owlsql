// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// A role's or user's Definition tab in its object editor (specs/database-objects.md §3.6).
// PostgreSQL's roles (decision 265): name, Can log in, a new password (never shown back: the
// field empties once it is applied or discarded), Valid until, Connection limit, the attributes,
// the comment, and the roles it is a member of and its members, each with the admin option.
// MySQL / MariaDB (decision 266): a user's name and host, password, authentication plugin,
// lock, password expiry and lifetime, hourly limits, comment (MySQL 8) and roles granted, which
// can be its default ones; a role's name (and host on MySQL), and its roles and members. Each
// field goes to ObjectEditor.set(). Read-only while the object is locked or its DDL is edited
// by hand.
Item {
    id: root

    required property ObjectEditor editor
    readonly property bool editable: editor.lockReason === "" && !editor.handEdited
    readonly property var values: editor.values
    readonly property var accounts: editor.accounts
    // MySQL / MariaDB: accounts with hosts, users as well as roles.
    readonly property bool mysql: accounts.hosts ?? false
    readonly property bool isUser: editor.kind === "user"
    readonly property bool hosted: isUser || (accounts.roleHosts ?? false)
    // MySQL and MariaDB can't rename a role.
    readonly property bool renamable: editor.creating || !mysql || isUser
    readonly property var defaultRoles: values.defaultRoles ?? []
    // How memberships name it: name@host for a MySQL account.
    readonly property string accountName: mysql && hosted ? (values.name ?? "") + "@" + (
                                                                values.host ?? "") : (values.name
                                                                                      ?? "")

    function focusName() {
        nameField.forceActiveFocus();
    }

    function setDefault(role: string, on: bool) {
        let roles = root.defaultRoles.filter(r => r !== role);
        if (on)
            roles = (root.accounts.singleDefaultRole ?? false) ? [role] : roles.concat([role]);
        root.editor.set("defaultRoles", roles);
    }

    // A password applied or discarded leaves the field.
    Connections {
        target: root.editor

        function onEditsChanged() {
            if ((root.values.password ?? "") === "" && passwordField.text !== "")
                passwordField.clear();
        }
    }

    // One side of the role's memberships: the roles listed, each with Admin option (and, for a
    // MySQL user, Default) and Remove, and a field adding another.
    component Memberships: ColumnLayout {
        id: list

        // "memberOf" or "members".
        required property string field
        required property string title
        required property string hint
        required property var choices
        readonly property var rows: root.values[field] ?? []
        readonly property bool defaults: field === "memberOf" && root.isUser && (
                                             root.accounts.defaultRoles ?? false)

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
                            objectName: "roleMembershipDefault"
                            visible: list.defaults
                            enabled: root.editable
                            text: qsTr("Default")
                            checked: root.defaultRoles.includes(entry.modelData.role)
                            ToolTip.text: qsTr("Active when it logs in")
                            ToolTip.visible: hovered
                            onToggled: root.setDefault(entry.modelData.role, checked)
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
            choices: list.choices.filter(r => r !== root.accountName && !list.rows.some(m => m.role
                                                                                             === r))
            placeholderText: list.field === "members" && root.mysql ? qsTr("Add a user or role") : qsTr(
                                                                          "Add a role")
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

    // A whole number field: empty for `none` (-1 or 0, as the field has it).
    component NumberField: TextField {
        id: number

        required property string field
        property int none: 0

        Layout.preferredWidth: 140
        enabled: root.editable
        font: Theme.font.code
        text: (root.values[field] ?? none) <= none ? "" : String(root.values[field])
        placeholderText: qsTr("No limit")
        validator: IntValidator {
            bottom: 0
        }
        onEditingFinished: root.editor.set(number.field, text === "" ? number.none : Number(text))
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

            RowLayout {
                spacing: Theme.space.s

                TextField {
                    id: nameField

                    objectName: "roleNameField"
                    Layout.preferredWidth: 260
                    enabled: root.editable && root.renamable
                    text: root.values.name ?? ""
                    placeholderText: root.isUser ? qsTr("User name") : qsTr("Role name")
                    Accessible.name: placeholderText
                    onEditingFinished: root.editor.set("name", text)
                }

                Label {
                    visible: root.mysql && root.hosted
                    text: "@"
                }

                TextField {
                    objectName: "roleHostField"
                    visible: root.mysql && root.hosted
                    Layout.preferredWidth: 160
                    enabled: root.editable && root.renamable
                    font: Theme.font.code
                    text: root.values.host ?? ""
                    placeholderText: qsTr("Host (% for any)")
                    Accessible.name: qsTr("Host")
                    ToolTip.text: qsTr("Where it connects from: % for any host, localhost, an "
                                       + "address or a pattern (192.168.1.%)")
                    ToolTip.visible: hovered
                    onEditingFinished: root.editor.set("host", text)
                }
            }

            Item {
                visible: !root.mysql
                implicitWidth: 1
            }

            CheckBox {
                objectName: "roleCanLogin"
                visible: !root.mysql
                enabled: root.editable
                text: qsTr("Can log in")
                checked: root.values.canLogin ?? false
                onToggled: root.editor.set("canLogin", checked)
            }

            Label {
                visible: !root.mysql || root.isUser
                text: qsTr("Password")
            }

            RowLayout {
                visible: !root.mysql || root.isUser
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
                    readonly property bool plain: root.mysql && (root.accounts.plainPassword
                                                                 ?? false)
                    text: !root.mysql ? qsTr("Sent hashed (SCRAM-SHA-256), shown as ••• and never "
                                             + "stored") : plain ? qsTr("Sent as typed over a "
                                                                        + "connection that isn't "
                                                                        + "encrypted; shown as ••• "
                                                                        + "and never stored") : qsTr(
                                                                       "Sent as typed, shown as "
                                                                       + "••• and never stored")
                    color: plain ? Theme.color.warning : Theme.color.textMuted
                    font: Theme.font.uiSmall
                    elide: Text.ElideRight
                }
            }

            Label {
                visible: root.mysql && root.isUser
                text: qsTr("Authentication")
            }

            ComboBox {
                id: pluginBox

                // "" first: the server's default.
                readonly property var plugins: {
                    const list = [""].concat(root.editor.authPlugins);
                    const current = root.values.authPlugin ?? "";
                    return list.includes(current) ? list : list.concat([current]);
                }

                // The plugin's row; set again whenever the list is made anew (a new model resets
                // the box's index, which would leave a binding behind).
                readonly property int wanted: Math.max(0, plugins.indexOf(root.values.authPlugin
                                                                          ?? ""))

                objectName: "roleAuthPlugin"
                visible: root.mysql && root.isUser
                Layout.preferredWidth: 260
                enabled: root.editable
                model: plugins.map(p => p === "" ? qsTr("Server default") : p)
                currentIndex: wanted
                onWantedChanged: currentIndex = wanted
                onModelChanged: currentIndex = wanted
                Accessible.name: qsTr("Authentication plugin")
                onActivated: index => root.editor.set("authPlugin", pluginBox.plugins[index])
            }

            Label {
                visible: !root.mysql
                text: qsTr("Valid until")
            }

            TextField {
                objectName: "roleValidUntil"
                visible: !root.mysql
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
                visible: !root.mysql
                text: qsTr("Connection limit")
            }

            TextField {
                objectName: "roleConnectionLimit"
                visible: !root.mysql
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
                visible: !root.mysql
                Layout.alignment: Qt.AlignTop
                Layout.topMargin: Theme.space.xs
                text: qsTr("Attributes")
            }

            GridLayout {
                visible: !root.mysql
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
                visible: root.mysql && root.isUser
                Layout.alignment: Qt.AlignTop
                Layout.topMargin: Theme.space.xs
                text: qsTr("Account")
            }

            ColumnLayout {
                visible: root.mysql && root.isUser
                spacing: 0

                CheckBox {
                    objectName: "roleLocked"
                    enabled: root.editable
                    text: qsTr("Locked (can't log in)")
                    checked: root.values.locked ?? false
                    onToggled: root.editor.set("locked", checked)
                }

                CheckBox {
                    objectName: "rolePasswordExpired"
                    enabled: root.editable
                    text: qsTr("Password expired (to be changed at the next login)")
                    checked: root.values.passwordExpired ?? false
                    onToggled: root.editor.set("passwordExpired", checked)
                }
            }

            Label {
                visible: root.mysql && root.isUser && (root.accounts.passwordLifetime ?? false)
                text: qsTr("Password lifetime")
            }

            RowLayout {
                visible: root.mysql && root.isUser && (root.accounts.passwordLifetime ?? false)
                spacing: Theme.space.s

                readonly property int lifetime: root.values.passwordLifetime ?? -1

                ComboBox {
                    id: lifetimeBox

                    objectName: "rolePasswordLifetime"
                    Layout.preferredWidth: 180
                    enabled: root.editable
                    model: [qsTr("Server default"), qsTr("Never expires"), qsTr("Expires after")]
                    currentIndex: parent.lifetime < 0 ? 0 : parent.lifetime === 0 ? 1 : 2
                    Accessible.name: qsTr("Password lifetime")
                    onActivated: index => root.editor.set("passwordLifetime", index === 0 ? -1 :
                                                                                            index === 1
                                                                                            ? 0 : 90)
                }

                TextField {
                    objectName: "rolePasswordLifetimeDays"
                    visible: lifetimeBox.currentIndex === 2
                    Layout.preferredWidth: 80
                    enabled: root.editable
                    font: Theme.font.code
                    text: parent.lifetime > 0 ? String(parent.lifetime) : ""
                    validator: IntValidator {
                        bottom: 1
                    }
                    Accessible.name: qsTr("Days")
                    onEditingFinished: {
                        if (text !== "")
                            root.editor.set("passwordLifetime", Number(text));
                    }
                }

                Label {
                    visible: lifetimeBox.currentIndex === 2
                    text: qsTr("days")
                }
            }

            Label {
                visible: root.mysql && root.isUser
                Layout.alignment: Qt.AlignTop
                Layout.topMargin: Theme.space.xs
                text: qsTr("Limits")
            }

            GridLayout {
                visible: root.mysql && root.isUser
                columns: 4
                columnSpacing: Theme.space.m
                rowSpacing: Theme.space.xs

                Label {
                    text: qsTr("Queries per hour")
                    font: Theme.font.uiSmall
                }

                NumberField {
                    objectName: "roleMaxQueries"
                    field: "maxQueries"
                    Accessible.name: qsTr("Queries per hour")
                }

                Label {
                    text: qsTr("Updates per hour")
                    font: Theme.font.uiSmall
                }

                NumberField {
                    objectName: "roleMaxUpdates"
                    field: "maxUpdates"
                    Accessible.name: qsTr("Updates per hour")
                }

                Label {
                    text: qsTr("Connections per hour")
                    font: Theme.font.uiSmall
                }

                NumberField {
                    objectName: "roleMaxConnections"
                    field: "maxConnections"
                    Accessible.name: qsTr("Connections per hour")
                }

                Label {
                    text: qsTr("Simultaneous connections")
                    font: Theme.font.uiSmall
                }

                NumberField {
                    objectName: "roleMaxUserConnections"
                    field: "maxUserConnections"
                    placeholderText: qsTr("Server default")
                    Accessible.name: qsTr("Simultaneous connections")
                }
            }

            Label {
                visible: !root.mysql || (root.accounts.comments ?? false)
                text: qsTr("Comment")
            }

            TextField {
                objectName: "roleCommentField"
                visible: !root.mysql || (root.accounts.comments ?? false)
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
            // MySQL 5.7 has no roles.
            visible: !root.mysql || (root.accounts.roles ?? false)

            Memberships {
                objectName: "roleMemberOf"
                Layout.fillWidth: true
                Layout.preferredWidth: 1
                Layout.alignment: Qt.AlignTop
                field: "memberOf"
                choices: root.editor.roles
                title: root.mysql && root.isUser ? qsTr("Roles") : qsTr("Member of")
                hint: !(root.mysql && root.isUser) ? qsTr("Roles whose privileges it has. Admin "
                                                          + "option: it can grant them too.") : (
                                                         root.accounts.defaultRoles ?? false) ? qsTr(
                                                                                                    "Roles it can use. Admin option: it "
                                                                                                    + "can grant them too. Default: active "
                                                                                                    + "when it logs in.") :
                                                                                                qsTr("Roles it can use. Admin option: it "
                                                                                                     + "can grant them too.")
            }

            Memberships {
                objectName: "roleMembers"
                visible: !root.isUser
                Layout.fillWidth: true
                Layout.preferredWidth: 1
                Layout.alignment: Qt.AlignTop
                field: "members"
                choices: root.mysql ? root.editor.users.concat(root.editor.roles) :
                                      root.editor.roles
                title: qsTr("Members")
                hint: root.mysql ? qsTr("Users and roles that have its privileges. Admin option: "
                                        + "they can grant it too.") : qsTr(
                                       "Roles that have its privileges. Admin option: they can "
                                       + "grant it too.")
            }
        }
    }
}
