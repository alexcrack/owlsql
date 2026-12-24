// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// A trigger's Definition tab in its object editor (specs/database-objects.md §3.3, decision 260):
// name, table, timing, events (with UPDATE OF columns), row or statement level, WHEN; on
// PostgreSQL the function with its arguments, the enabled state and transition tables; on MySQL
// the order and definer; the body below where the engine has one. Each field goes to
// ObjectEditor.set(); the engine's features say which fields show. Read-only while the object is
// locked or its DDL is edited by hand.
Item {
    id: root

    required property ObjectEditor editor
    readonly property bool editable: editor.lockReason === "" && !editor.handEdited
    readonly property var features: editor.features
    readonly property var values: editor.values
    // PostgreSQL runs a function; MySQL and SQLite have a body.
    readonly property bool usesFunction: features.triggerFunction ?? false
    readonly property var events: values.events ?? []
    // The function the trigger runs, as the Dependencies tab lists it (with its OID), for Edit.
    readonly property var functionPath: {
        if (root.editor.changed.includes("function"))
            return null;
        const uses = (root.editor.dependencies ?? []).filter(d => !d.usedBy);
        return uses.find(d => d.kind === "function")?.path ?? null;
    }
    // Instead of only where the engine has it (on views); Truncate only on PostgreSQL.
    readonly property var timings: [
        {
            text: qsTr("Before"),
            value: "BEFORE"
        },
        {
            text: qsTr("After"),
            value: "AFTER"
        },
        {
            text: qsTr("Instead of"),
            value: "INSTEAD OF"
        }
    ].filter(t => t.value !== "INSTEAD OF" || (root.features.triggerInsteadOf ?? false))
    readonly property var eventChoices: [
        {
            text: qsTr("Insert"),
            value: "INSERT"
        },
        {
            text: qsTr("Update"),
            value: "UPDATE"
        },
        {
            text: qsTr("Delete"),
            value: "DELETE"
        },
        {
            text: qsTr("Truncate"),
            value: "TRUNCATE"
        }
    ].filter(e => e.value !== "TRUNCATE" || (root.features.triggerTruncate ?? false))
    readonly property var levels: [
        {
            text: qsTr("Each row"),
            value: true
        },
        {
            text: qsTr("Each statement"),
            value: false
        }
    ]
    readonly property var states: [
        {
            text: qsTr("Enabled"),
            value: "ORIGIN"
        },
        {
            text: qsTr("Always"),
            value: "ALWAYS"
        },
        {
            text: qsTr("Replica only"),
            value: "REPLICA"
        },
        {
            text: qsTr("Disabled"),
            value: "DISABLED"
        }
    ]
    readonly property var orders: [
        {
            text: qsTr("Not set"),
            value: ""
        },
        {
            text: qsTr("Follows"),
            value: "FOLLOWS"
        },
        {
            text: qsTr("Precedes"),
            value: "PRECEDES"
        }
    ]

    // Opens the function's editor (ObjectEditorTab sends it on as a dependency opened).
    signal openFunction(var path)

    function focusName() {
        nameField.forceActiveFocus();
    }

    function indexOf(choices: var, value: var): int {
        return Math.max(0, choices.findIndex(c => c.value === value));
    }

    function setEvent(event: string, on: bool) {
        const list = root.events.filter(e => e !== event);
        if (on)
            list.push(event);
        root.editor.set("events", list);
        if (!list.includes("UPDATE") && (root.values.updateColumns ?? []).length > 0)
            root.editor.set("updateColumns", []);
    }

    // "a, b" → ["a", "b"]
    function nameList(text: string): var {
        return text.split(",").map(t => t.trim()).filter(t => t !== "");
    }

    // The function's arguments as SQL string literals: 'a', 'it''s'.
    function argumentsText(list: var): string {
        return list.map(a => "'" + a.split("'").join("''") + "'").join(", ");
    }

    // Back: quoted literals ('' a quote inside) or bare words, separated by commas.
    function parseArguments(text: string): var {
        const out = [];
        let i = 0;
        const n = text.length;
        const space = c => c === " " || c === "\t" || c === "\n";
        while (i < n) {
            while (i < n && space(text[i]))
                ++i;
            if (i >= n)
                break;
            let value = "";
            if (text[i] === "'") {
                ++i;
                while (i < n) {
                    if (text[i] === "'") {
                        if (text[i + 1] === "'") {
                            value += "'";
                            i += 2;
                            continue;
                        }
                        ++i;
                        break;
                    }
                    value += text[i];
                    ++i;
                }
                while (i < n && text[i] !== ",")
                    ++i;
            } else {
                while (i < n && text[i] !== ",") {
                    value += text[i];
                    ++i;
                }
                value = value.trim();
            }
            out.push(value);
            if (i < n && text[i] === ",")
                ++i;
        }
        return out;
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
                Layout.columnSpan: 4
                Layout.fillWidth: true
                visible: root.values.constraint ?? false
                text: qsTr("A constraint trigger: only its name is changed here.")
                font: Theme.font.uiSmall
                color: Theme.color.textMuted
                wrapMode: Text.Wrap
            }

            Label {
                text: qsTr("Name")
            }

            TextField {
                id: nameField

                objectName: "triggerNameField"
                Layout.preferredWidth: 260
                enabled: root.editable
                text: root.values.name ?? ""
                placeholderText: qsTr("Trigger name")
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
                text: qsTr("Table")
            }

            ChoiceField {
                objectName: "triggerTableField"
                Layout.columnSpan: 3
                Layout.preferredWidth: 260
                enabled: root.editable
                font: Theme.font.code
                choices: root.editor.tables
                filtering: true
                text: root.values.table ?? ""
                placeholderText: qsTr("Table or view")
                onAccepted: value => {
                    if (value.trim() !== (root.values.table ?? ""))
                        root.editor.set("table", value);
                }
            }

            Label {
                text: qsTr("Runs")
            }

            RowLayout {
                Layout.columnSpan: 3
                Layout.fillWidth: true
                spacing: Theme.space.m

                ComboBox {
                    objectName: "triggerTiming"
                    enabled: root.editable
                    model: root.timings
                    textRole: "text"
                    valueRole: "value"
                    currentIndex: root.indexOf(root.timings, root.values.timing ?? "BEFORE")
                    Accessible.name: qsTr("When it runs")
                    onActivated: root.editor.set("timing", currentValue)
                }

                // Several events (PostgreSQL), or one.
                Repeater {
                    model: (root.features.triggerEvents ?? false) ? root.eventChoices : []

                    CheckBox {
                        required property var modelData

                        objectName: "triggerEvent" + modelData.value
                        enabled: root.editable
                        text: modelData.text
                        checked: root.events.includes(modelData.value)
                        onToggled: root.setEvent(modelData.value, checked)
                    }
                }

                ComboBox {
                    objectName: "triggerEvent"
                    visible: !(root.features.triggerEvents ?? false)
                    enabled: root.editable
                    model: root.eventChoices
                    textRole: "text"
                    valueRole: "value"
                    currentIndex: root.indexOf(root.eventChoices, root.events[0] ?? "INSERT")
                    Accessible.name: qsTr("Event")
                    onActivated: root.editor.set("events", [currentValue])
                }

                ComboBox {
                    objectName: "triggerLevel"
                    visible: root.features.triggerStatements ?? false
                    enabled: root.editable
                    model: root.levels
                    textRole: "text"
                    valueRole: "value"
                    currentIndex: root.indexOf(root.levels, root.values.forEachRow ?? true)
                    Accessible.name: qsTr("For each row or statement")
                    onActivated: root.editor.set("forEachRow", currentValue)
                }

                Item {
                    Layout.fillWidth: true
                }
            }

            Label {
                visible: (root.features.triggerColumns ?? false) && root.events.includes("UPDATE")
                text: qsTr("Update of")
            }

            TextField {
                objectName: "triggerUpdateColumns"
                Layout.columnSpan: 3
                Layout.fillWidth: true
                Layout.maximumWidth: 640
                visible: (root.features.triggerColumns ?? false) && root.events.includes("UPDATE")
                enabled: root.editable
                font: Theme.font.code
                text: (root.values.updateColumns ?? []).join(", ")
                placeholderText: qsTr("Any column (or: price, status)")
                Accessible.name: qsTr("Only when these columns are updated")
                onEditingFinished: {
                    const list = root.nameList(text);
                    if (list.join(",") !== (root.values.updateColumns ?? []).join(","))
                        root.editor.set("updateColumns", list);
                }
            }

            Label {
                visible: root.features.triggerWhen ?? false
                text: qsTr("When")
            }

            TextField {
                objectName: "triggerWhen"
                Layout.columnSpan: 3
                Layout.fillWidth: true
                Layout.maximumWidth: 640
                visible: root.features.triggerWhen ?? false
                enabled: root.editable
                font: Theme.font.code
                text: root.values.when ?? ""
                placeholderText: qsTr("Always (or a condition: new.price > 0)")
                Accessible.name: qsTr("Condition")
                onEditingFinished: root.editor.set("when", text)
            }

            // PostgreSQL: the function and what it gets.
            Label {
                visible: root.usesFunction
                text: qsTr("Function")
            }

            RowLayout {
                Layout.columnSpan: 3
                Layout.fillWidth: true
                visible: root.usesFunction
                spacing: Theme.space.m

                ChoiceField {
                    objectName: "triggerFunction"
                    Layout.preferredWidth: 260
                    enabled: root.editable
                    font: Theme.font.code
                    choices: root.editor.triggerFunctions
                    filtering: true
                    text: root.values.function ?? ""
                    placeholderText: qsTr("A function returning trigger")
                    onAccepted: value => {
                        if (value.trim() !== (root.values.function ?? ""))
                        root.editor.set("function", value);
                    }
                    }

                        Button {
                            objectName: "triggerEditFunction"
                            enabled: root.functionPath !== null
                            text: qsTr("Edit Function")
                            onClicked: root.openFunction(root.functionPath)
                        }

                        Item {
                            Layout.fillWidth: true
                        }
                    }

                        Label {
                            visible: root.usesFunction
                            text: qsTr("Arguments")
                        }

                        TextField {
                            objectName: "triggerArguments"
                            Layout.columnSpan: 3
                            Layout.fillWidth: true
                            Layout.maximumWidth: 640
                            visible: root.usesFunction
                            enabled: root.editable
                            font: Theme.font.code
                            text: root.argumentsText(root.values.functionArguments ?? [])
                            placeholderText: qsTr("None (or: 'audit', 'orders')")
                            Accessible.name: qsTr("The function's arguments (TG_ARGV)")
                            onEditingFinished: {
                                const list = root.parseArguments(text);
                                if (JSON.stringify(list) !== JSON.stringify(
                                        root.values.functionArguments ?? []))
                                root.editor.set("functionArguments", list);
                            }
                        }

                        Label {
                            visible: root.features.triggerEnable ?? false
                            text: qsTr("State")
                        }

                        ComboBox {
                            objectName: "triggerEnabled"
                            Layout.columnSpan: 3
                            visible: root.features.triggerEnable ?? false
                            enabled: root.editable
                            model: root.states
                            textRole: "text"
                            valueRole: "value"
                            currentIndex: root.indexOf(root.states, root.values.enabled ?? "ORIGIN")
                            Accessible.name: qsTr("Enabled")
                            onActivated: root.editor.set("enabled", currentValue)
                        }

                        // PostgreSQL: the rows a statement changed, as tables (AFTER triggers).
                        Label {
                            visible: (root.features.triggerTransitionTables ?? false)
                                     && root.values.timing === "AFTER"
                            text: qsTr("Transition tables")
                        }

                        RowLayout {
                            Layout.columnSpan: 3
                            visible: (root.features.triggerTransitionTables ?? false)
                                     && root.values.timing === "AFTER"
                            spacing: Theme.space.m

                            Label {
                                text: qsTr("Old")
                                color: Theme.color.textSecondary
                            }

                            TextField {
                                objectName: "triggerOldTable"
                                Layout.preferredWidth: 160
                                enabled: root.editable && (root.events.includes("UPDATE")
                                                           || root.events.includes("DELETE"))
                                font: Theme.font.code
                                text: root.values.oldTable ?? ""
                                placeholderText: qsTr("None")
                                Accessible.name: qsTr("Old rows table name")
                                onEditingFinished: root.editor.set("oldTable", text)
                            }

                            Label {
                                text: qsTr("New")
                                color: Theme.color.textSecondary
                            }

                            TextField {
                                objectName: "triggerNewTable"
                                Layout.preferredWidth: 160
                                enabled: root.editable && (root.events.includes("INSERT")
                                                           || root.events.includes("UPDATE"))
                                font: Theme.font.code
                                text: root.values.newTable ?? ""
                                placeholderText: qsTr("None")
                                Accessible.name: qsTr("New rows table name")
                                onEditingFinished: root.editor.set("newTable", text)
                            }
                        }

                        // MySQL: where it runs among the table's triggers for the same timing and event.
                        Label {
                            visible: root.features.triggerOrder ?? false
                            text: qsTr("Order")
                        }

                        RowLayout {
                            Layout.columnSpan: 3
                            visible: root.features.triggerOrder ?? false
                            spacing: Theme.space.m

                            ComboBox {
                                objectName: "triggerOrder"
                                enabled: root.editable
                                model: root.orders
                                textRole: "text"
                                valueRole: "value"
                                currentIndex: root.indexOf(root.orders, root.values.order ?? "")
                                Accessible.name: qsTr("Order")
                                onActivated: {
                                    root.editor.set("order", currentValue);
                                    if (currentValue === "")
                                    root.editor.set("orderTrigger", "");
                                }
                            }

                            TextField {
                                objectName: "triggerOrderTrigger"
                                Layout.preferredWidth: 200
                                visible: (root.values.order ?? "") !== ""
                                enabled: root.editable
                                font: Theme.font.code
                                text: root.values.orderTrigger ?? ""
                                placeholderText: qsTr("Trigger")
                                Accessible.name: qsTr("The other trigger")
                                onEditingFinished: root.editor.set("orderTrigger", text)
                            }
                        }

                        Label {
                            visible: root.features.triggerDefiner ?? false
                            text: qsTr("Definer")
                        }

                        TextField {
                            objectName: "triggerDefinerField"
                            Layout.columnSpan: 3
                            Layout.preferredWidth: 260
                            visible: root.features.triggerDefiner ?? false
                            enabled: root.editable
                            text: root.values.definer ?? ""
                            placeholderText: qsTr("user@host, or CURRENT_USER")
                            Accessible.name: qsTr("Definer")
                            onEditingFinished: root.editor.set("definer", text)
                        }

                        Label {
                            visible: root.features.triggerComments ?? false
                            text: qsTr("Comment")
                        }

                        TextField {
                            objectName: "triggerCommentField"
                            Layout.columnSpan: 3
                            Layout.fillWidth: true
                            visible: root.features.triggerComments ?? false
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
                            visible: !root.usesFunction
                            color: Theme.color.borderDefault
                        }

                        Label {
                            Layout.fillWidth: true
                            Layout.leftMargin: Theme.space.l
                            Layout.rightMargin: Theme.space.l
                            Layout.topMargin: Theme.space.s
                            visible: !root.usesFunction
                            text: root.editor.driverId === "sqlite" ? qsTr(
                                                                          "Body (the statements between BEGIN and END)") :
                                                                      qsTr("Body (one statement, or BEGIN … END)")
                            font: Theme.font.uiSmall
                            color: Theme.color.textMuted
                            elide: Text.ElideRight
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

                            objectName: "triggerBodyEditor"
                            Layout.fillWidth: true
                            Layout.fillHeight: true
                            visible: !root.usesFunction
                            readOnly: !root.editable
                            driverId: root.editor.driverId
                            sessionId: root.editor.sessionId
                            database: (root.editor.path.find(p => p.kind === "database")
                                       ?? {}).name ?? ""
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

                        // PostgreSQL: the form fills the tab.
                        Item {
                            Layout.fillHeight: true
                            visible: root.usesFunction
                        }
                    }
                    }
