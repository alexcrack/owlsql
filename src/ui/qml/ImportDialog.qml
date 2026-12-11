// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Dialogs
import QtQuick.Layouts
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// Import connections (decisions 170, 222; design-system.md §8.7), in two steps. Source: the tools
// found on this computer with how many connections they hold, the other formats with how to get
// their file, or a file dropped on the dialog. Choose: every connection of the source with a
// checkbox, whether it exists here (and what to do then), its warnings, and the folder to put
// them in.
Item {
    id: root

    property var sources: []
    property var preview: ({})
    property string error
    // Bumped when a row's checkbox or policy changes: counts re-read the model.
    property int revision: 0
    readonly property bool choosing: root.preview.ok === true
    readonly property int checkedCount: root.revision >= 0 ? root.countChecked(false) : 0
    // Checked rows, whatever their policy (the All checkbox).
    readonly property int tickedCount: {
        let n = 0;
        for (let i = 0; root.revision >= 0 && i < rows.count; ++i) {
            if (rows.get(i).checked && !rows.get(i).skipped)
                ++n;
        }
        return n;
    }

    // { ok, imported, skipped, ids, folderName }: what applyImport() did.
    signal imported(var result)

    function start() {
        root.preview = {};
        root.error = "";
        root.sources = Sessions.importSources();
        dialog.open();
    }

    function inspect(path: string) {
        const r = Sessions.inspectImportPath(path);
        if (!r.ok) {
            root.preview = {};
            root.error = r.error ?? "";
            if (root.sources.length === 0)
                root.sources = Sessions.importSources();
            dialog.open();
            return;
        }
        root.error = "";
        rows.clear();
        for (const row of r.rows)
            rows.append({
                            index: row.index,
                            name: row.name,
                            driverName: row.driverName,
                            endpoint: row.endpoint,
                            folder: row.folder,
                            hasPassword: row.hasPassword,
                            exists: row.status === "exists",
                            existingName: row.existingName,
                            policy: row.policy,
                            warnings: row.warnings.join("\n"),
                            checked: true,
                            skipped: false,
                            reason: ""
                        });
        for (const entry of r.skipped)
            rows.append({
                            index: -1,
                            name: entry.name,
                            driverName: "",
                            endpoint: "",
                            folder: "",
                            hasPassword: false,
                            exists: false,
                            existingName: "",
                            policy: "",
                            warnings: "",
                            checked: false,
                            skipped: true,
                            reason: entry.reason
                        });
        filterField.text = "";
        root.preview = r;
        root.revision++;
        folderBox.currentIndex = 0;
        dialog.open();
    }

    // Checked rows; with passwords only, or every one.
    function countChecked(withPassword: bool): int {
        let n = 0;
        for (let i = 0; i < rows.count; ++i) {
            const row = rows.get(i);
            if (row.checked && !row.skipped && !(row.exists && row.policy === "skip") && (
                        !withPassword || row.hasPassword))
                ++n;
        }
        return n;
    }

    function setAll(checked: bool) {
        for (let i = 0; i < rows.count; ++i) {
            if (!rows.get(i).skipped && root.matches(rows.get(i)))
                rows.setProperty(i, "checked", checked);
        }
        root.revision++;
    }

    function matches(row: var): bool {
        const f = filterField.text.trim().toLowerCase();
        return f === "" || row.name.toLowerCase().includes(f) || row.endpoint.toLowerCase().includes(
                    f) || row.driverName.toLowerCase().includes(f) || row.folder.toLowerCase(
                    ).includes(f);
    }

    function chooseFile(source: var) {
        fileDialog.nameFilters = source ? source.filters : Sessions.importFilters();
        dialog.close();
        fileDialog.open();
    }

    function apply() {
        const checked = [];
        const policies = {};
        for (let i = 0; i < rows.count; ++i) {
            const row = rows.get(i);
            if (!row.checked || row.skipped)
                continue;
            checked.push(row.index);
            if (row.exists)
                policies[String(row.index)] = row.policy;
        }
        const target = folderBox.model[folderBox.currentIndex] ?? {};
        const r = Sessions.applyImport(checked, policies, target.id ?? "", target.newName ?? "");
        if (!r.ok) {
            root.error = r.error ?? "";
            return;
        }
        dialog.close();
        root.imported(r);
    }

    ListModel {
        id: rows
    }

    // Beside the dialog, not in it: a file dialog inside a closed popup doesn't open.
    FileDialog {
        id: fileDialog

        objectName: "importFileDialog"
        title: qsTr("Choose a connections file")
        nameFilters: Sessions.importFilters()
        onAccepted: root.inspect(Sessions.localPath(selectedFile))
        onRejected: dialog.open()
    }

    Dialog {
        id: dialog

        objectName: "importDialog"
        parent: Overlay.overlay
        anchors.centerIn: parent
        title: root.choosing ? qsTr("Import from %1").arg(root.preview.sourceName ?? "") : qsTr(
                                   "Import connections")
        modal: true
        width: Math.min(720, (parent?.width ?? 760) - 2 * Theme.space.xl)

        DropArea {
            id: drop

            implicitHeight: content.implicitHeight
            anchors.left: parent.left
            anchors.right: parent.right
            keys: ["text/uri-list"]
            onDropped: event => {
                if (event.hasUrls && event.urls.length > 0)
                    root.inspect(Sessions.localPath(event.urls[0]));
            }

            ColumnLayout {
                id: content

                anchors.left: parent.left
                anchors.right: parent.right
                spacing: Theme.space.m

                Label {
                    objectName: "importError"
                    Layout.fillWidth: true
                    visible: root.error !== ""
                    text: root.error
                    color: Theme.color.danger
                    wrapMode: Text.Wrap
                }

                // --- Step 1: where the connections are -------------------------------------------
                ColumnLayout {
                    objectName: "importSourceStep"
                    Layout.fillWidth: true
                    visible: !root.choosing
                    spacing: Theme.space.s

                    Label {
                        Layout.fillWidth: true
                        text: qsTr("Where are your connections?")
                        wrapMode: Text.Wrap
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        implicitHeight: sourceList.implicitHeight + 2 * Theme.space.xs
                        radius: Theme.radius.control
                        color: Theme.color.bgCanvas
                        border.color: drop.containsDrag ? Theme.color.accentLine :
                                                          Theme.color.borderSubtle
                        border.width: drop.containsDrag ? 2 : 1

                        ColumnLayout {
                            id: sourceList

                            anchors.fill: parent
                            anchors.margins: Theme.space.xs
                            spacing: 0

                            SectionLabel {
                                visible: root.sources.some(s => s.path !== "")
                                text: qsTr("FOUND ON THIS COMPUTER")
                            }

                            Repeater {
                                model: root.sources.filter(s => s.path !== "")

                                delegate: SourceRow {
                                    required property var modelData

                                    source: modelData
                                    iconName: "file-import"
                                    detail: modelData.count < 0 ? qsTr("Can't be read: %1").arg(
                                                                      modelData.error) : qsTr(
                                                                      "%n connection(s)", "",
                                                                      modelData.count) + " · "
                                                                  + modelData.path
                                    warn: modelData.count < 0
                                    onActivated: root.inspect(modelData.path)
                                }
                            }

                            SectionLabel {
                                text: qsTr("FROM A FILE")
                            }

                            Repeater {
                                model: root.sources.filter(s => s.path === "")

                                delegate: SourceRow {
                                    required property var modelData

                                    source: modelData
                                    iconName: "folder-open"
                                    detail: modelData.hint
                                    onActivated: root.chooseFile(modelData)
                                }
                            }
                        }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: Theme.space.s

                        Label {
                            Layout.fillWidth: true
                            text: qsTr("Or drop a file here: OwlSql recognizes the format.")
                            font: Theme.font.uiSmall
                            color: Theme.color.textMuted
                            wrapMode: Text.Wrap
                        }

                        Button {
                            objectName: "chooseImportFile"
                            text: qsTr("Choose a file…")
                            onClicked: root.chooseFile(null)
                        }
                    }
                }

                // --- Step 2: which connections ---------------------------------------------------
                ColumnLayout {
                    objectName: "importChooseStep"
                    Layout.fillWidth: true
                    visible: root.choosing
                    spacing: Theme.space.s

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: Theme.space.s

                        Button {
                            objectName: "importBack"
                            flat: true
                            icon.name: "chevron-left"
                            text: qsTr("Back")
                            onClicked: {
                                root.preview = {};
                                root.error = "";
                            }
                        }

                        CheckBox {
                            objectName: "importAll"
                            text: qsTr("All")
                            tristate: true
                            checkState: {
                                const n = root.tickedCount;
                                const total = (root.preview.rows ?? []).length;
                                return n === 0 ? Qt.Unchecked : n === total ? Qt.Checked :
                                                                              Qt.PartiallyChecked;
                            }
                            nextCheckState: () => checkState === Qt.Checked ? Qt.Unchecked :
                                                                              Qt.Checked
                            onClicked: root.setAll(checkState === Qt.Checked)
                        }

                        TextField {
                            id: filterField

                            objectName: "importFilter"
                            Layout.fillWidth: true
                            placeholderText: qsTr("Filter")
                            opacity: rows.count > 6 ? 1 : 0
                            enabled: rows.count > 6
                        }
                    }

                    Rectangle {
                        Layout.fillWidth: true
                        implicitHeight: Math.min(list.contentHeight, 320) + 2 * Theme.space.xs
                        radius: Theme.radius.control
                        color: Theme.color.bgCanvas
                        border.color: Theme.color.borderSubtle

                        ListView {
                            id: list

                            objectName: "importRows"
                            anchors.fill: parent
                            anchors.margins: Theme.space.xs
                            clip: true
                            model: rows
                            boundsBehavior: Flickable.StopAtBounds
                            ScrollBar.vertical: ScrollBar {}

                            delegate: ConnectionRow {}
                        }
                    }

                    RowLayout {
                        Layout.fillWidth: true
                        spacing: Theme.space.s

                        Label {
                            text: qsTr("Put them in folder:")
                        }

                        ComboBox {
                            id: folderBox

                            objectName: "importFolder"
                            Layout.preferredWidth: 260
                            textRole: "text"
                            model: {
                                const name = root.preview.sourceName ?? "";
                                const folders = Sessions.folders;
                                const same = folders.find(f => f.depth === 0 && f.name === name);
                                const out = [same ? {
                                                        text: name,
                                                        id: same.id
                                                    } : {
                                                 text: qsTr("New folder “%1”").arg(name),
                                                 newName: name
                                             },
                                             {
                                                 text: qsTr("None (top level)"),
                                                 id: ""
                                             }
                                      ];
                                for (const f of folders) {
                                    if (!same || f.id !== same.id)
                                        out.push({
                                                     text: "    ".repeat(f.depth) + f.name,
                                                     id: f.id
                                                 });
                                }
                                return out;
                            }
                            Accessible.name: qsTr("Folder")
                        }

                        Item {
                            Layout.fillWidth: true
                        }
                    }

                    Label {
                        objectName: "importPasswords"
                        Layout.fillWidth: true
                        visible: root.checkedCount > 0
                        font: Theme.font.uiSmall
                        color: Theme.color.textSecondary
                        wrapMode: Text.Wrap
                        text: {
                            const withPassword = root.revision >= 0 ? root.countChecked(true) : 0;
                            const asked = root.checkedCount - withPassword;
                            const parts = [];
                            if (withPassword > 0)
                                parts.push(root.preview.keychain ? qsTr(
                                                                       "%n password(s) go to the keychain",
                                                                       "", withPassword) : qsTr(
                                                                       "%n password(s) will be asked (no keychain)",
                                                                       "", withPassword));
                            if (asked > 0)
                                parts.push(qsTr("%n will be asked for a password on first connect",
                                                "", asked));
                            return qsTr("Passwords: %1").arg(parts.join(" · "));
                        }
                    }

                    Repeater {
                        model: root.preview.warnings ?? []

                        delegate: Label {
                            required property string modelData

                            Layout.fillWidth: true
                            text: modelData
                            font: Theme.font.uiSmall
                            color: Theme.color.warning
                            wrapMode: Text.Wrap
                        }
                    }
                }
            }
        }

        footer: DialogButtonBox {
            Button {
                text: qsTr("Cancel")
                DialogButtonBox.buttonRole: DialogButtonBox.RejectRole
            }

            Button {
                objectName: "importApply"
                visible: root.choosing
                text: qsTr("Import %n", "", root.checkedCount)
                variant: "primary"
                enabled: root.checkedCount > 0
                DialogButtonBox.buttonRole: DialogButtonBox.ActionRole
                onClicked: root.apply()
            }
        }
    }

    component SectionLabel: Label {
        Layout.fillWidth: true
        leftPadding: Theme.space.s
        topPadding: Theme.space.s
        bottomPadding: Theme.space.xxs
        font: Theme.font.uiTiny
        color: Theme.color.textMuted
    }

    // A tool or format: its name, what it holds or how to get its file; click to continue.
    component SourceRow: Rectangle {
        id: sourceRow

        property var source
        property string iconName
        property string detail
        property bool warn: false

        signal activated

        objectName: "importSource_" + (source?.id ?? "")
        Layout.fillWidth: true
        implicitHeight: sourceRowLayout.implicitHeight + 2 * Theme.space.s
        radius: Theme.radius.control
        color: sourceArea.containsMouse ? Theme.color.bgHover : "transparent"
        Accessible.role: Accessible.Button
        Accessible.name: (source?.name ?? "") + ", " + detail
        Accessible.onPressAction: sourceRow.activated()

        RowLayout {
            id: sourceRowLayout

            anchors.fill: parent
            anchors.leftMargin: Theme.space.s
            anchors.rightMargin: Theme.space.s
            spacing: Theme.space.s

            OwlIcon {
                name: sourceRow.iconName
                size: Theme.size.iconSmall
                color: Theme.color.textSecondary
            }

            Label {
                Layout.preferredWidth: 140
                text: sourceRow.source?.name ?? ""
                font.weight: Font.DemiBold
                elide: Text.ElideRight
            }

            Label {
                Layout.fillWidth: true
                text: sourceRow.detail
                font: Theme.font.uiSmall
                color: sourceRow.warn ? Theme.color.warning : Theme.color.textMuted
                elide: Text.ElideMiddle
            }

            OwlIcon {
                name: "chevron-right"
                size: Theme.size.iconSmall
                color: Theme.color.textMuted
            }
        }

        MouseArea {
            id: sourceArea

            anchors.fill: parent
            hoverEnabled: true
            cursorShape: Qt.PointingHandCursor
            onClicked: sourceRow.activated()
        }
    }

    // A connection of the source: checkbox, name, engine and address, whether it exists here.
    component ConnectionRow: Item {
        id: connRow

        required property int index
        required property string name
        required property string driverName
        required property string endpoint
        required property string folder
        required property bool exists
        required property string existingName
        required property string policy
        required property string warnings
        required property bool checked
        required property bool skipped
        required property string reason

        readonly property bool shown: root.revision >= 0 && root.matches({
                                                                             name: name,
                                                                             endpoint: endpoint,
                                                                             driverName: driverName,
                                                                             folder: folder
                                                                         })

        objectName: "importRow_" + name
        width: ListView.view.width
        height: shown ? connLayout.implicitHeight + Theme.space.xs : 0
        visible: shown
        opacity: skipped ? 0.6 : 1

        RowLayout {
            id: connLayout

            anchors.left: parent.left
            anchors.right: parent.right
            anchors.verticalCenter: parent.verticalCenter
            anchors.leftMargin: Theme.space.xs
            anchors.rightMargin: Theme.space.s
            spacing: Theme.space.s

            CheckBox {
                objectName: "check"
                enabled: !connRow.skipped
                opacity: connRow.skipped ? 0 : 1
                checked: connRow.checked
                Accessible.name: connRow.name
                onToggled: {
                    rows.setProperty(connRow.index, "checked", checked);
                    root.revision++;
                }
            }

            ColumnLayout {
                Layout.preferredWidth: 180
                Layout.maximumWidth: 180
                spacing: 0

                Label {
                    Layout.fillWidth: true
                    text: connRow.name
                    elide: Text.ElideRight
                    color: connRow.skipped ? Theme.color.textMuted : Theme.color.textPrimary
                }

                Label {
                    Layout.fillWidth: true
                    visible: connRow.folder !== ""
                    text: connRow.folder
                    font: Theme.font.uiTiny
                    color: Theme.color.textMuted
                    elide: Text.ElideRight
                }
            }

            Label {
                Layout.preferredWidth: 120
                visible: !connRow.skipped
                text: connRow.driverName
                font: Theme.font.uiSmall
                color: Theme.color.textSecondary
                elide: Text.ElideRight
            }

            Label {
                Layout.fillWidth: true
                text: connRow.skipped ? qsTr("Not imported: %1").arg(connRow.reason) :
                                        connRow.endpoint
                font: connRow.skipped ? Theme.font.uiSmall : Theme.font.code
                color: Theme.color.textMuted
                elide: Text.ElideMiddle
            }

            OwlIcon {
                objectName: "rowWarning"
                visible: connRow.warnings !== ""
                name: "alert-triangle"
                size: Theme.size.iconSmall
                color: Theme.color.warning
                ToolTip.visible: warnHover.hovered
                ToolTip.text: connRow.warnings

                HoverHandler {
                    id: warnHover
                }
            }

            Label {
                visible: !connRow.skipped && !connRow.exists
                text: qsTr("new")
                font: Theme.font.uiSmall
                color: Theme.color.success
            }

            Label {
                visible: connRow.exists
                text: qsTr("exists")
                font: Theme.font.uiSmall
                color: Theme.color.warning
                ToolTip.visible: existsHover.hovered
                ToolTip.text: qsTr("Matches “%1” here").arg(connRow.existingName)

                HoverHandler {
                    id: existsHover
                }
            }

            ComboBox {
                objectName: "policy"
                visible: connRow.exists
                enabled: connRow.checked
                Layout.preferredWidth: 120
                textRole: "text"
                valueRole: "value"
                model: [
                    {
                        text: qsTr("Replace"),
                        value: "replace"
                    },
                    {
                        text: qsTr("Keep both"),
                        value: "keepBoth"
                    },
                    {
                        text: qsTr("Skip"),
                        value: "skip"
                    }
                ]
                currentIndex: ["replace", "keepBoth", "skip"].indexOf(connRow.policy)
                Accessible.name: qsTr("If it exists")
                onActivated: {
                    rows.setProperty(connRow.index, "policy", currentValue);
                    root.revision++;
                }
            }
        }
    }
}
