// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls
import Vela.Test
import "../qml"

Item {
    width: 900
    height: 200

    TestLook { id: look }
    MenuStack { id: headingMenus }
    PageHeader {
        id: initial
        y: 90
        width: 760
        maximumWidth: width
        menus: headingMenus
        crumbs: [{ name: "system", title: "System" }]
    }
    PageHeader {
        menus: headingMenus
        id: header
        crumbs: [{ name: "system", title: "Sistema" }, { name: "power", title: "Alimentazione e batteria" }]
    }

    TestCase {
        name: "PageHeader"
        when: windowShown

        function test_initial_heading() {
            const label = findChild(initial, "crumbLabel")
            compare(label.text, "System")
            verify(!label.truncated)
            verify(label.width >= label.implicitWidth)
        }

        function test_live_font() {
            const natural = header.implicitWidth
            try {
                verify(look.apply("fontTitle=36\n"))
                compare(header.fontSize, 36)
                verify(header.implicitWidth > natural)
            } finally {
                verify(look.apply(""))
            }
            compare(header.implicitWidth, natural)
        }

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
