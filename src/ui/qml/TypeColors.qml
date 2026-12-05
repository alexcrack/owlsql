// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import OwlSql.App
import OwlSql.Theme

// The value color of each type family (ResultModel.family; design-system.md §3.5): the theme's,
// replaced by the grid.colors.dark / grid.colors.light settings; settings.json edits apply live.
// Shared by the data grid and the structure tab's lists.
//   TypeColors { id: typeColors }  …  color: typeColors.of(family)
QtObject {
    id: root

    property var _dark: Settings.value("grid.colors.dark")
    property var _light: Settings.value("grid.colors.light")

    readonly property var colors: {
        const custom = (Theme.dark ? root._dark : root._light) ?? {};
        const colors = {
            integer: Theme.color.gridInteger,
            real: Theme.color.gridReal,
            text: Theme.color.gridText,
            binary: Theme.color.gridBinary,
            datetime: Theme.color.gridDate,
            spatial: Theme.color.gridSpatial,
            boolean: Theme.color.gridBoolean,
            json: Theme.color.gridJson,
            uuid: Theme.color.gridUuid,
            network: Theme.color.gridNetwork,
            other: Theme.color.textPrimary
        };
        for (const family in custom)
            colors[family] = custom[family];
        return colors;
    }

    readonly property Connections _watch: Connections {
        target: Settings

        function onValueChanged(key: string, value: var) {
            if (key === "grid.colors.dark")
                root._dark = value;
            else if (key === "grid.colors.light")
                root._light = value;
        }
    }

    function of(family: string): color {
        return root.colors[family] ?? Theme.color.textPrimary;
    }
}
