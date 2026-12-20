// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Dialogs
import QtQuick.Layouts
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// Import CSV into an existing table (specs/export-import.md §4, decisions 246, 249): the file and
// how it is read (detected, changeable), each table column's source, a preview of the parsed rows
// with the cells that won't convert marked; then progress, Cancel, and the outcome. Production
// sessions confirm first with the statement (§5.3). Into a new table (§4.1, openNew()): its name,
// and per CSV column a name and an inferred type, the primary key, and the CREATE TABLE it runs.
Item {
    id: root

    property string sessionId
    property var tablePath: []
    // Into a new table, in `parentPath` (a Tables group) and named `newName`.
    property bool creating: false
    property var parentPath: []
    property string newName
    property string autoName // the name taken from the file, replaced with the next file's
    readonly property string tableName: tablePath.length > 0 ? tablePath[tablePath.length - 1].name :
                                                               ""
    readonly property var createSql: creating && importer.newColumns !== null
                                     && importer.primaryKey !== null && importer.table !== null
                                     ? importer.createPlan() : ({
                                                                    sql: "",
                                                                    error: ""
                                                                })
    // preview()'s answer: { columns, rows, lines, error }.
    property var previewData: ({
                                   columns: [],
                                   rows: [],
                                   lines: [],
                                   error: ""
                               })
    property bool started: false // this import ran: the dialog shows its progress or outcome
    readonly property bool busy: importer.running
    readonly property bool hasFile: importer.file !== ""
    readonly property bool isProd: Sessions.info(sessionId).level === "prod"
    readonly property var problems: importer.columns.length >= 0 && importer.mapping !== null
                                    && importer.newColumns !== null && importer.primaryKey !== null
                                    && importer.table !== null ? importer.problems() : []
    // Cells of the preview that won't convert to their column's type, by "row:column".
    readonly property var badCells: {
        const out = {};
        const rows = previewData.rows;
        const mapping = importer.mapping;
        for (const column of creating ? importer.newColumns : importer.columns) {
            const source = creating ? column.source : mapping[column.name] ?? CsvImport.Default;
            if (source < 0)
                continue;
            for (let r = 0; r < rows.length; ++r) {
                const text = rows[r][source];
                if (text !== undefined && !importer.convertible(column.name, text))
                    out[r + ":" + source] = true;
            }
        }
        return out;
    }
    readonly property int badCount: Object.keys(badCells).length
    readonly property var delimiters: [
        {
            value: ",",
            label: qsTr("Comma")
        },
        {
            value: ";",
            label: qsTr("Semicolon")
        },
        {
            value: "tab",
            label: qsTr("Tab")
        },
        {
            value: "|",
            label: qsTr("Pipe")
        }
    ]

    // The rows are in: the table's tab reloads.
    signal imported(string sessionId, var path)
    // Open Table after importing into a new one.
    signal openRequested(string sessionId, var path, string title)

    function open(sessionId: string, path: var) {
        if (busy) {
            dialog.open();
            return;
        }
        creating = false;
        root.sessionId = sessionId;
        root.tablePath = path;
        reset();
        importer.loadTable();
        dialog.open();
    }

    // Into a new table in `tables` (a Tables group's path).
    function openNew(sessionId: string, tables: var) {
        if (busy) {
            dialog.open();
            return;
        }
        creating = true;
        root.sessionId = sessionId;
        parentPath = tables;
        newName = "";
        autoName = "";
        root.tablePath = tables.concat([
                                           {
                                               kind: "table",
                                               name: ""
                                           }
                                       ]);
        reset();
        importer.loadTypes();
        dialog.open();
    }

    function reset() {
        const path = tablePath;
        started = false;
        previewData = {
            columns: [],
            rows: [],
            lines: [],
            error: ""
        };
        importer.sessionId = sessionId;
        importer.database = path.find(p => p.kind === "database")?.name ?? "";
        importer.createTable = creating;
        importer.table = path;
        importer.file = "";
        importer.mapping = {};
        importer.newColumns = [];
        importer.primaryKey = "";
        importer.deleteFirst = false;
        importer.options = defaults();
    }

    function setName(name: string) {
        newName = name;
        tablePath = parentPath.concat([
                                          {
                                              kind: "table",
                                              name: name
                                          }
                                      ]);
        importer.table = tablePath;
    }

    // A new table's column changed: { name, type } (a rename moves the key with it).
    function setNewColumn(index: int, key: string, value: string) {
        const columns = importer.newColumns.slice();
        const was = columns[index][key];
        columns[index] = Object.assign({}, columns[index]);
        columns[index][key] = value;
        importer.newColumns = columns;
        if (key === "name" && importer.primaryKey === was && was !== "")
            importer.primaryKey = value;
    }

    function defaults(): var {
        return {
            delimiter: ",",
            quote: "\"",
            encoding: "UTF-8",
            header: true,
            skipLines: 0,
            nullText: "",
            emptyIsNull: true
        };
    }

    // A file chosen: its format detected, its rows read, the columns matched again.
    function setFile(path: string) {
        importer.file = path;
        importer.options = Object.assign(defaults(), importer.detect());
        if (creating && newName === autoName) {
            autoName = importer.tableNameFromFile();
            setName(autoName);
        }
        refresh();
    }

    // The rows read again: the columns matched again (a new table's inferred again).
    function refresh() {
        previewData = importer.preview(100);
        if (creating) {
            importer.primaryKey = "";
            importer.newColumns = importer.inferColumns(previewData.rows);
        } else {
            importer.mapping = importer.autoMapping();
        }
    }

    function setOption(key: string, value: var) {
        const o = Object.assign({}, importer.options);
        o[key] = value;
        importer.options = o;
        if (!creating && (key === "nullText" || key === "emptyIsNull"))
            previewData = Object.assign({}, previewData);
        else
            // re-check the cells
            refresh();
    }

    function setSource(column: string, source: int) {
        const m = Object.assign({}, importer.mapping);
        m[column] = source;
        importer.mapping = m;
    }

    function startImport(confirmed: bool) {
        if (isProd && !confirmed && creating) {
            prodDialog.text = qsTr(
                        "Create the table %1 and import %2 into it on the production session %3?").arg(
                        tableName).arg(exporterFileName()).arg(Sessions.info(sessionId).name ?? "")
                    + "\n\n" + createSql.sql + "\n\n" + importer.statementPreview() + ", …";
            prodDialog.open();
            return;
        }
        if (isProd && !confirmed) {
            prodDialog.text = qsTr("Import %1 into %2 on the production session %3?").arg(
                        exporterFileName()).arg(tableName).arg(Sessions.info(sessionId).name ?? "")
                    + (importer.deleteFirst ? "\n\n" + qsTr(
                                                  "Every row of the table is deleted first.") : "")
                    + "\n\n" + importer.statementPreview() + ", …";
            prodDialog.open();
            return;
        }
        started = true;
        importer.start();
    }

    function exporterFileName(): string {
        const parts = importer.file.split("/");
        return parts[parts.length - 1];
    }

    function rowsText(rows: real): string {
        return qsTr("%n row(s)", "", rows).replace(String(rows), Number(rows).toLocaleString(
                                                       Qt.locale(), "f", 0));
    }

    function durationText(ms: real): string {
        return ms < 1000 ? qsTr("%1 ms").arg(Math.round(ms)) : qsTr("%1 s").arg((ms / 1000).toLocaleString(
                                                                                    Qt.locale(), "f",
                                                                                    1));
    }

    function outcomeText(): string {
        switch (importer.state) {
        case CsvImport.Finished:
            if (creating)
                return qsTr("Created %1 and imported %2 in %3").arg(tableName).arg(rowsText(
                                                                                       importer.rows)).arg(
                            durationText(importer.elapsedMs));
            return qsTr("Imported %1 into %2 in %3").arg(rowsText(importer.rows)).arg(tableName).arg(
                        durationText(importer.elapsedMs));
        case CsvImport.Cancelled:
            return qsTr("Cancelled. Nothing was imported.");
        case CsvImport.Failed:
            return creating ? qsTr("Import failed, the table wasn't created: %1").arg(
                                  importer.error) : qsTr(
                                  "Import failed, nothing was imported: %1").arg(importer.error);
        }
        return "";
    }

    CsvImport {
        id: importer

        objectName: "csvImport"
        onFinished: root.imported(root.sessionId, root.tablePath)
    }

    FileDialog {
        id: fileDialog

        objectName: "csvFileDialog"
        title: qsTr("Import a CSV file")
        nameFilters: [qsTr("CSV files (*.csv *.tsv *.txt)"), qsTr("All files (*)")]
        onAccepted: root.setFile(Sessions.localPath(selectedFile))
    }

    ConfirmDialog {
        id: prodDialog

        objectName: "csvProdDialog"
        parent: Overlay.overlay
        anchors.centerIn: parent
        width: 520
        title: qsTr("Import on production?")
        confirmText: qsTr("Import")
        onConfirmed: root.startImport(true)
    }

    Dialog {
        id: dialog

        objectName: "csvImportDialog"
        parent: Overlay.overlay
        anchors.centerIn: parent
        title: root.creating ? qsTr("Import into a new table") : qsTr("Import into %1").arg(
                                   root.tableName)
        modal: true
        closePolicy: root.busy ? Popup.NoAutoClose : Popup.CloseOnEscape
        width: Math.min(860, (parent?.width ?? 900) - 2 * Theme.space.xl)

        ColumnLayout {
            anchors.left: parent.left
            anchors.right: parent.right
            spacing: Theme.space.m

            GridLayout {
                Layout.fillWidth: true
                visible: !root.started
                columns: 2
                columnSpacing: Theme.space.m
                rowSpacing: Theme.space.s

                Label {
                    text: qsTr("File")
                    color: Theme.color.textSecondary
                }

                RowLayout {
                    Layout.fillWidth: true

                    TextField {
                        objectName: "csvFile"
                        Layout.fillWidth: true
                        text: importer.file
                        placeholderText: qsTr("Choose a CSV file")
                        onEditingFinished: if (text !== importer.file)
                                               root.setFile(text)
                    }

                    Button {
                        small: true
                        text: qsTr("Browse…")
                        onClicked: fileDialog.open()
                    }
                }

                Label {
                    visible: root.creating
                    text: qsTr("Table")
                    color: Theme.color.textSecondary
                }

                TextField {
                    objectName: "csvTableName"
                    visible: root.creating
                    Layout.fillWidth: true
                    text: root.newName
                    placeholderText: qsTr("The new table's name")
                    font: Theme.font.code
                    onTextEdited: root.setName(text)
                }

                Label {
                    text: qsTr("Read as")
                    color: Theme.color.textSecondary
                    Layout.alignment: Qt.AlignTop
                    topPadding: Theme.space.xs
                }

                Flow {
                    Layout.fillWidth: true
                    spacing: Theme.space.s
                    enabled: root.hasFile

                    Row {
                        spacing: Theme.space.xs

                        Label {
                            text: qsTr("Delimiter")
                            anchors.verticalCenter: parent.verticalCenter
                        }

                        ComboBox {
                            objectName: "csvDelimiter"
                            width: 120
                            model: root.delimiters.map(d => d.label)
                            currentIndex: Math.max(0, root.delimiters.findIndex(d => d.value === (
                                                                                         importer.options.delimiter
                                                                                         ?? ",")))
                            onActivated: index => root.setOption("delimiter",
                                                                 root.delimiters[index].value)
                        }
                    }

                    Row {
                        spacing: Theme.space.xs

                        Label {
                            text: qsTr("Quote")
                            anchors.verticalCenter: parent.verticalCenter
                        }

                        ComboBox {
                            width: 70
                            model: ["\"", "'"]
                            currentIndex: (importer.options.quote ?? "\"") === "'" ? 1 : 0
                            onActivated: index => root.setOption("quote", index === 1 ? "'" : "\"")
                        }
                    }

                    Row {
                        spacing: Theme.space.xs

                        Label {
                            text: qsTr("Encoding")
                            anchors.verticalCenter: parent.verticalCenter
                        }

                        ComboBox {
                            objectName: "csvEncoding"
                            width: 150
                            model: importer.encodings()
                            currentIndex: Math.max(0, model.indexOf(importer.options.encoding
                                                                    ?? "UTF-8"))
                            onActivated: index => root.setOption("encoding", model[index])
                        }
                    }

                    CheckBox {
                        objectName: "csvHeader"
                        text: qsTr("Header row")
                        checked: importer.options.header ?? true
                        onToggled: root.setOption("header", checked)
                    }

                    Row {
                        spacing: Theme.space.xs

                        Label {
                            text: qsTr("NULL as")
                            anchors.verticalCenter: parent.verticalCenter
                        }

                        TextField {
                            objectName: "csvNullText"
                            width: 70
                            text: importer.options.nullText ?? ""
                            onTextEdited: root.setOption("nullText", text)
                        }
                    }

                    CheckBox {
                        text: qsTr("Empty is NULL")
                        checked: importer.options.emptyIsNull ?? true
                        onToggled: root.setOption("emptyIsNull", checked)
                    }

                    Row {
                        spacing: Theme.space.xs

                        Label {
                            text: qsTr("Skip lines")
                            anchors.verticalCenter: parent.verticalCenter
                        }

                        SpinBox {
                            from: 0
                            to: 1000
                            editable: true
                            value: importer.options.skipLines ?? 0
                            onValueModified: root.setOption("skipLines", value)
                        }
                    }
                }
            }

            // Columns: each table column's source.
            ColumnLayout {
                Layout.fillWidth: true
                visible: !root.started && root.hasFile && !root.creating
                spacing: Theme.space.xxs

                Label {
                    text: qsTr("Columns")
                    font: Theme.font.uiSmall
                    color: Theme.color.textSecondary
                }

                ListView {
                    id: mappingList

                    objectName: "csvMapping"
                    Layout.fillWidth: true
                    Layout.preferredHeight: Math.min(contentHeight, 168)
                    clip: true
                    model: importer.columns
                    boundsBehavior: Flickable.StopAtBounds
                    ScrollBar.vertical: ScrollBar {}

                    delegate: RowLayout {
                        id: mappingRow

                        required property var modelData
                        required property int index
                        readonly property int source: importer.mapping[modelData.name]
                                                      ?? CsvImport.Default
                        readonly property bool missing: modelData.required && source
                                                        === CsvImport.Default

                        width: ListView.view.width
                        spacing: Theme.space.s

                        Label {
                            Layout.preferredWidth: 180
                            text: mappingRow.modelData.name
                            elide: Text.ElideRight
                            font: Theme.font.code
                            color: mappingRow.missing ? Theme.color.danger : Theme.color.textPrimary
                        }

                        Label {
                            Layout.preferredWidth: 140
                            text: mappingRow.modelData.type
                            elide: Text.ElideRight
                            font: Theme.font.uiSmall
                            color: Theme.color.textSecondary
                        }

                        ComboBox {
                            objectName: "csvSource_" + mappingRow.modelData.name
                            Layout.preferredWidth: 200
                            model: [qsTr("(default)"), qsTr("(NULL)")].concat(
                                root.previewData.columns)
                            currentIndex: mappingRow.source === CsvImport.Default ? 0 :
                                                                                    mappingRow.source
                                                                                    === CsvImport.Null
                                                                                    ? 1 : mappingRow.source
                                                                                      + 2
                            onActivated: index => root.setSource(mappingRow.modelData.name, index
                                                                 === 0 ? CsvImport.Default : index
                                                                         === 1 ? CsvImport.Null :
                                                                                 index - 2)
                        }

                        Label {
                            Layout.fillWidth: true
                            text: mappingRow.source >= 0 ? (root.previewData.rows[0]?.[mappingRow.source]
                                                            ?? "") : "—"
                            elide: Text.ElideRight
                            font: Theme.font.code
                            color: Theme.color.textSecondary
                        }
                    }
                }
            }

            // A new table's columns: per CSV column a name, a type and the key; then its DDL.
            ColumnLayout {
                Layout.fillWidth: true
                visible: !root.started && root.hasFile && root.creating
                spacing: Theme.space.xxs

                RowLayout {
                    Layout.fillWidth: true
                    spacing: Theme.space.s

                    Label {
                        Layout.preferredWidth: 180
                        text: qsTr("Column")
                        font: Theme.font.uiSmall
                        color: Theme.color.textSecondary
                    }

                    Label {
                        Layout.preferredWidth: 180
                        text: qsTr("Type")
                        font: Theme.font.uiSmall
                        color: Theme.color.textSecondary
                    }

                    Label {
                        Layout.preferredWidth: 60
                        text: qsTr("Key")
                        font: Theme.font.uiSmall
                        color: Theme.color.textSecondary
                    }

                    Label {
                        Layout.fillWidth: true
                        text: qsTr("From CSV")
                        font: Theme.font.uiSmall
                        color: Theme.color.textSecondary
                    }
                }

                ListView {
                    objectName: "csvNewColumns"
                    Layout.fillWidth: true
                    Layout.preferredHeight: Math.min(contentHeight, 168)
                    clip: true
                    model: importer.newColumns
                    boundsBehavior: Flickable.StopAtBounds
                    ScrollBar.vertical: ScrollBar {}

                    delegate: RowLayout {
                        id: newRow

                        required property var modelData
                        required property int index

                        width: ListView.view.width
                        spacing: Theme.space.s

                        TextField {
                            objectName: "csvNewName_" + newRow.index
                            Layout.preferredWidth: 180
                            text: newRow.modelData.name
                            font: Theme.font.code
                            onEditingFinished: if (text !== newRow.modelData.name)
                                                   root.setNewColumn(newRow.index, "name", text)
                        }

                        ChoiceField {
                            objectName: "csvNewType_" + newRow.index
                            Layout.preferredWidth: 180
                            choices: importer.typeChoices
                            text: newRow.modelData.type
                            font: Theme.font.code
                            onAccepted: t => {
                                if (t !== newRow.modelData.type)
                                    root.setNewColumn(newRow.index, "type", t);
                            }
                        }

                        CheckBox {
                            objectName: "csvKey_" + newRow.index
                            Layout.preferredWidth: 60
                            checked: importer.primaryKey !== "" && importer.primaryKey
                                     === newRow.modelData.name
                            onToggled: importer.primaryKey = checked ? newRow.modelData.name : ""
                        }

                        Label {
                            Layout.fillWidth: true
                            text: (root.previewData.columns[newRow.modelData.source] ?? "") + " · " + (
                                      root.previewData.rows[0]?.[newRow.modelData.source] ?? "")
                            elide: Text.ElideRight
                            font: Theme.font.code
                            color: Theme.color.textSecondary
                        }
                    }
                }

                Label {
                    text: qsTr("SQL")
                    font: Theme.font.uiSmall
                    color: Theme.color.textSecondary
                    topPadding: Theme.space.xs
                }

                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: Math.min(createText.implicitHeight, 96) + 2
                    color: Theme.color.bgCanvas
                    border.color: Theme.color.borderDefault
                    radius: Theme.radius.control
                    clip: true

                    Flickable {
                        anchors.fill: parent
                        anchors.margins: 1
                        contentWidth: createText.implicitWidth
                        contentHeight: createText.implicitHeight
                        boundsBehavior: Flickable.StopAtBounds
                        ScrollBar.vertical: ScrollBar {}
                        ScrollBar.horizontal: ScrollBar {}

                        Label {
                            id: createText

                            objectName: "csvCreateSql"
                            padding: Theme.space.s
                            text: root.createSql.sql !== "" ? root.createSql.sql : "—"
                            font: Theme.font.code
                            color: root.createSql.sql !== "" ? Theme.color.textPrimary :
                                                               Theme.color.textSecondary

                        }
                    }
                }
            }

            // Preview: the parsed rows, the cells that won't convert marked.
            ColumnLayout {
                Layout.fillWidth: true
                visible: !root.started && root.hasFile
                spacing: Theme.space.xxs

                Label {
                    objectName: "csvPreviewTitle"
                    text: root.previewData.error !== "" ? root.previewData.error : qsTr(
                                                              "Preview (first %1)").arg(
                                                              root.rowsText(
                                                                  root.previewData.rows.length))
                    font: Theme.font.uiSmall
                    color: root.previewData.error !== "" ? Theme.color.danger :
                                                           Theme.color.textSecondary
                }

                Rectangle {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 180
                    color: Theme.color.bgCanvas
                    border.color: Theme.color.borderDefault
                    radius: Theme.radius.control
                    clip: true

                    Flickable {
                        id: previewFlick

                        objectName: "csvPreview"
                        anchors.fill: parent
                        anchors.margins: 1
                        contentWidth: previewColumn.implicitWidth
                        contentHeight: previewColumn.implicitHeight
                        boundsBehavior: Flickable.StopAtBounds
                        ScrollBar.vertical: ScrollBar {}
                        ScrollBar.horizontal: ScrollBar {}

                        Column {
                            id: previewColumn

                            Row {
                                Repeater {
                                    model: root.previewData.columns

                                    delegate: Label {
                                        required property string modelData

                                        width: 140
                                        leftPadding: Theme.space.s
                                        topPadding: Theme.space.xxs
                                        bottomPadding: Theme.space.xxs
                                        text: modelData
                                        elide: Text.ElideRight
                                        font.bold: true
                                        font.pixelSize: Theme.font.uiSmall.pixelSize
                                    }
                                }
                            }

                            Repeater {
                                model: root.previewData.rows

                                delegate: Row {
                                    id: previewRow

                                    required property var modelData
                                    required property int index

                                    Repeater {
                                        model: root.previewData.columns.length

                                        delegate: Rectangle {
                                            id: cell

                                            required property int index
                                            readonly property bool bad:
                                                root.badCells[previewRow.index + ":" + index]
                                                === true

                                            width: 140
                                            height: cellText.implicitHeight
                                            color: bad ? Theme.color.dangerSubtle : "transparent"

                                            Label {
                                                id: cellText

                                                width: parent.width
                                                leftPadding: Theme.space.s
                                                topPadding: 1
                                                bottomPadding: 1
                                                text: (previewRow.modelData[cell.index] ?? "").split(
                                                          "\n").join(" ")
                                                elide: Text.ElideRight
                                                font: Theme.font.code
                                                color: cell.bad ? Theme.color.danger :
                                                                  Theme.color.textPrimary
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                }

                Label {
                    objectName: "csvProblems"
                    Layout.fillWidth: true
                    visible: text !== ""
                    text: {
                        const lines = root.problems.slice();
                        if (root.badCount > 0)
                            lines.push(qsTr(
                                           "%n value(s) in the preview won't convert to their column's type; the server decides.",
                                           "", root.badCount));
                        return lines.join("\n");
                    }
                    wrapMode: Text.Wrap
                    font: Theme.font.uiSmall
                    color: root.problems.length > 0 ? Theme.color.danger : Theme.color.warning
                }

                CheckBox {
                    objectName: "csvDeleteFirst"
                    visible: !root.creating
                    text: qsTr("Delete the table's rows first")
                    checked: importer.deleteFirst
                    onToggled: importer.deleteFirst = checked
                }
            }

            // Progress, then the outcome.
            ColumnLayout {
                Layout.fillWidth: true
                visible: root.started
                spacing: Theme.space.s

                Label {
                    objectName: "csvProgress"
                    Layout.fillWidth: true
                    text: root.busy ? qsTr("%1 · line %2 · %3").arg(root.rowsText(importer.rows)).arg(
                                          importer.line).arg(root.durationText(importer.elapsedMs)) :
                                      root.outcomeText()
                    wrapMode: Text.Wrap
                    color: !root.busy && importer.state === CsvImport.Failed ? Theme.color.danger :
                                                                               Theme.color.textPrimary
                }

                ProgressBar {
                    Layout.fillWidth: true
                    visible: root.busy
                    indeterminate: true
                }
            }
        }

        footer: DialogButtonBox {
            Button {
                objectName: "csvCancelImport"
                visible: root.busy
                text: qsTr("Cancel Import")
                DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
                onClicked: importer.cancel()
            }

            Button {
                objectName: "csvBack"
                visible: root.started && !root.busy && importer.state !== CsvImport.Finished
                text: qsTr("Back")
                DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
                onClicked: root.started = false
            }

            Button {
                objectName: "csvOpenTable"
                visible: root.creating && root.started && importer.state === CsvImport.Finished
                text: qsTr("Open Table")
                DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
                onClicked: {
                    dialog.close();
                    root.openRequested(root.sessionId, root.tablePath, root.tableName);
                }
            }

            Button {
                objectName: "csvClose"
                visible: !root.busy
                text: root.started ? qsTr("Close") : qsTr("Cancel")
                DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
            }

            Button {
                objectName: "csvStart"
                visible: !root.started
                text: qsTr("Import")
                variant: "primary"
                enabled: root.hasFile && root.problems.length === 0 && (root.creating
                                                                        ? importer.newColumns.length :
                                                                          importer.columns.length)
                         > 0 && root.previewData.error === ""
                DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
                onClicked: root.startImport(false)
            }
        }
    }
}
