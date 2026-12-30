// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Dialogs
import QtQuick.Layouts
import OwlSql.App
import OwlSql.Style
import OwlSql.Theme

// Settings (decision 223): generated from Settings.keys() — a switch, number, choice, text or
// color row per setting, grouped in pages — plus the keyboard shortcuts (Keybindings). Changes
// apply and save at once; settings.json and keybindings.json stay the source of truth and can be
// opened from here.
Dialog {
    id: root

    property string page: "appearance"
    property string query: ""
    // Bumped when a setting or a shortcut changes: rows re-read their values.
    property int revision: 0

    readonly property var pages: [
        {
            id: "appearance",
            title: qsTr("Appearance"),
            icon: "sun"
        },
        {
            id: "editor",
            title: qsTr("Editor"),
            icon: "code"
        },
        {
            id: "grid",
            title: qsTr("Data grid"),
            icon: "table"
        },
        {
            id: "history",
            title: qsTr("History"),
            icon: "history"
        },
        {
            id: "shortcuts",
            title: qsTr("Keyboard shortcuts"),
            icon: "keyboard"
        }
    ].concat(root.hasPluginSettings ? [root.pluginsPage] : [])
    // Feature plugins' settings (specs/plugins.md §3.1): a page when there are any.
    readonly property bool hasPluginSettings: root.allKeys.some(k => k.section === "plugins")
    readonly property var pluginsPage: ({
                                            id: "plugins",
                                            title: qsTr("Plugins"),
                                            icon: "puzzle"
                                        })
    readonly property var allKeys: Settings.keys()
    readonly property bool searching: root.query.trim() !== ""
    // Only the current theme's value colors: the dialog shows them over that theme's defaults.
    readonly property var shownKeys: {
        const q = root.query.trim().toLowerCase();
        const otherColors = Theme.dark ? "grid.colors.light" : "grid.colors.dark";
        return root.allKeys.filter(k => k.name !== otherColors && (q !== "" ? (k.label + " "
                                                                               + k.description
                                                                               + " " + k.name).toLowerCase(
                                                                                  ).includes(q) :
                                                                              k.section
                                                                              === root.page));
    }
    readonly property var shownCommands: {
        const commands = root.revision >= 0 ? Keybindings.commands() : [];
        const q = root.query.trim().toLowerCase();
        return commands.filter(c => q === "" || (c.title + " " + c.category + " " + c.text + " "
                                                 + c.id).toLowerCase().includes(q));
    }
    readonly property var problems: Settings.problems.concat(Keybindings.problems)

    function show(page: string) {
        root.query = "";
        if (page !== "")
            root.page = page;
        root.open();
    }

    function pageTitle(id: string): string {
        return root.pages.find(p => p.id === id)?.title ?? "";
    }

    title: qsTr("Settings")
    modal: true
    width: Math.min(820, parent ? parent.width - 2 * Theme.space.xl : 820)
    height: Math.min(600, parent ? parent.height - 2 * Theme.space.xl : 600)
    standardButtons: Dialog.Close

    Connections {
        target: Settings

        function onValueChanged() {
            root.revision++;
        }
    }
    Connections {
        target: Commands

        function onChanged() {
            root.revision++;
        }
    }

    TypeColors {
        id: typeColors
    }

    ColorDialog {
        id: colorDialog
        property string key
        property string family

        title: qsTr("Value color: %1").arg(colorDialog.family)
        onAccepted: {
            const colors = Object.assign({}, Settings.value(colorDialog.key) ?? {});
            colors[colorDialog.family] = selectedColor.toString();
            Settings.setValue(colorDialog.key, colors);
        }
    }

    ColumnLayout {
        anchors.fill: parent
        spacing: Theme.space.m

        // settings.json / keybindings.json problems: what was ignored and why.
        Rectangle {
            Layout.fillWidth: true
            visible: root.problems.length > 0
            implicitHeight: problemsColumn.implicitHeight + 2 * Theme.space.s
            radius: Theme.radius.control
            color: Theme.color.warningSubtle

            ColumnLayout {
                id: problemsColumn

                anchors.fill: parent
                anchors.margins: Theme.space.s
                spacing: Theme.space.xxs

                Repeater {
                    model: root.problems

                    delegate: Label {
                        required property string modelData

                        Layout.fillWidth: true
                        text: modelData
                        color: Theme.color.textPrimary
                        font: Theme.font.uiSmall
                        wrapMode: Text.Wrap
                    }
                }
            }
        }

        RowLayout {
            Layout.fillWidth: true
            Layout.fillHeight: true
            spacing: Theme.space.l

            // Pages and search.
            ColumnLayout {
                // Its children fill its width, which would make it fill the row too.
                Layout.fillWidth: false
                Layout.preferredWidth: 200
                Layout.fillHeight: true
                spacing: Theme.space.s

                TextField {
                    objectName: "settingsSearch"
                    Layout.fillWidth: true
                    placeholderText: root.page === "shortcuts" ? qsTr("Search shortcuts") : qsTr(
                                                                     "Search settings")
                    text: root.query
                    Accessible.name: qsTr("Search settings")
                    onTextEdited: root.query = text
                    Keys.onEscapePressed: event => {
                        if (text !== "") {
                            root.query = "";
                            event.accepted = true;
                        } else {
                            event.accepted = false;
                        }
                    }
                }

                Repeater {
                    model: root.pages

                    delegate: ItemDelegate {
                        id: pageItem

                        required property var modelData

                        objectName: "settingsPage_" + modelData.id
                        Layout.fillWidth: true
                        text: modelData.title
                        icon.name: modelData.icon
                        // While searching, the settings pages show every match.
                        highlighted: root.page === modelData.id && (!root.searching || modelData.id
                                                                    === "shortcuts")
                        onClicked: {
                            root.page = pageItem.modelData.id;
                            if (root.page !== "shortcuts")
                                root.query = "";
                        }
                    }
                }

                Item {
                    Layout.fillHeight: true
                }

                Button {
                    Layout.fillWidth: true
                    text: root.page === "shortcuts" ? qsTr("Open keybindings.json") : qsTr(
                                                          "Open settings.json")
                    flat: true
                    onClicked: Qt.openUrlExternally(root.page === "shortcuts" ? Keybindings.fileUrl(
                                                                                    ) : Settings.fileUrl(
                                                                                    ))
                }
            }

            // The page, on the content background (as the main window's editor and grids).
            Rectangle {
                objectName: "settingsContent"
                Layout.fillWidth: true
                Layout.fillHeight: true
                radius: Theme.radius.control
                color: Theme.color.bgCanvas
                border.color: Theme.color.borderSubtle

                // Settings of the page, or every match while searching.
                ListView {
                    id: settingsList

                    objectName: "settingsList"
                    anchors.fill: parent
                    anchors.margins: Theme.space.m
                    visible: root.page !== "shortcuts"
                    clip: true
                    spacing: Theme.space.l
                    model: root.shownKeys
                    boundsBehavior: Flickable.StopAtBounds
                    section.property: root.searching ? "section" : ""
                    section.delegate: Label {
                        required property string section

                        topPadding: Theme.space.s
                        bottomPadding: Theme.space.xs
                        text: root.pageTitle(section)
                        font: Theme.font.uiSmall
                        color: Theme.color.textMuted
                    }

                    ScrollBar.vertical: ScrollBar {}

                    delegate: SettingRow {}

                    Label {
                        anchors.centerIn: parent
                        visible: settingsList.count === 0
                        text: qsTr("No settings match.")
                        color: Theme.color.textMuted
                    }
                }

                ShortcutList {
                    anchors.fill: parent
                    anchors.margins: Theme.space.m
                    anchors.topMargin: 0
                    visible: !settingsList.visible
                }
            }
        }
    }

    // One setting: its title, what it does, a control for its type and a reset button.
    component SettingRow: RowLayout {
        id: row

        required property var modelData
        // root.revision: re-read when a setting changes.
        readonly property var value: root.revision >= 0 ? Settings.value(row.modelData.name) :
                                                          undefined

        readonly property bool isDefault: root.revision >= 0 && Settings.isDefault(
                                              row.modelData.name)

        objectName: "setting_" + modelData.name
        width: ListView.view.width - Theme.space.m
        spacing: Theme.space.m

        ColumnLayout {
            Layout.fillWidth: true
            Layout.alignment: Qt.AlignTop
            spacing: Theme.space.xxs

            Label {
                Layout.fillWidth: true
                text: row.modelData.label
                font.weight: Font.DemiBold
                elide: Text.ElideRight
            }
            Label {
                Layout.fillWidth: true
                text: row.modelData.description
                color: Theme.color.textSecondary
                font: Theme.font.uiSmall
                wrapMode: Text.Wrap
            }

            // Value colors: a swatch per type family, the theme's color until one is chosen.
            Flow {
                Layout.fillWidth: true
                Layout.topMargin: Theme.space.xs
                visible: row.modelData.type === "colors"
                spacing: Theme.space.s

                Repeater {
                    model: row.modelData.type === "colors" ? row.modelData.allowed : []

                    delegate: ItemDelegate {
                        id: swatch

                        required property string modelData
                        readonly property bool custom: (row.value ?? {})[modelData] !== undefined

                        objectName: "swatch_" + modelData
                        width: 104
                        text: modelData
                        font: Theme.font.uiSmall
                        leftPadding: Theme.space.s
                        rightPadding: Theme.space.s
                        ToolTip.visible: hovered
                        ToolTip.text: swatch.custom ? qsTr(
                                                          "Custom color; right-click to use the theme's") :
                                                      qsTr("The theme's color; click to choose another")
                        onClicked: {
                            colorDialog.key = row.modelData.name;
                            colorDialog.family = swatch.modelData;
                            colorDialog.selectedColor = typeColors.of(swatch.modelData);
                            colorDialog.open();
                        }

                        contentItem: RowLayout {
                            spacing: Theme.space.xs

                            Rectangle {
                                implicitWidth: Theme.size.iconSmall
                                implicitHeight: Theme.size.iconSmall
                                radius: Theme.radius.control
                                color: typeColors.of(swatch.modelData)
                                border.color: swatch.custom ? Theme.color.textPrimary :
                                                              Theme.color.borderDefault
                                border.width: swatch.custom ? 2 : 1
                            }
                            Label {
                                Layout.fillWidth: true
                                text: swatch.modelData
                                font: Theme.font.uiSmall
                                color: typeColors.of(swatch.modelData)
                                horizontalAlignment: Text.AlignLeft
                            }
                        }

                        TapHandler {
                            acceptedButtons: Qt.RightButton
                            onTapped: {
                                const colors = Object.assign({}, row.value ?? {});
                                delete colors[swatch.modelData];
                                Settings.setValue(row.modelData.name, colors);
                            }
                        }
                    }
                }
            }
        }

        Switch {
            objectName: "control"
            Layout.alignment: Qt.AlignTop
            visible: row.modelData.type === "bool"
            checked: row.value === true
            Accessible.name: row.modelData.label
            onToggled: Settings.setValue(row.modelData.name, checked)
        }

        SpinBox {
            objectName: "control"
            Layout.alignment: Qt.AlignTop
            visible: row.modelData.type === "int"
            editable: true
            from: row.modelData.minimum
            to: row.modelData.maximum > row.modelData.minimum ? row.modelData.maximum : 1000000000
            value: row.modelData.type === "int" ? row.value : 0
            Accessible.name: row.modelData.label
            onValueModified: Settings.setValue(row.modelData.name, value)
        }

        ComboBox {
            objectName: "control"
            Layout.alignment: Qt.AlignTop
            Layout.preferredWidth: 200
            visible: row.modelData.type === "choice"
            model: row.modelData.choices
            textRole: "label"
            valueRole: "value"
            currentIndex: row.modelData.choices.findIndex(c => c.value === row.value)
            Accessible.name: row.modelData.label
            onActivated: Settings.setValue(row.modelData.name, currentValue)
        }

        TextField {
            objectName: "control"
            Layout.alignment: Qt.AlignTop
            Layout.preferredWidth: 200
            visible: row.modelData.type === "string"
            text: row.modelData.type === "string" ? row.value : ""
            Accessible.name: row.modelData.label
            onEditingFinished: Settings.setValue(row.modelData.name, text)
        }

        ToolButton {
            objectName: "reset"
            Layout.alignment: Qt.AlignTop
            icon.name: "arrow-back-up"
            opacity: row.isDefault ? 0 : 1
            enabled: !row.isDefault
            ToolTip.text: qsTr("Reset to the default")
            Accessible.name: qsTr("Reset %1").arg(row.modelData.label)
            onClicked: Settings.reset(row.modelData.name)
        }
    }

    // Commands and their shortcuts by category; click a shortcut and press the new keys.
    component ShortcutList: ListView {
        id: shortcutList

        // The command whose keys are being recorded.
        property string recording: ""

        objectName: "shortcutList"
        clip: true
        model: root.shownCommands
        boundsBehavior: Flickable.StopAtBounds
        section.property: "category"
        section.delegate: Label {
            required property string section

            width: ListView.view.width
            topPadding: Theme.space.m
            bottomPadding: Theme.space.xs
            text: section
            font: Theme.font.uiSmall
            color: Theme.color.textMuted
        }

        ScrollBar.vertical: ScrollBar {}

        Label {
            anchors.centerIn: parent
            visible: shortcutList.count === 0
            text: qsTr("No commands match.")
            color: Theme.color.textMuted
        }

        delegate: RowLayout {
            id: command

            required property var modelData
            readonly property bool recording: shortcutList.recording === modelData.id
            readonly property string clash: {
                const other = root.revision < 0 ? "" : Keybindings.commandUsing(
                                                      command.modelData.shortcut,
                                                      command.modelData.id);
                return other !== "" ? Commands.title(other) : "";
            }

            objectName: "shortcut_" + modelData.id
            width: ListView.view.width - Theme.space.m
            height: Theme.size.row + Theme.space.xs
            spacing: Theme.space.s

            Label {
                Layout.fillWidth: true
                text: command.modelData.title
                elide: Text.ElideRight
            }
            OwlIcon {
                visible: command.clash !== ""
                name: "alert-triangle"
                size: Theme.size.iconSmall
                color: Theme.color.warning

                HoverHandler {
                    id: clashHover
                }
                ToolTip.visible: clashHover.hovered
                ToolTip.text: qsTr("Also the shortcut of “%1”").arg(command.clash)
            }

            // Shows the keys; click to record new ones (Esc cancels, Backspace removes).
            Button {
                id: keysButton

                objectName: "keys"
                Layout.preferredWidth: 160
                flat: !command.recording
                enabled: !command.modelData.local
                text: command.recording ? qsTr("Press keys…") : command.modelData.text !== ""
                                          ? command.modelData.text : "—"
                font.weight: command.modelData.custom ? Font.DemiBold : Font.Normal
                ToolTip.visible: hovered
                ToolTip.text: command.modelData.local ? qsTr("Handled by the focused view") :
                                                        command.modelData.custom ? qsTr(
                                                                                       "Default: %1").arg(
                                                                                       command.modelData.defaultText
                                                                                       || "—") : qsTr(
                                                                                       "Click and press the new keys")
                Accessible.name: qsTr("Shortcut of %1").arg(command.modelData.title)
                onClicked: {
                    shortcutList.recording = command.modelData.id;
                    keysButton.forceActiveFocus();
                }
                onActiveFocusChanged: if (!activeFocus && command.recording)
                                          shortcutList.recording = ""

                // While recording, the keys go here, not to the window's shortcuts.
                Keys.onShortcutOverride: event => event.accepted = command.recording
                Keys.onPressed: event => {
                    if (!command.recording)
                        return;
                    event.accepted = true;
                    if (event.key === Qt.Key_Escape && event.modifiers === Qt.NoModifier) {
                        shortcutList.recording = "";
                        return;
                    }
                    if ((event.key === Qt.Key_Backspace || event.key === Qt.Key_Delete)
                            && event.modifiers === Qt.NoModifier) {
                        Keybindings.setShortcut(command.modelData.id, "");
                        shortcutList.recording = "";
                        return;
                    }
                    const keys = Keybindings.keyText(event.key, event.modifiers);
                    if (keys === "")
                        return;
                    Keybindings.setShortcut(command.modelData.id, keys);
                    shortcutList.recording = "";
                }
            }

            ToolButton {
                objectName: "reset"
                icon.name: "arrow-back-up"
                opacity: command.modelData.custom ? 1 : 0
                enabled: command.modelData.custom
                ToolTip.text: qsTr("Reset to the default")
                Accessible.name: qsTr("Reset the shortcut of %1").arg(command.modelData.title)
                onClicked: Keybindings.reset(command.modelData.id)
            }
        }
    }
}
