// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// A role's or user's Privileges tab (specs/database-objects.md §3.6). PostgreSQL (decision 268):
// the privileges it holds on databases and on the objects of the session's database, one grid
// per kind of object (rows: objects; columns: the privileges that kind takes; each cell a check
// box and its grant option, "G"), the objects added from a list; then the default privileges it
// gets on what other roles create later; and its column privileges, read-only. MySQL and MariaDB
// (decision 269): the server (*.*), databases, tables and views, and routines, GRANT OPTION a
// privilege of its own (no "G"); kinds with many privileges (the server, a database) list them
// as labeled check boxes rather than columns; no default privileges. Each change goes to
// ObjectEditor.set("privileges" / "defaultPrivileges"), staged with the rest of the account.
Item {
    id: root

    required property ObjectEditor editor
    readonly property bool editable: editor.lockReason === "" && !editor.handEdited &&
                                     !editor.applying
    readonly property var kinds: editor.privilegeKinds
    readonly property var defaultKinds: editor.defaultPrivilegeKinds
    readonly property var grants: editor.values.privileges ?? []
    readonly property var defaults: editor.values.defaultPrivileges ?? []
    readonly property var columnPrivileges: editor.values.columnPrivileges ?? []
    readonly property string roleName: editor.values.name ?? ""
    // MySQL / MariaDB: the grant option is GRANT OPTION, one privilege among the others.
    readonly property bool mysql: editor.accounts.hosts ?? false
    readonly property bool perPrivilegeOption: !(editor.accounts.grantOptionPrivilege ?? false)
    readonly property bool hasDefaults: Object.keys(defaultKinds).length > 0
    // A kind with more privileges than this lists them as labeled check boxes.
    readonly property int maxColumns: 8
    // Objects and defaults added, with nothing granted yet: shown until removed.
    property var added: []
    property var addedDefaults: []
    readonly property var rows: grants.concat(added.filter(a => !grants.some(g => objectKey(g) === objectKey(
                                                                                      a))))
    readonly property var defaultRows: defaults.concat(addedDefaults.filter(a => !defaults.some(d
                                                                                                => defaultKey(
                                                                                                       d) === defaultKey(
                                                                                                       a))))
    // The grids, by kind of object.
    readonly property var sections: [
        {
            title: qsTr("Server"),
            kinds: ["global"]
        },
        {
            title: qsTr("Databases"),
            kinds: ["database"]
        },
        {
            title: qsTr("Schemas"),
            kinds: ["schema"]
        },
        {
            title: qsTr("Tables and views"),
            kinds: ["table", "view", "matview"]
        },
        {
            title: qsTr("Sequences"),
            kinds: ["sequence"]
        },
        {
            title: qsTr("Functions and procedures"),
            kinds: ["function", "procedure"]
        }
    ]
    readonly property var kindNames: ({
                                          global: qsTr("server"),
                                          database: qsTr("database"),
                                          schema: qsTr("schema"),
                                          table: qsTr("table"),
                                          view: qsTr("view"),
                                          matview: qsTr("materialized view"),
                                          sequence: qsTr("sequence"),
                                          function: qsTr("function"),
                                          procedure: qsTr("procedure")
                                      })
    readonly property var objectNames: ({
                                            tables: qsTr("Tables"),
                                            sequences: qsTr("Sequences"),
                                            functions: qsTr("Functions"),
                                            types: qsTr("Types"),
                                            schemas: qsTr("Schemas")
                                        })
    // What Add offers: "table public.items", each object once.
    readonly property var objectChoices: editor.privilegeObjects.filter(o => !rows.some(r
                                                                                        => objectKey(
                                                                                               r) === objectKey(
                                                                                               o))).map(o
                                                                                                        => choiceText(
                                                                                                               o))

    readonly property int nameWidth: 240
    readonly property int cellWidth: 80
    // The widest grid (a table's eight privileges) with its margins and × button: narrower
    // panes scroll sideways.
    readonly property int gridWidth: nameWidth + 8 * cellWidth + Theme.size.controlSmall + 2
                                     * Theme.space.l

    function objectKey(r: var): string {
        return [r.kind, r.schema, r.name, r.arguments].join("\u0001");
    }

    function defaultKey(r: var): string {
        return [r.owner, r.schema, r.objects].join("\u0001");
    }

    function choiceText(o: var): string {
        return (kindNames[o.kind] ?? o.kind) + " " + o.label;
    }

    // `row` with `privilege` granted or not, and its grant option.
    function withPrivilege(row: var, privilege: string, granted: bool, grantable: bool): var {
        const out = Object.assign({}, row);
        out.privileges = (row.privileges ?? []).filter(p => p !== privilege).concat(granted
                                                                                    ? [privilege] :
                                                                                      []);
        out.grantable = (row.grantable ?? []).filter(p => p !== privilege).concat(granted
                                                                                  && grantable
                                                                                  ? [privilege] :
                                                                                    []);
        return out;
    }

    // Sets one cell of an object's or a default's row; rows left with nothing granted go.
    function setCell(field: string, row: var, privilege: string, granted: bool, grantable: bool) {
        const keyOf = field === "privileges" ? objectKey : defaultKey;
        const list = field === "privileges" ? grants : defaults;
        const key = keyOf(row);
        let found = false;
        const out = list.map(r => {
            if (keyOf(r) !== key)
                return r;
            found = true;
            return withPrivilege(r, privilege, granted, grantable);
        });
        if (!found)
            out.push(withPrivilege(row, privilege, granted, grantable));
        editor.set(field, out.filter(r => r.privileges.length > 0));
    }

    // Revokes all of a row's privileges, and takes it off the grid.
    function removeRow(field: string, row: var) {
        if (field === "privileges") {
            added = added.filter(a => objectKey(a) !== objectKey(row));
            editor.set(field, grants.filter(r => objectKey(r) !== objectKey(row)));
        } else {
            addedDefaults = addedDefaults.filter(a => defaultKey(a) !== defaultKey(row));
            editor.set(field, defaults.filter(r => defaultKey(r) !== defaultKey(row)));
        }
    }

    function addObject(text: string) {
        const object = editor.privilegeObjects.find(o => choiceText(o) === text.trim());
        if (!object || rows.some(r => objectKey(r) === objectKey(object)))
            return;
        added = added.concat([Object.assign({
                                                privileges: [],
                                                grantable: []
                                            }, object)]);
    }

    function addDefault(owner: string, schema: string, objects: string) {
        const row = {
            owner: owner,
            schema: objects === "schemas" ? "" : schema,
            objects: objects,
            privileges: [],
            grantable: []
        };
        if (owner === "" || defaultRows.some(r => defaultKey(r) === defaultKey(row)))
            return;
        addedDefaults = addedDefaults.concat([row]);
    }

    // A privilege's cell: granted, and with the grant option ("G": it can grant it to others).
    component Cell: RowLayout {
        id: cell

        required property string field
        required property var row
        required property string privilege
        // The privilege's name beside its check box (not in a grid's column).
        property bool labeled: field === "defaultPrivileges"
        readonly property bool granted: (row.privileges ?? []).includes(privilege)
        readonly property bool grantable: (row.grantable ?? []).includes(privilege)

        spacing: Theme.space.xxs

        CheckBox {
            objectName: "privilegeCell_" + cell.privilege
            enabled: root.editable
            checked: cell.granted
            text: cell.labeled ? cell.privilege : ""
            ToolTip.text: cell.privilege
            ToolTip.visible: hovered && !cell.labeled
            onToggled: root.setCell(cell.field, cell.row, cell.privilege, checked, false)
        }

        Rectangle {
            objectName: "privilegeGrantOption_" + cell.privilege
            implicitWidth: optionLabel.implicitWidth + 2 * Theme.space.xs
            implicitHeight: optionLabel.implicitHeight + Theme.space.xxs
            radius: 3
            visible: cell.granted && root.perPrivilegeOption
            color: cell.grantable ? Theme.color.accentSubtle : "transparent"
            border.color: cell.grantable ? Theme.color.accentLine : Theme.color.borderSubtle

            Label {
                id: optionLabel

                anchors.centerIn: parent
                text: "G"
                font: Theme.font.uiTiny
                color: cell.grantable ? Theme.color.accentText : Theme.color.textMuted
            }

            MouseArea {
                anchors.fill: parent
                enabled: root.editable
                hoverEnabled: true
                cursorShape: Qt.PointingHandCursor
                onClicked: root.setCell(cell.field, cell.row, cell.privilege, true, !cell.grantable)
                ToolTip.text: cell.grantable ? qsTr("With grant option: can grant %1 to others").arg(
                                                   cell.privilege) : qsTr("Give the grant option")
                ToolTip.visible: containsMouse
            }
        }
    }

    ScrollView {
        id: scroll

        anchors.fill: parent
        contentWidth: Math.max(availableWidth, root.gridWidth)

        ColumnLayout {
            width: Math.max(scroll.availableWidth, root.gridWidth)
            spacing: Theme.space.m

            Item {
                implicitHeight: Theme.space.xs
            }

            Label {
                Layout.fillWidth: true
                Layout.leftMargin: Theme.space.l
                Layout.rightMargin: Theme.space.l
                text: (root.mysql ? qsTr(
                                        "What %1 may do on the server, its databases, their tables and views, and their routines. GRANT OPTION lets it grant what it has on that object to others; each statement commits on its own.") :
                                    qsTr("What %1 may do on each database, and on the schemas and objects of the database this session is connected to. Privileges it holds as an owner aren't listed. Revoking removes only what this session's role granted (a superuser: the owner).")).arg(
                          root.roleName === "" ? qsTr("the account") : root.roleName)
                color: Theme.color.textMuted
                font: Theme.font.uiSmall
                wrapMode: Text.Wrap
            }

            ChoiceField {
                objectName: "privilegeAddObject"
                Layout.leftMargin: Theme.space.l
                Layout.preferredWidth: 420
                enabled: root.editable
                font: Theme.font.code
                filtering: true
                clearOnAccept: true
                choices: root.objectChoices
                placeholderText: qsTr("Add an object…")
                onAccepted: value => root.addObject(value)
            }

            Label {
                objectName: "privilegeNone"
                Layout.leftMargin: Theme.space.l
                visible: root.rows.length === 0
                text: qsTr("No privileges on any object.")
                color: Theme.color.textMuted
                font: Theme.font.uiSmall
            }

            Repeater {
                model: root.sections

                ColumnLayout {
                    id: section

                    required property var modelData
                    readonly property var sectionRows: root.rows.filter(r
                                                                        => section.modelData.kinds.includes(
                                                                               r.kind))
                    readonly property var privileges: root.kinds[section.modelData.kinds[0]] ?? []
                    // Too many for columns: each row lists them, labeled.
                    readonly property bool wide: privileges.length > root.maxColumns

                    objectName: "privilegeSection_" + modelData.kinds[0]
                    Layout.fillWidth: true
                    Layout.leftMargin: Theme.space.l
                    Layout.rightMargin: Theme.space.l
                    visible: sectionRows.length > 0
                    spacing: 0

                    // The header: the kind, then each privilege (in a grid).
                    RowLayout {
                        spacing: 0

                        Label {
                            Layout.preferredWidth: root.nameWidth
                            text: section.modelData.title
                            font: Theme.font.uiSmall
                            color: Theme.color.textSecondary
                        }

                        Repeater {
                            model: section.wide ? [] : section.privileges

                            Label {
                                required property string modelData

                                Layout.preferredWidth: root.cellWidth
                                text: modelData
                                font: Theme.font.uiTiny
                                color: Theme.color.textMuted
                                elide: Text.ElideRight
                            }
                        }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        implicitHeight: 1
                        color: Theme.color.borderSubtle
                    }

                    Repeater {
                        model: section.sectionRows

                        RowLayout {
                            id: objectRow

                            required property var modelData

                            objectName: "privilegeRow_" + modelData.label
                            Layout.fillWidth: section.wide
                            Layout.topMargin: section.wide ? Theme.space.xs : 0
                            spacing: 0
                            Layout.minimumHeight: Theme.size.row

                            Label {
                                Layout.preferredWidth: root.nameWidth
                                text: objectRow.modelData.label
                                font: Theme.font.code
                                elide: Text.ElideMiddle
                                ToolTip.text: root.choiceText(objectRow.modelData)
                                ToolTip.visible: nameArea.containsMouse && truncated

                                MouseArea {
                                    id: nameArea

                                    anchors.fill: parent
                                    hoverEnabled: true
                                    acceptedButtons: Qt.NoButton
                                }
                            }

                            Repeater {
                                model: section.wide ? [] : section.privileges

                                Item {
                                    id: slot

                                    required property string modelData

                                    Layout.preferredWidth: root.cellWidth
                                    implicitHeight: slotCell.implicitHeight

                                    Cell {
                                        id: slotCell

                                        field: "privileges"
                                        row: objectRow.modelData
                                        privilege: slot.modelData
                                    }
                                }
                            }

                            Flow {
                                Layout.fillWidth: true
                                visible: section.wide
                                spacing: Theme.space.s

                                Repeater {
                                    model: section.wide ? section.privileges : []

                                    Cell {
                                        required property string modelData

                                        field: "privileges"
                                        labeled: true
                                        row: objectRow.modelData
                                        privilege: modelData
                                    }
                                }
                            }

                            ToolButton {
                                objectName: "privilegeRowRemove"
                                enabled: root.editable
                                icon.name: "x"
                                ToolTip.text: qsTr("Revoke all")
                                onClicked: root.removeRow("privileges", objectRow.modelData)
                            }
                        }
                    }
                }
            }

            Label {
                objectName: "privilegeColumns"
                Layout.fillWidth: true
                Layout.leftMargin: Theme.space.l
                Layout.rightMargin: Theme.space.l
                visible: root.columnPrivileges.length > 0
                text: qsTr("Column privileges (not edited here):") + "\n"
                      + root.columnPrivileges.join("\n")
                font: Theme.font.uiSmall
                color: Theme.color.textSecondary
                wrapMode: Text.Wrap
            }

            Rectangle {
                Layout.fillWidth: true
                Layout.topMargin: Theme.space.s
                implicitHeight: 1
                visible: root.hasDefaults
                color: Theme.color.borderDefault
            }

            Label {
                Layout.leftMargin: Theme.space.l
                visible: root.hasDefaults
                text: qsTr("Default privileges")
            }

            Label {
                visible: root.hasDefaults
                Layout.fillWidth: true
                Layout.leftMargin: Theme.space.l
                Layout.rightMargin: Theme.space.l
                text: qsTr(
                          "What %1 gets on the objects another role creates from now on, in one schema or in every schema (ALTER DEFAULT PRIVILEGES).").arg(
                          root.roleName === "" ? qsTr("the role") : root.roleName)
                color: Theme.color.textMuted
                font: Theme.font.uiSmall
                wrapMode: Text.Wrap
            }

            Repeater {
                model: root.defaultRows

                RowLayout {
                    id: defaultRow

                    required property var modelData

                    objectName: "privilegeDefault_" + [modelData.owner, modelData.schema,
                        modelData.objects].join("_")
                    Layout.fillWidth: true
                    Layout.leftMargin: Theme.space.l
                    Layout.rightMargin: Theme.space.l
                    spacing: Theme.space.m

                    Label {
                        Layout.preferredWidth: root.nameWidth
                        text: qsTr("%1 · created by %2 · %3").arg(
                                  root.objectNames[defaultRow.modelData.objects]
                                  ?? defaultRow.modelData.objects).arg(
                                  defaultRow.modelData.owner).arg(defaultRow.modelData.schema
                                                                  === "" ? qsTr("every schema") :
                                                                           qsTr("in %1").arg(
                                                                               defaultRow.modelData.schema))
                        font: Theme.font.uiSmall
                        elide: Text.ElideRight
                    }

                    Flow {
                        Layout.fillWidth: true
                        spacing: Theme.space.s

                        Repeater {
                            model: root.defaultKinds[defaultRow.modelData.objects] ?? []

                            Cell {
                                required property string modelData

                                field: "defaultPrivileges"
                                row: defaultRow.modelData
                                privilege: modelData
                            }
                        }
                    }

                    ToolButton {
                        objectName: "privilegeDefaultRemove"
                        enabled: root.editable
                        icon.name: "x"
                        ToolTip.text: qsTr("Revoke all")
                        onClicked: root.removeRow("defaultPrivileges", defaultRow.modelData)
                    }
                }
            }

            // Adds a default: for whose objects, where, of what kind.
            RowLayout {
                visible: root.hasDefaults
                Layout.leftMargin: Theme.space.l
                Layout.rightMargin: Theme.space.l
                Layout.bottomMargin: Theme.space.l
                spacing: Theme.space.s

                ComboBox {
                    id: defaultObjects

                    objectName: "privilegeDefaultObjects"
                    enabled: root.editable
                    model: Object.keys(root.defaultKinds)
                    currentIndex: Math.max(0, model.indexOf("tables"))
                    displayText: root.objectNames[currentText] ?? currentText
                }

                Label {
                    text: qsTr("created by")
                }

                ComboBox {
                    id: defaultOwner

                    objectName: "privilegeDefaultOwner"
                    Layout.preferredWidth: 200
                    enabled: root.editable
                    model: root.editor.roles.filter(r => r !== root.roleName && !r.startsWith(
                                                             "pg_"))

                }

                ComboBox {
                    id: defaultSchema

                    objectName: "privilegeDefaultSchema"
                    Layout.preferredWidth: 200
                    enabled: root.editable && defaultObjects.currentText !== "schemas"
                    model: [qsTr("every schema")].concat(root.editor.schemas)
                }

                Button {
                    objectName: "privilegeDefaultAdd"
                    small: true
                    enabled: root.editable && defaultOwner.currentText !== ""
                    text: qsTr("Add")
                    onClicked: root.addDefault(defaultOwner.currentText, defaultSchema.currentIndex
                                               <= 0 ? "" : defaultSchema.currentText,
                                               defaultObjects.currentText)
                }
            }
        }
    }
}
