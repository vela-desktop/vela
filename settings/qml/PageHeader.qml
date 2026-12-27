// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound

import QtQuick
import Vela.Controls

// The page title with the path, like Windows 11: "System  ›  Display", where
// the earlier pieces are links.
Breadcrumbs {
    id: header
    property var crumbs: []
    required property MenuStack menus
    signal navigate(string name)

    property real maximumWidth: Infinity
    FontMetrics {
        id: metrics
        font.pixelSize: Theme.fontTitle
        font.weight: Theme.weightEmphasis
    }
    // Reserve the arrows and the pixel of padding for each heading.
    // Once the text reaches 20 px, Breadcrumbs moves parents into the menu.
    readonly property real textWidth: {
        void metrics.font // advanceWidth() alone does not track font changes.
        return crumbs.reduce((sum, crumb) => sum + Math.ceil(metrics.advanceWidth(crumb.title)), 0)
    }
    readonly property real gapWidth: Math.max(0, crumbs.length - 1) * 32 + crumbs.length
    implicitWidth: Math.max(0, Math.min(maximumWidth, textWidth + gapWidth))
    fontSize: !textWidth || textWidth + gapWidth <= width ? Theme.fontTitle
        : Math.max(20, Math.floor(Theme.fontTitle * (width - gapWidth) / textWidth))

    heading: true
    items: crumbs.map(c => ({ key: c.name, title: c.title }))
    overflowLabel: qsTr("Parent pages")
    onActivated: key => navigate(key)
    onShowMenu: (entries, opener, initial, keyboard) => {
        const p = opener.mapToItem(menus, 0, opener.height)
        menus.open(entries, p.x, p.y + 2, { keyboard, initialCommand: initial })
    }
}
