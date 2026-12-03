// SPDX-License-Identifier: GPL-3.0-or-later
import QtQuick
import OwlSql.Theme

// A session: the "server" icon in its colour tag (design-system.md §3.4) — one of red, orange,
// amber, green, teal, blue, violet, pink.
OwlIcon {
    property string tag: "green"

    name: "server"
    size: Theme.size.iconSmall
    color: Theme.color["tag" + tag.charAt(0).toUpperCase() + tag.slice(1)] ?? Theme.color.textMuted
    Accessible.ignored: true
}
