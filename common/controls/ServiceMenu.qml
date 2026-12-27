// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma Singleton

import QtQuick

QtObject {
    // The entries apps add for these files (KDE service menus), in their
    // submenus: a group of their own in the menu, before Properties.
    function entries(services, paths) {
        const out = []
        const submenus = Object.create(null) // a submenu may be called "constructor"
        for (const a of services.actionsFor(paths)) {
            const entry = { key: a.key, text: a.text, icon: a.icon, action: () => services.run(a.id, paths) }
            if (a.submenu) {
                if (!submenus[a.submenu]) {
                    submenus[a.submenu] = { text: a.submenu, children: [] }
                    out.push(submenus[a.submenu])
                }
                submenus[a.submenu].children.push(entry)
            } else {
                out.push(entry)
            }
        }
        return out
    }
}
