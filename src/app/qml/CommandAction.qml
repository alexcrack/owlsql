// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import QtQuick.Templates as T

// An Action bound to a registered command: title and shortcut come from Commands and follow
// keybinding overrides; `enabled` is reported to Commands, so the command palette lists the
// command only while it can run (decision 220). CommandAction { command: "view.toggleSidebar" }
T.Action {
    id: action

    required property string command

    text: Commands.titles[command] ?? ""
    shortcut: Commands.shortcuts[command] ?? ""
    onTriggered: Commands.trigger(command)
    onEnabledChanged: Commands.setEnabled(action.command, action.enabled)
    Component.onCompleted: Commands.setEnabled(action.command, action.enabled)
}
