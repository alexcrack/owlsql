// SPDX-License-Identifier: GPL-3.0-or-later
pragma ComponentBehavior: Bound

import QtQuick
import OwlSql.App
import OwlSql.Theme

// A feature plugin's workspace tab (specs/plugins.md §3.4): the plugin's QML, given its model.
// A tab the plugin just opened has its uid; a restored one is made again from its saved state —
// or, when its plugin isn't loaded, shows a placeholder that keeps the state for next time.
Rectangle {
    id: root

    // The tab kind ("dashboard.activity").
    required property string kind
    // The tab the plugin opened (Plugins.workspaceTabOpened); "" for a restored one.
    property string uid
    // The state it was saved with (a restored tab), or opened with.
    property string savedState
    // The key the plugin opened it with (openTab(): one tab per key); kept with the state.
    property string savedKey
    // Plugins.workspaceTab() / createWorkspaceTab(): {ok, uid, qml, model} or {ok: false, plugin}.
    property var content: ({})

    // Saved with the workspace: the plugin's state, or the one kept for a missing plugin.
    function viewState(): var {
        return {
            state: root.content.ok ? Plugins.workspaceTabState(root.content.uid) : root.savedState,
            key: root.savedKey
        };
    }

    function release() {
        if (root.content.ok)
            Plugins.releaseWorkspaceTab(root.content.uid);
    }

    color: Theme.color.bgCanvas
    Component.onCompleted: {
        root.content = root.uid !== "" ? Plugins.workspaceTab(root.uid) : Plugins.createWorkspaceTab(
                                             root.kind, root.savedState, root.savedKey);
        if (root.content.ok)
            view.setSource(root.content.qml, {
                               model: root.content.model
                           });
    }

    Loader {
        id: view

        objectName: "pluginTabView"
        anchors.fill: parent
    }

    EmptyState {
        objectName: "pluginTabMissing"
        anchors.fill: parent
        visible: root.content.ok === false
        iconName: "puzzle"
        title: qsTr("Plugin not loaded")
        text: qsTr(
                  "This tab needs the “%1” plugin. It keeps its contents until the plugin is back.").arg(
                  root.content.plugin ?? root.kind)
    }
}
