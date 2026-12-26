// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// The page title with the path, like Windows 11: "System  ›  Display", where
// the earlier pieces are links.
Breadcrumbs {
    id: header
    property var crumbs: []
    required property MenuStack menus
    signal navigate(string name)

    heading: true
    items: crumbs.map(c => ({ key: c.name, title: c.title }))
    overflowLabel: qsTr("Parent pages")
    onActivated: key => navigate(key)
    onShowMenu: (entries, opener, initial) => {
        const p = opener.mapToItem(menus, 0, opener.height)
        menus.open(entries, p.x, p.y + 2, { keyboard: opener.visualFocus, initialCommand: initial })
    }
}
