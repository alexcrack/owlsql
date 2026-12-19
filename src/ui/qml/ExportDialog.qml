// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Dialogs
import QtQuick.Layouts
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// Export (specs/export-import.md §2, decisions 246, 247): a grid's rows to a file — the format and
// its options, the columns, the file, a preview of the first rows; then progress, Cancel, and
// Close to keep it running behind the status bar's item. One export at a time: opening it while
// one runs shows that one.
Item {
    id: root

    // What to export, from ObjectTab / QueryTab.exportRequest(): { sessionId, database, title,
    // fileBase, table, where, orderBy, statement, params, model, rerun, reason, complete,
    // columns, estimate, estimateExact, fetchAll(), isComplete() }.
    property var request: null
    property string format: "csv"
    property var options: ({})
    // [{ name, checked }] in the order written.
    property var columnList: []
    property string filePath
    property string previewText
    property string sourceLine // the statement or object read, as one line
    property bool started: false // this export ran: the dialog shows its progress or outcome
    property bool fetching: false // the grid's rows are read to the end first
    property bool dismissed: true // the status bar's item for a finished export was seen
    readonly property bool busy: exporter.running || fetching
    readonly property bool finished: started && !busy
    readonly property bool exportOk: exporter.state === DataExport.Finished
    readonly property bool fromGrid: request !== null && request.rerun !== true && (request.table
                                                                                    ?? []).length
                                     === 0
    readonly property int checkedCount: columnList.filter(c => c.checked).length
    readonly property var formats: [
        {
            id: "csv",
            label: qsTr("CSV"),
            ext: "csv"
        },
        {
            id: "tsv",
            label: qsTr("TSV"),
            ext: "tsv"
        },
        {
            id: "json",
            label: qsTr("JSON"),
            ext: "json"
        },
        {
            id: "jsonl",
            label: qsTr("JSON Lines"),
            ext: "jsonl"
        },
        {
            id: "sql",
            label: qsTr("SQL INSERT"),
            ext: "sql"
        }
    ]
    // For the status bar: what the export is doing, or how it ended until the dialog is seen.
    readonly property string statusText: {
        if (dialog.visible)
            return "";
        if (fetching)
            return qsTr("Export: reading the rest of the rows…");
        if (exporter.running)
            return qsTr("Exporting %1 · %2").arg(exporter.fileNameOf(exporter.file)).arg(
                        root.rowsText(exporter.rows));
        if (!started || dismissed)
            return "";
        if (exporter.state === DataExport.Finished)
            return qsTr("Exported %1 to %2").arg(root.rowsText(exporter.rows)).arg(
                        exporter.fileNameOf(exporter.file));
        return exporter.state === DataExport.Cancelled ? qsTr("Export cancelled") : qsTr(
                                                             "Export failed");
    }

    function open(request: var) {
        if (busy || (started && !dismissed && exporter.state !== DataExport.Finished)) {
            reopen();
            return;
        }
        root.request = request;
        started = false;
        dismissed = true;
        columnList = request.columns.map(c => ({
            name: c.name,
            checked: c.visible !== false
        }));
        setFormat(UiState.value("export.format", "csv"));
        const folder = UiState.value("export.folder", "") || exporter.defaultFolder();
        filePath = folder + "/" + fileBase() + "." + extOf(format);
        refresh();
        dialog.open();
    }

    function reopen() {
        dismissed = true;
        dialog.open();
    }

    function extOf(id: string): string {
        return formats.find(f => f.id === id)?.ext ?? "txt";
    }

    // A file name from the table or "result", without characters file systems refuse.
    function fileBase(): string {
        let name = request?.fileBase ?? "";
        for (const c of "/\\:*?\"<>|")
            name = name.split(c).join("_");
        return name.trim() !== "" ? name.trim() : "result";
    }

    function defaults(id: string): var {
        const common = {
            encoding: "UTF-8",
            bom: false
        };
        switch (id) {
        case "csv":
            return Object.assign(common, {
                                     delimiter: ",",
                                     quote: "\"",
                                     header: true,
                                     nullText: "",
                                     lineEnd: "crlf"
                                 });
        case "tsv":
            return Object.assign(common, {
                                     header: true,
                                     nullText: "",
                                     lineEnd: "lf"
                                 });
        case "json":
            return Object.assign(common, {
                                     pretty: true
                                 });
        case "sql":
            return Object.assign(common, {
                                     rowsPerStatement: 100,
                                     createTable: false,
                                     table: ""
                                 });
        }
        return common;
    }

    // The format's options as last used (UiState export.<format>), the file's extension with it.
    function setFormat(id: string) {
        if (!formats.some(f => f.id === id))
            id = "csv";
        const before = format;
        format = id;
        options = Object.assign(defaults(id), UiState.value("export." + id, {}), {
                                    table: ""
                                });
        if (filePath !== "" && filePath.endsWith("." + extOf(before)))
            filePath = filePath.slice(0, filePath.length - extOf(before).length) + extOf(id);
        refresh();
    }

    function setOption(key: string, value: var) {
        const o = Object.assign({}, options);
        o[key] = value;
        options = o;
        refresh();
    }

    function setChecked(index: int, on: bool) {
        const list = columnList.slice();
        list[index] = {
            name: list[index].name,
            checked: on
        };
        columnList = list;
        refresh();
    }

    function moveColumn(index: int, delta: int) {
        const to = index + delta;
        if (to < 0 || to >= columnList.length)
            return;
        const list = columnList.slice();
        const item = list.splice(index, 1)[0];
        list.splice(to, 0, item);
        columnList = list;
        refresh();
    }

    // The exporter set up from the request and the form.
    function configure() {
        const r = request;
        exporter.sessionId = r.sessionId;
        exporter.database = r.database ?? "";
        exporter.table = fromGrid ? [] : (r.table ?? []);
        exporter.where = r.where ?? "";
        exporter.orderBy = r.orderBy ?? [];
        exporter.statement = fromGrid || (r.table ?? []).length > 0 ? "" : (r.statement ?? "");
        exporter.params = r.params ?? [];
        exporter.model = fromGrid ? r.model : null;
        exporter.columns = columnList.filter(c => c.checked).map(c => c.name);
        exporter.format = format;
        exporter.options = options;
        exporter.file = filePath;
    }

    function refresh() {
        if (!request || busy)
            return;
        configure();
        sourceLine = exporter.sourceText();
        previewText = exporter.preview(request.model, 20);
    }

    function startExport(replace: bool) {
        if (!replace && exporter.fileExists(filePath)) {
            replaceDialog.text = qsTr("“%1” exists. Replace it?").arg(exporter.fileNameOf(
                                                                          filePath));
            replaceDialog.open();
            return;
        }
        const saved = Object.assign({}, options);
        delete saved.table;
        UiState.setValue("export." + format, saved);
        UiState.setValue("export.format", format);
        UiState.setValue("export.folder", exporter.folderOf(filePath));
        configure();
        started = true;
        dismissed = false;
        if (fromGrid && request.complete && !request.isComplete()) {
            fetching = true;
            request.fetchAll();
            fetchTimer.start();
            return;
        }
        exporter.start();
    }

    function cancelExport() {
        if (fetching) {
            fetching = false;
            fetchTimer.stop();
            started = false;
            return;
        }
        exporter.cancel();
    }

    function rowsText(rows: real): string {
        return qsTr("%n row(s)", "", rows).replace(String(rows), Number(rows).toLocaleString(
                                                       Qt.locale(), "f", 0));
    }

    function bytesText(bytes: real): string {
        if (bytes < 1024)
            return qsTr("%1 B").arg(bytes);
        if (bytes < 1024 * 1024)
            return qsTr("%1 KB").arg((bytes / 1024).toLocaleString(Qt.locale(), "f", 1));
        return qsTr("%1 MB").arg((bytes / 1024 / 1024).toLocaleString(Qt.locale(), "f", 1));
    }

    function durationText(ms: real): string {
        return ms < 1000 ? qsTr("%1 ms").arg(Math.round(ms)) : qsTr("%1 s").arg((ms / 1000).toLocaleString(
                                                                                    Qt.locale(), "f",
                                                                                    1));
    }

    // Rows: what is read, and how many when it's known.
    function rowsLine(): string {
        if (!request)
            return "";
        if (fromGrid) {
            const n = rowsText(request.model.rowCount);
            if (!request.complete)
                return qsTr("Only the %1 loaded in the grid").arg(n);
            return request.isComplete() ? qsTr("The %1 in the grid").arg(n) : qsTr(
                                              "The %1 in the grid, and the rest of the result, read first").arg(
                                              n);
        }
        const text = sourceLine;
        if ((request.estimate ?? -1) < 0)
            return text;
        return qsTr("%1 — %2%3").arg(text).arg(request.estimateExact ? "" : qsTr("about ")).arg(
                    rowsText(request.estimate));
    }

    function outcomeText(): string {
        switch (exporter.state) {
        case DataExport.Finished:
            return qsTr("Exported %1 to %2 in %3").arg(rowsText(exporter.rows)).arg(
                        exporter.fileNameOf(exporter.file)).arg(durationText(exporter.elapsedMs));
        case DataExport.Cancelled:
            return qsTr("Cancelled. No file was written.");
        case DataExport.Failed:
            return qsTr("Export failed: %1").arg(exporter.error);
        }
        return "";
    }

    DataExport {
        id: exporter

        objectName: "dataExport"
    }

    // The grid's rows read to the end before they are written.
    Timer {
        id: fetchTimer

        interval: 100
        repeat: true
        onTriggered: {
            if (!root.request?.isComplete())
                return;
            stop();
            root.fetching = false;
            root.configure();
            exporter.start();
        }
    }

    FileDialog {
        id: fileDialog

        objectName: "exportFileDialog"
        title: qsTr("Export to")
        fileMode: FileDialog.SaveFile
        onAccepted: {
            root.filePath = Sessions.localPath(selectedFile);
            root.refresh();
        }
    }

    ConfirmDialog {
        id: replaceDialog

        objectName: "exportReplaceDialog"
        parent: Overlay.overlay
        anchors.centerIn: parent
        title: qsTr("Replace the file?")
        confirmText: qsTr("Replace")
        onConfirmed: root.startExport(true)
    }

    Dialog {
        id: dialog

        objectName: "exportDialog"
        parent: Overlay.overlay
        anchors.centerIn: parent
        title: qsTr("Export %1").arg(root.request?.title ?? "")
        modal: true
        width: Math.min(760, (parent?.width ?? 800) - 2 * Theme.space.xl)
        onClosed: if (root.finished)
                      root.dismissed = true

        ColumnLayout {
            anchors.left: parent.left
            anchors.right: parent.right
            spacing: Theme.space.m

            // The form.
            GridLayout {
                Layout.fillWidth: true
                visible: !root.started
                columns: 2
                columnSpacing: Theme.space.m
                rowSpacing: Theme.space.s

                Label {
                    text: qsTr("Format")
                    color: Theme.color.textSecondary
                }

                RowLayout {
                    spacing: Theme.space.m

                    Repeater {
                        model: root.formats

                        delegate: RadioButton {
                            required property var modelData

                            objectName: "exportFormat_" + modelData.id
                            text: modelData.label
                            checked: root.format === modelData.id
                            onClicked: root.setFormat(modelData.id)
                        }
                    }
                }

                Label {
                    text: qsTr("Options")
                    color: Theme.color.textSecondary
                    Layout.alignment: Qt.AlignTop
                    topPadding: Theme.space.xs
                }

                Flow {
                    Layout.fillWidth: true
                    spacing: Theme.space.s

                    Row {
                        visible: root.format === "csv"
                        spacing: Theme.space.xs

                        Label {
                            text: qsTr("Delimiter")
                            anchors.verticalCenter: parent.verticalCenter
                        }

                        ComboBox {
                            objectName: "exportDelimiter"
                            width: 110
                            model: [qsTr("Comma"), qsTr("Semicolon"), qsTr("Tab"), qsTr("Pipe")]
                            readonly property var values: [",", ";", "tab", "|"]
                            currentIndex: Math.max(0, values.indexOf(root.options.delimiter ?? ","))
                            onActivated: index => root.setOption("delimiter", values[index])
                        }
                    }

                    Row {
                        visible: root.format === "csv"
                        spacing: Theme.space.xs

                        Label {
                            text: qsTr("Quote")
                            anchors.verticalCenter: parent.verticalCenter
                        }

                        ComboBox {
                            width: 70
                            model: ["\"", "'"]
                            currentIndex: (root.options.quote ?? "\"") === "'" ? 1 : 0
                            onActivated: index => root.setOption("quote", index === 1 ? "'" : "\"")
                        }
                    }

                    CheckBox {
                        objectName: "exportHeader"
                        visible: root.format === "csv" || root.format === "tsv"
                        text: qsTr("Header row")
                        checked: root.options.header ?? true
                        onToggled: root.setOption("header", checked)
                    }

                    Row {
                        visible: root.format === "csv" || root.format === "tsv"
                        spacing: Theme.space.xs

                        Label {
                            text: qsTr("NULL as")
                            anchors.verticalCenter: parent.verticalCenter
                        }

                        TextField {
                            objectName: "exportNullText"
                            width: 80
                            text: root.options.nullText ?? ""
                            placeholderText: qsTr("empty")
                            onTextEdited: root.setOption("nullText", text)
                        }
                    }

                    Row {
                        visible: root.format === "csv" || root.format === "tsv"
                        spacing: Theme.space.xs

                        Label {
                            text: qsTr("Line ending")
                            anchors.verticalCenter: parent.verticalCenter
                        }

                        ComboBox {
                            width: 90
                            model: ["CRLF", "LF"]
                            currentIndex: (root.options.lineEnd ?? "crlf") === "lf" ? 1 : 0
                            onActivated: index => root.setOption("lineEnd", index === 1 ? "lf" :
                                                                                          "crlf")
                        }
                    }

                    CheckBox {
                        objectName: "exportPretty"
                        visible: root.format === "json"
                        text: qsTr("One object per line")
                        checked: root.options.pretty ?? true
                        onToggled: root.setOption("pretty", checked)
                    }

                    Row {
                        visible: root.format === "sql"
                        spacing: Theme.space.xs

                        Label {
                            text: qsTr("Table")
                            anchors.verticalCenter: parent.verticalCenter
                        }

                        TextField {
                            objectName: "exportSqlTable"
                            width: 200
                            text: root.options.table ?? ""
                            placeholderText: (root.request?.table ?? []).length > 0 ? qsTr(
                                                                                          "as the source") :
                                                                                      "\"result\""
                            onTextEdited: root.setOption("table", text)
                        }
                    }

                    Row {
                        visible: root.format === "sql"
                        spacing: Theme.space.xs

                        Label {
                            text: qsTr("Rows per INSERT")
                            anchors.verticalCenter: parent.verticalCenter
                        }

                        SpinBox {
                            objectName: "exportRowsPerStatement"
                            from: 1
                            to: 1000
                            editable: true
                            value: root.options.rowsPerStatement ?? 100
                            onValueModified: root.setOption("rowsPerStatement", value)
                        }
                    }

                    CheckBox {
                        objectName: "exportCreateTable"
                        visible: root.format === "sql" && !root.fromGrid && (root.request?.table
                                                                             ?? []).length > 0
                        text: qsTr("CREATE TABLE first")
                        checked: root.options.createTable ?? false
                        onToggled: root.setOption("createTable", checked)
                    }

                    Row {
                        spacing: Theme.space.xs

                        Label {
                            text: qsTr("Encoding")
                            anchors.verticalCenter: parent.verticalCenter
                        }

                        ComboBox {
                            objectName: "exportEncoding"
                            width: 140
                            model: exporter.encodings()
                            currentIndex: Math.max(0, model.indexOf(root.options.encoding
                                                                    ?? "UTF-8"))
                            onActivated: index => root.setOption("encoding", model[index])
                        }
                    }

                    CheckBox {
                        text: qsTr("BOM")
                        checked: root.options.bom ?? false
                        onToggled: root.setOption("bom", checked)
                    }
                }

                Label {
                    text: qsTr("Rows")
                    color: Theme.color.textSecondary
                    Layout.alignment: Qt.AlignTop
                }

                ColumnLayout {
                    Layout.fillWidth: true
                    spacing: Theme.space.xxs

                    Label {
                        objectName: "exportRows"
                        Layout.fillWidth: true
                        text: root.request ? root.rowsLine() : ""
                        elide: Text.ElideRight
                        maximumLineCount: 1
                    }

                    // A query that can't be run again: the grid's rows, as they are.
                    Label {
                        objectName: "exportRowsNote"
                        Layout.fillWidth: true
                        visible: root.fromGrid
                        text: (root.request?.reason ?? "") + " " + qsTr(
                                  "Values cut short for display stay cut.")
                        wrapMode: Text.Wrap
                        font: Theme.font.uiSmall
                        color: Theme.color.warning
                    }
                }

                Label {
                    text: qsTr("Columns")
                    color: Theme.color.textSecondary
                }

                RowLayout {
                    Layout.fillWidth: true

                    Label {
                        objectName: "exportColumns"
                        Layout.fillWidth: true
                        text: qsTr("%1 of %2").arg(root.checkedCount).arg(root.columnList.length)
                        color: root.checkedCount === 0 ? Theme.color.danger :
                                                         Theme.color.textPrimary
                    }

                    Button {
                        objectName: "exportChooseColumns"
                        small: true
                        text: qsTr("Choose…")
                        onClicked: columnsPopup.open()

                        Popup {
                            id: columnsPopup

                            objectName: "exportColumnsPopup"
                            y: parent.height + 2
                            x: parent.width - width
                            width: 280
                            padding: Theme.space.s

                            contentItem: ListView {
                                implicitHeight: Math.min(contentHeight, 320)
                                clip: true
                                model: root.columnList
                                boundsBehavior: Flickable.StopAtBounds
                                ScrollBar.vertical: ScrollBar {}

                                delegate: RowLayout {
                                    id: columnRow

                                    required property var modelData
                                    required property int index

                                    width: ListView.view.width
                                    spacing: 0

                                    CheckBox {
                                        Layout.fillWidth: true
                                        text: columnRow.modelData.name
                                        checked: columnRow.modelData.checked
                                        onToggled: root.setChecked(columnRow.index, checked)
                                    }

                                    ToolButton {
                                        icon.name: "chevron-up"
                                        enabled: columnRow.index > 0
                                        ToolTip.text: qsTr("Move up")
                                        onClicked: root.moveColumn(columnRow.index, -1)
                                    }

                                    ToolButton {
                                        icon.name: "chevron-down"
                                        enabled: columnRow.index < root.columnList.length - 1
                                        ToolTip.text: qsTr("Move down")
                                        onClicked: root.moveColumn(columnRow.index, 1)
                                    }
                                }
                            }
                        }
                    }
                }

                Label {
                    text: qsTr("File")
                    color: Theme.color.textSecondary
                }

                RowLayout {
                    Layout.fillWidth: true

                    TextField {
                        objectName: "exportFile"
                        Layout.fillWidth: true
                        text: root.filePath
                        onTextEdited: root.filePath = text
                    }

                    Button {
                        small: true
                        text: qsTr("Browse…")
                        onClicked: {
                            fileDialog.currentFolder = exporter.fileUrl(exporter.folderOf(
                                                                            root.filePath));
                            fileDialog.selectedFile = exporter.fileUrl(root.filePath);
                            fileDialog.open();
                        }
                    }
                }
            }

            // Preview: the first rows as they will be written.
            ColumnLayout {
                Layout.fillWidth: true
                visible: !root.started
                spacing: Theme.space.xxs

                Label {
                    text: qsTr("Preview")
                    font: Theme.font.uiSmall
                    color: Theme.color.textSecondary
                }

                ScrollView {
                    Layout.fillWidth: true
                    Layout.preferredHeight: 200

                    TextArea {
                        objectName: "exportPreview"
                        readOnly: true
                        text: root.previewText
                        font: Theme.font.code
                        wrapMode: TextEdit.NoWrap
                        background: Rectangle {
                            color: Theme.color.bgCanvas
                            border.color: Theme.color.borderDefault
                            radius: Theme.radius.control
                        }
                    }
                }
            }

            // Progress, then the outcome.
            ColumnLayout {
                Layout.fillWidth: true
                visible: root.started
                spacing: Theme.space.s

                Label {
                    objectName: "exportProgress"
                    Layout.fillWidth: true
                    text: root.fetching ? qsTr("Reading the rest of the rows into the grid…") :
                                          root.busy ? qsTr("%1 · %2 · %3").arg(root.rowsText(
                                                                                   exporter.rows)).arg(
                                                          root.bytesText(exporter.bytes)).arg(
                                                          root.durationText(exporter.elapsedMs)) :
                                                      root.outcomeText()
                    wrapMode: Text.Wrap
                    color: exporter.state === DataExport.Failed && !root.busy ? Theme.color.danger :
                                                                                Theme.color.textPrimary
                }

                ProgressBar {
                    Layout.fillWidth: true
                    visible: root.busy
                    indeterminate: true
                }

                Label {
                    Layout.fillWidth: true
                    visible: root.busy
                    text: exporter.fileNameOf(exporter.file)
                    elide: Text.ElideMiddle
                    font: Theme.font.uiSmall
                    color: Theme.color.textSecondary
                }
            }
        }

        footer: DialogButtonBox {
            Button {
                objectName: "exportShowFolder"
                visible: root.finished && exporter.state === DataExport.Finished
                text: qsTr("Show in Folder")
                DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
                onClicked: Qt.openUrlExternally(exporter.fileUrl(exporter.folderOf(exporter.file)))
            }

            Button {
                visible: root.finished && exporter.state === DataExport.Finished
                text: qsTr("Open")
                DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
                onClicked: Qt.openUrlExternally(exporter.fileUrl(exporter.file))
            }

            Button {
                objectName: "exportCancel"
                visible: root.busy
                text: qsTr("Cancel Export")
                DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
                onClicked: root.cancelExport()
            }

            Button {
                objectName: "exportClose"
                text: root.busy || root.finished ? qsTr("Close") : qsTr("Cancel")
                DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
            }

            Button {
                objectName: "exportStart"
                visible: !root.started
                text: qsTr("Export")
                variant: "primary"
                enabled: root.request !== null && root.checkedCount > 0 && root.filePath.trim()
                         !== ""
                DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
                onClicked: root.startExport(false)
            }
        }
    }
}
