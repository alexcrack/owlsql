// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Layouts
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// A type's Definition tab in its object editor (specs/database-objects.md §3.5, decision 262):
// name, kind (picked while creating: enum, domain, composite or range), comment; a domain's base
// type, collation, default and not null; a range's subtype, operator class, collation, canonical
// and difference functions. An enum's values, a domain's checks and a composite type's
// attributes are in the next tab (TypeMembers). Each field goes to ObjectEditor.set().
// Read-only while the object is locked or its DDL is edited by hand.
Item {
    id: root

    required property ObjectEditor editor
    readonly property bool editable: editor.lockReason === "" && !editor.handEdited
    readonly property var values: editor.values
    readonly property string variety: values.variety ?? "enum"
    readonly property var varieties: ["enum", "domain", "composite", "range"]
    readonly property var varietyTitles: [qsTr("Enum"), qsTr("Domain"), qsTr("Composite"), qsTr(
            "Range")]

    function focusName() {
        nameField.forceActiveFocus();
    }

    // A typed field's text to the editor when it changed.
    function setText(field: string, text: string) {
        if (text.trim() !== (root.values[field] ?? ""))
            root.editor.set(field, text);
    }

    GridLayout {
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.margins: Theme.space.l
        columns: 4
        columnSpacing: Theme.space.m
        rowSpacing: Theme.space.s

        Label {
            text: qsTr("Name")
        }

        TextField {
            id: nameField

            objectName: "typeNameField"
            Layout.preferredWidth: 260
            enabled: root.editable
            text: root.values.name ?? ""
            placeholderText: qsTr("Type name")
            Accessible.name: placeholderText
            onEditingFinished: root.editor.set("name", text)
        }

        Label {
            text: qsTr("Schema")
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
            text: qsTr("Kind")
        }

        ComboBox {
            objectName: "typeVariety"
            Layout.preferredWidth: 260
            // A type stays the kind it was created as.
            enabled: root.editable && root.editor.creating
            model: root.varietyTitles
            currentIndex: Math.max(0, root.varieties.indexOf(root.variety))
            Accessible.name: qsTr("Kind")
            onActivated: root.editor.set("variety", root.varieties[currentIndex])
        }

        Label {
            Layout.columnSpan: 2
            Layout.fillWidth: true
            text: root.variety === "enum" ? qsTr("A fixed list of labels, in order") : root.variety
                                            === "domain" ? qsTr(
                                                               "A base type with a default and checks") :
                                                           root.variety === "composite" ? qsTr(
                                                                                              "A row of named attributes") :
                                                                                          qsTr("Ranges of a subtype's values")
            font: Theme.font.uiSmall
            color: Theme.color.textMuted
            elide: Text.ElideRight
        }

        // Domain.
        Label {
            visible: root.variety === "domain"
            text: qsTr("Base type")
        }

        ChoiceField {
            objectName: "typeBaseType"
            Layout.preferredWidth: 260
            visible: root.variety === "domain"
            // Fixed once created: PostgreSQL can't change it.
            enabled: root.editable && root.editor.creating
            font: Theme.font.code
            choices: root.editor.types
            filtering: true
            text: root.values.baseType ?? ""
            placeholderText: qsTr("integer, text…")
            onAccepted: value => root.setText("baseType", value)
        }

        Label {
            visible: root.variety === "domain"
            text: qsTr("Collation")
        }

        TextField {
            objectName: "typeCollation"
            Layout.preferredWidth: 200
            visible: root.variety === "domain"
            enabled: root.editable && root.editor.creating
            font: Theme.font.code
            text: root.values.collation ?? ""
            placeholderText: qsTr("The type's own")
            Accessible.name: qsTr("Collation")
            onEditingFinished: root.setText("collation", text)
        }

        Label {
            visible: root.variety === "domain"
            text: qsTr("Default")
        }

        TextField {
            objectName: "typeDefault"
            Layout.preferredWidth: 260
            visible: root.variety === "domain"
            enabled: root.editable
            font: Theme.font.code
            text: root.values.defaultValue ?? ""
            placeholderText: qsTr("None")
            Accessible.name: qsTr("Default")
            onEditingFinished: root.setText("defaultValue", text)
        }

        Item {
            visible: root.variety === "domain"
            implicitWidth: 1
        }

        CheckBox {
            objectName: "typeNotNull"
            visible: root.variety === "domain"
            enabled: root.editable
            text: qsTr("Not null")
            checked: root.values.notNull ?? false
            onToggled: root.editor.set("notNull", checked)
        }

        // Range.
        Label {
            visible: root.variety === "range"
            text: qsTr("Subtype")
        }

        ChoiceField {
            objectName: "typeSubtype"
            Layout.preferredWidth: 260
            visible: root.variety === "range"
            enabled: root.editable
            font: Theme.font.code
            choices: root.editor.types
            filtering: true
            text: root.values.subtype ?? ""
            placeholderText: qsTr("numeric, timestamptz…")
            onAccepted: value => root.setText("subtype", value)
        }

        Label {
            visible: root.variety === "range"
            text: qsTr("Operator class")
        }

        TextField {
            objectName: "typeOpClass"
            Layout.preferredWidth: 200
            visible: root.variety === "range"
            enabled: root.editable
            font: Theme.font.code
            text: root.values.subtypeOpClass ?? ""
            placeholderText: qsTr("The subtype's default")
            Accessible.name: qsTr("Operator class")
            onEditingFinished: root.setText("subtypeOpClass", text)
        }

        Label {
            visible: root.variety === "range"
            text: qsTr("Collation")
        }

        TextField {
            objectName: "typeRangeCollation"
            Layout.preferredWidth: 260
            visible: root.variety === "range"
            enabled: root.editable
            font: Theme.font.code
            text: root.values.collation ?? ""
            placeholderText: qsTr("The subtype's own")
            Accessible.name: qsTr("Collation")
            onEditingFinished: root.setText("collation", text)
        }

        Label {
            visible: root.variety === "range"
            text: qsTr("Difference")
        }

        TextField {
            objectName: "typeSubtypeDiff"
            Layout.preferredWidth: 200
            visible: root.variety === "range"
            enabled: root.editable
            font: Theme.font.code
            text: root.values.subtypeDiff ?? ""
            placeholderText: qsTr("None (a function)")
            Accessible.name: qsTr("Difference function")
            onEditingFinished: root.setText("subtypeDiff", text)
        }

        Label {
            visible: root.variety === "range"
            text: qsTr("Canonical")
        }

        TextField {
            objectName: "typeCanonical"
            Layout.preferredWidth: 260
            visible: root.variety === "range"
            enabled: root.editable
            font: Theme.font.code
            text: root.values.canonical ?? ""
            placeholderText: qsTr("None (a function)")
            Accessible.name: qsTr("Canonical function")
            onEditingFinished: root.setText("canonical", text)
        }

        Item {
            Layout.columnSpan: 2
            visible: root.variety === "range"
            implicitWidth: 1
        }

        Item {
            visible: root.variety === "range" && !root.editor.creating
            implicitWidth: 1
        }

        Label {
            objectName: "typeRangeNote"
            Layout.columnSpan: 3
            Layout.fillWidth: true
            visible: root.variety === "range" && !root.editor.creating
            text: qsTr("A range can't be altered: a change drops it and creates it again.")
            font: Theme.font.uiSmall
            color: Theme.color.textMuted
            elide: Text.ElideRight
        }

        Item {
            visible: root.variety === "domain" && !root.editor.creating
            implicitWidth: 1
        }

        Label {
            Layout.columnSpan: 3
            Layout.fillWidth: true
            visible: root.variety === "domain" && !root.editor.creating
            text: qsTr("The base type and collation are fixed once the domain is created.")
            font: Theme.font.uiSmall
            color: Theme.color.textMuted
            elide: Text.ElideRight
        }

        Label {
            text: qsTr("Comment")
        }

        TextField {
            objectName: "typeCommentField"
            Layout.columnSpan: 3
            Layout.fillWidth: true
            enabled: root.editable
            text: root.values.comment ?? ""
            placeholderText: qsTr("Comment")
            Accessible.name: qsTr("Comment")
            onEditingFinished: root.editor.set("comment", text)
        }
    }
}
