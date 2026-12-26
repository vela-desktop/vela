// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls
import "../qml"

Item {
    width: 900
    height: 200

    PageHeader {
        id: header
        crumbs: [{ name: "system", title: "Sistema" }, { name: "power", title: "Alimentazione e batteria" }]
    }

    TestCase {
        name: "PageHeader"
        when: windowShown

        // In a narrow window the path shrinks to fit, then its end is cut.
        function test_fits() {
            // Relative to the width it has here: fonts differ.
            header.maximumWidth = Infinity
            compare(header.fontSize, Theme.fontTitle)
            const natural = header.width
            header.maximumWidth = natural - 20
            verify(header.fontSize < Theme.fontTitle && header.fontSize >= 20)
            tryVerify(() => header.width <= header.maximumWidth + 1)
            header.maximumWidth = 200
            compare(header.fontSize, 20)
            tryVerify(() => header.width <= 201)
            header.maximumWidth = Infinity
            compare(header.fontSize, Theme.fontTitle)
            tryCompare(header, "width", natural)
        }
    }
}
