// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls
import "../qml"

Item {
    width: 900
    height: 200

    MenuStack { id: headingMenus }
    PageHeader {
        menus: headingMenus
        id: header
        crumbs: [{ name: "system", title: "Sistema" }, { name: "power", title: "Alimentazione e batteria" }]
    }

    TestCase {
        name: "PageHeader"
        when: windowShown

        // Shrink the text first, then move parent pages into the menu.
        function test_fits() {
            // Relative to the width it has here: fonts differ.
            header.maximumWidth = Infinity
            compare(header.fontSize, Theme.fontTitle)
            compare(header.hiddenCount, 0)
            const natural = header.width
            header.maximumWidth = natural - 20
            verify(header.fontSize < Theme.fontTitle && header.fontSize >= 20)
            tryVerify(() => header.width <= header.maximumWidth + 1)
            header.maximumWidth = 200
            compare(header.fontSize, 20)
            tryVerify(() => header.width <= 201)
            tryCompare(header, "hiddenCount", 1)
            header.maximumWidth = Infinity
            compare(header.fontSize, Theme.fontTitle)
            tryCompare(header, "width", natural)
        }
    }
}
