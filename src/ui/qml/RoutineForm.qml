// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// A function's or procedure's Definition tab in its object editor (specs/database-objects.md
// §3.2, decision 258): name, what a function returns, the language, the engine's options and
// characteristics, the comment, and the body below. The arguments have their own tab
// (RoutineArguments). Each field goes to ObjectEditor.set(); the engine's features say which
// fields show. Read-only while the object is locked or its DDL is edited by hand.
Item {
    id: root

    required property ObjectEditor editor
    readonly property bool editable: editor.lockReason === "" && !editor.handEdited
    readonly property var features: editor.features
    readonly property var values: editor.values
    readonly property bool isFunction: editor.kind === "function"
    // PostgreSQL's options (volatility, parallel…) or MySQL's characteristics.
    readonly property bool options: features.routineOptions ?? false
    readonly property bool characteristics: features.routineCharacteristics ?? false

    // What a function returns: a type, a set of it, or a table (its columns are the TABLE rows
    // of the Arguments tab).
    readonly property string returnKind: (values.returnsTable ?? []).length > 0 ? "table" : (
                                                                                      values.returnType
                                                                                      ?? "").toUpperCase(
                                                                                      ).startsWith(
                                                                                      "SETOF ")
                                                                                  ? "setof" : "type"
    readonly property string returnTypeName: root.returnKind === "setof" ? (values.returnType
                                                                            ?? "").substring(6) :
                                                                           values.returnType ?? ""
    readonly property var returnKinds: options ? [
                                                     {
                                                         text: qsTr("Type"),
                                                         value: "type"
                                                     },
                                                     {
                                                         text: qsTr("Set of"),
                                                         value: "setof"
                                                     },
                                                     {
                                                         text: qsTr("Table"),
                                                         value: "table"
                                                     }
                                                 ] : [
                                                     {
                                                         text: qsTr("Type"),
                                                         value: "type"
                                                     }
                                                 ]
    readonly property var volatilities: [
        {
            text: qsTr("Volatile"),
            value: "VOLATILE"
        },
        {
            text: qsTr("Stable"),
            value: "STABLE"
        },
        {
            text: qsTr("Immutable"),
            value: "IMMUTABLE"
        }
    ]
    readonly property var parallels: [
        {
            text: qsTr("Unsafe"),
            value: "UNSAFE"
        },
        {
            text: qsTr("Restricted"),
            value: "RESTRICTED"
        },
        {
            text: qsTr("Safe"),
            value: "SAFE"
        }
    ]
    readonly property var dataAccesses: [
        {
            text: qsTr("Not set"),
            value: ""
        },
        {
            text: qsTr("Contains SQL"),
            value: "CONTAINS SQL"
        },
        {
            text: qsTr("No SQL"),
            value: "NO SQL"
        },
        {
            text: qsTr("Reads SQL data"),
            value: "READS SQL DATA"
        },
        {
            text: qsTr("Modifies SQL data"),
            value: "MODIFIES SQL DATA"
        }
    ]
    readonly property var securities: [
        {
            text: qsTr("Not set"),
            value: ""
        },
        {
            text: qsTr("Definer"),
            value: "DEFINER"
        },
        {
            text: qsTr("Invoker"),
            value: "INVOKER"
        }
    ]

    function focusName() {
        nameField.forceActiveFocus();
    }

    function indexOf(choices: var, value: string): int {
        return Math.max(0, choices.findIndex(c => c.value === (value ?? "")));
    }

    // Returns: a type, a set of one, or a table with one column to start from.
    function setReturnKind(kind: string) {
        if (kind === root.returnKind)
            return;
        const type = root.returnTypeName !== "" ? root.returnTypeName : "integer";
        if (kind === "table") {
            root.editor.set("returnType", "");
            root.editor.set("returnsTable", [
                                {
                                    name: "result",
                                    type: type
                                }
                            ]);
            return;
        }
        if (root.returnKind === "table")
            root.editor.set("returnsTable", []);
        root.editor.set("returnType", kind === "setof" ? "SETOF " + type : type);
    }

    function setReturnType(type: string) {
        const t = type.trim();
        root.editor.set("returnType", root.returnKind === "setof" ? "SETOF " + t : t);
    }

    // "name=value; name=value" → ["name=value", …]
    function configList(text: string): var {
        return text.split(";").map(t => t.trim()).filter(t => t !== "");
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: 0

        GridLayout {
            Layout.fillWidth: true
            Layout.margins: Theme.space.l
            columns: 4
            columnSpacing: Theme.space.m
            rowSpacing: Theme.space.s

            Label {
                text: qsTr("Name")
            }

            TextField {
                id: nameField

                objectName: "routineNameField"
                Layout.preferredWidth: 260
                enabled: root.editable
                text: root.values.name ?? ""
                placeholderText: root.isFunction ? qsTr("Function name") : qsTr("Procedure name")
                Accessible.name: placeholderText
                onEditingFinished: root.editor.set("name", text)
            }

            Label {
                text: root.editor.driverId === "postgres" ? qsTr("Schema") : qsTr("Database")
                color: Theme.color.textSecondary
            }

            Label {
                Layout.fillWidth: true
                text: root.values.schema ?? ""
                font: Theme.font.code
                color: Theme.color.textSecondary
                elide: Text.ElideRight
            }

            Label {
                visible: root.isFunction
                text: qsTr("Returns")
            }

            RowLayout {
                Layout.columnSpan: 3
                Layout.fillWidth: true
                visible: root.isFunction
                spacing: Theme.space.m

                ComboBox {
                    objectName: "routineReturnKind"
                    visible: root.options
                    enabled: root.editable
                    model: root.returnKinds
                    textRole: "text"
                    valueRole: "value"
                    currentIndex: root.indexOf(root.returnKinds, root.returnKind)
                    Accessible.name: qsTr("What the function returns")
                    onActivated: root.setReturnKind(currentValue)
                }

                ChoiceField {
                    objectName: "routineReturnType"
                    Layout.preferredWidth: 260
                    visible: root.returnKind !== "table"
                    enabled: root.editable
                    font: Theme.font.code
                    choices: root.editor.types
                    filtering: true
                    text: root.returnTypeName
                    placeholderText: qsTr("Type")
                    onAccepted: value => {
                        if (value.trim() !== root.returnTypeName)
                            root.setReturnType(value);
                    }
                }

                Label {
                    Layout.fillWidth: true
                    visible: root.returnKind === "table"
                    text: qsTr("The table's columns are the Table rows of the Arguments tab.")
                    font: Theme.font.uiSmall
                    color: Theme.color.textMuted
                    elide: Text.ElideRight
                }

                Item {
                    Layout.fillWidth: true
                    visible: root.returnKind !== "table"
                }
            }

            Label {
                visible: root.options
                text: qsTr("Language")
            }

            ChoiceField {
                objectName: "routineLanguage"
                Layout.columnSpan: 3
                Layout.preferredWidth: 200
                visible: root.options
                enabled: root.editable
                font: Theme.font.code
                choices: root.editor.languages
                text: root.values.language ?? ""
                placeholderText: qsTr("Language")
                onAccepted: value => {
                    if (value.trim() !== (root.values.language ?? ""))
                        root.editor.set("language", value);
                }
            }

            // PostgreSQL: how the planner may treat the function; who it runs as.
            Label {
                visible: root.options
                text: qsTr("Behavior")
            }

            Flow {
                Layout.columnSpan: 3
                Layout.fillWidth: true
                visible: root.options
                spacing: Theme.space.m

                RowLayout {
                    visible: root.isFunction
                    spacing: Theme.space.s

                    Label {
                        text: qsTr("Volatility")
                        color: Theme.color.textSecondary
                    }

                    ComboBox {
                        objectName: "routineVolatility"
                        enabled: root.editable
                        model: root.volatilities
                        textRole: "text"
                        valueRole: "value"
                        currentIndex: root.indexOf(root.volatilities, root.values.volatility)
                        Accessible.name: qsTr("Volatility")
                        onActivated: root.editor.set("volatility", currentValue)
                    }
                }

                RowLayout {
                    visible: root.isFunction
                    spacing: Theme.space.s

                    Label {
                        text: qsTr("Parallel")
                        color: Theme.color.textSecondary
                    }

                    ComboBox {
                        objectName: "routineParallel"
                        enabled: root.editable
                        model: root.parallels
                        textRole: "text"
                        valueRole: "value"
                        currentIndex: root.indexOf(root.parallels, root.values.parallel)
                        Accessible.name: qsTr("Parallel safety")
                        onActivated: root.editor.set("parallel", currentValue)
                    }
                }

                CheckBox {
                    objectName: "routineStrict"
                    visible: root.isFunction
                    enabled: root.editable
                    text: qsTr("Strict")
                    checked: root.values.strict ?? false
                    ToolTip.visible: hovered
                    ToolTip.delay: 500
                    ToolTip.text: qsTr("Returns NULL without running when an argument is NULL")
                    onToggled: root.editor.set("strict", checked)
                }

                CheckBox {
                    objectName: "routineLeakproof"
                    visible: root.isFunction
                    enabled: root.editable
                    text: qsTr("Leakproof")
                    checked: root.values.leakproof ?? false
                    onToggled: root.editor.set("leakproof", checked)
                }

                CheckBox {
                    objectName: "routineSecurityDefiner"
                    enabled: root.editable
                    text: qsTr("Security definer")
                    checked: root.values.securityDefiner ?? false
                    ToolTip.visible: hovered
                    ToolTip.delay: 500
                    ToolTip.text: qsTr("Runs with its owner's privileges, not the caller's")
                    onToggled: root.editor.set("securityDefiner", checked)
                }
            }

            Label {
                visible: root.options && root.isFunction
                text: qsTr("Cost")
            }

            RowLayout {
                Layout.columnSpan: 3
                visible: root.options && root.isFunction
                spacing: Theme.space.m

                TextField {
                    objectName: "routineCost"
                    Layout.preferredWidth: 100
                    enabled: root.editable
                    text: (root.values.cost ?? 0) > 0 ? String(root.values.cost) : ""
                    placeholderText: qsTr("Default")
                    validator: DoubleValidator {
                        bottom: 0
                    }
                    Accessible.name: qsTr("Estimated cost")
                    onEditingFinished: root.editor.set("cost", text === "" ? 0 : Number(text))
                }

                Label {
                    visible: root.returnKind !== "type"
                    text: qsTr("Rows")
                    color: Theme.color.textSecondary
                }

                TextField {
                    objectName: "routineRows"
                    Layout.preferredWidth: 100
                    visible: root.returnKind !== "type"
                    enabled: root.editable
                    text: (root.values.rows ?? 0) > 0 ? String(root.values.rows) : ""
                    placeholderText: qsTr("Default")
                    validator: DoubleValidator {
                        bottom: 0
                    }
                    Accessible.name: qsTr("Estimated rows")
                    onEditingFinished: root.editor.set("rows", text === "" ? 0 : Number(text))
                }
            }

            Label {
                visible: root.options
                text: qsTr("Settings")
            }

            TextField {
                objectName: "routineConfig"
                Layout.columnSpan: 3
                Layout.fillWidth: true
                Layout.maximumWidth: 640
                visible: root.options
                enabled: root.editable
                font: Theme.font.code
                text: (root.values.config ?? []).join("; ")
                placeholderText: qsTr("search_path=public; work_mem=64MB")
                Accessible.name: qsTr("Settings while it runs (SET)")
                onEditingFinished: {
                    const lines = root.configList(text);
                    if (lines.join(";") !== (root.values.config ?? []).join(";"))
                        root.editor.set("config", lines);
                }
            }

            // MySQL: what the routine does with data, and whose privileges it runs with.
            Label {
                visible: root.characteristics
                text: qsTr("Characteristics")
            }

            RowLayout {
                Layout.columnSpan: 3
                Layout.fillWidth: true
                visible: root.characteristics
                spacing: Theme.space.m

                CheckBox {
                    objectName: "routineDeterministic"
                    enabled: root.editable
                    text: qsTr("Deterministic")
                    checked: root.values.deterministic ?? false
                    onToggled: root.editor.set("deterministic", checked)
                }

                Label {
                    text: qsTr("Data access")
                    color: Theme.color.textSecondary
                }

                ComboBox {
                    objectName: "routineDataAccess"
                    enabled: root.editable
                    model: root.dataAccesses
                    textRole: "text"
                    valueRole: "value"
                    currentIndex: root.indexOf(root.dataAccesses, root.values.dataAccess)
                    Accessible.name: qsTr("Data access")
                    onActivated: root.editor.set("dataAccess", currentValue)
                }

                Label {
                    text: qsTr("SQL security")
                    color: Theme.color.textSecondary
                }

                ComboBox {
                    objectName: "routineSqlSecurity"
                    enabled: root.editable
                    model: root.securities
                    textRole: "text"
                    valueRole: "value"
                    currentIndex: root.indexOf(root.securities, root.values.sqlSecurity)
                    Accessible.name: qsTr("SQL security")
                    onActivated: root.editor.set("sqlSecurity", currentValue)
                }

                Item {
                    Layout.fillWidth: true
                }
            }

            Label {
                visible: root.characteristics
                text: qsTr("Definer")
            }

            TextField {
                objectName: "routineDefinerField"
                Layout.columnSpan: 3
                Layout.preferredWidth: 260
                visible: root.characteristics
                enabled: root.editable
                text: root.values.definer ?? ""
                placeholderText: qsTr("user@host, or CURRENT_USER")
                Accessible.name: qsTr("Definer")
                onEditingFinished: root.editor.set("definer", text)
            }

            Label {
                text: qsTr("Comment")
            }

            TextField {
                objectName: "routineCommentField"
                Layout.columnSpan: 3
                Layout.fillWidth: true
                enabled: root.editable
                text: root.values.comment ?? ""
                placeholderText: qsTr("Comment")
                Accessible.name: qsTr("Comment")
                onEditingFinished: root.editor.set("comment", text)
            }
        }

        Rectangle {
            Layout.fillWidth: true
            implicitHeight: 1
            color: Theme.color.borderDefault
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.leftMargin: Theme.space.l
            Layout.rightMargin: Theme.space.l
            Layout.topMargin: Theme.space.s
            spacing: Theme.space.m

            Label {
                Layout.fillWidth: true
                text: root.values.standardBody ?? false ? qsTr(
                                                              "Body (SQL-standard: BEGIN ATOMIC … END, or RETURN …)") :
                                                          root.options ? qsTr(
                                                                             "Body (what goes between the dollar quotes)") :
                                                                         qsTr("Body")
                font: Theme.font.uiSmall
                color: Theme.color.textMuted
                elide: Text.ElideRight
            }

            CheckBox {
                objectName: "routineStandardBody"
                visible: root.options && (root.values.language ?? "") === "sql"
                enabled: root.editable
                text: qsTr("SQL-standard body")
                checked: root.values.standardBody ?? false
                ToolTip.visible: hovered
                ToolTip.delay: 500
                ToolTip.text: qsTr(
                                  "Written as it is, without quotes; checked when it is created (PostgreSQL 14 or later)")
                onToggled: root.editor.set("standardBody", checked)
            }
        }

        SqlEditor {
            id: bodyEditor

            property bool syncing: false

            // The editor follows the model (load, discard, apply) without echoing it back.
            function sync() {
                const body = root.values.body ?? "";
                if (text === body)
                    return;
                syncing = true;
                text = body;
                syncing = false;
            }

            objectName: "routineBodyEditor"
            Layout.fillWidth: true
            Layout.fillHeight: true
            readOnly: !root.editable
            driverId: root.editor.driverId
            sessionId: root.editor.sessionId
            database: (root.editor.path.find(p => p.kind === "database") ?? {}).name ?? ""
            onTextChanged: if (!syncing && text !== (root.values.body ?? ""))
                               root.editor.set("body", text)
            Component.onCompleted: sync()

            Connections {
                target: root.editor

                function onEditsChanged() {
                    bodyEditor.sync();
                }
            }
        }
    }
}
