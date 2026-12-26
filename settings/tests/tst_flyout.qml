// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls
import "../qml"

// Flyout, in the controls that open one: under the control or, near the
// window's bottom, above it, and always whole inside the window
// (docs/visual-coherence.md §6.14).
Item {
    id: root
    width: 500
    height: 400

    MoreMenu { id: more; entries: [1, 2, 3].map(n => ({ text: "Entry " + n, action: () => {} })) }
    Choice { id: choice; model: ["Center", "Left", "Right"] }
    Choice { id: many; model: Array.from({ length: 60 }, (_, i) => "Entry " + i) }

    Button { id: behind; text: "Behind"; x: 8; y: 310 }
    SignalSpy { id: clicked; target: behind; signalName: "clicked" }

    TestCase {
        name: "Flyout"
        when: windowShown

        function test_dismiss_outside_consumes_the_click() {
            choice.visible = false
            many.visible = false
            more.visible = true
            more.x = 250
            more.y = 10
            clicked.clear()
            mouseClick(more)
            const popup = findChild(more, "menu")
            tryCompare(popup, "opened", true)
            mouseClick(behind)
            tryCompare(popup, "visible", false)
            compare(clicked.count, 0)
            mouseClick(behind)
            compare(clicked.count, 1)
        }

        function test_place_data() {
            const rows = []
            for (const name of ["more", "choice", "many"]) {
                for (const y of [10, 180, 360]) rows.push({ tag: name + " at " + y, name: name, y: y })
            }
            return rows
        }
        function test_place(row) {
            const control = { more: more, choice: choice, many: many }[row.name]
            const popup = row.name === "more" ? findChild(more, "menu") : control.popup
            for (const c of [more, choice, many]) c.visible = c === control
            control.x = 250
            control.y = row.y
            mouseClick(control)
            tryCompare(popup, "opened", true)
            const host = root.Window.window.contentItem
            const inside = () => {
                const p = popup.contentItem.mapToItem(host, -popup.leftPadding, -popup.topPadding)
                return p.y >= 0 && p.y + popup.height <= host.height && p.x >= 0 && p.x + popup.width <= host.width
            }
            tryVerify(inside, 1000, "inside the window")
            // Beside the control, never over it, also the list that has to
            // be shorter than it could.
            const above = row.y > 300 || (row.name === "many" && row.y === 180 && popup.roomAbove > popup.roomBelow)
            tryVerify(() => {
                const y = popup.contentItem.mapToItem(host, 0, -popup.topPadding).y
                return Math.abs(y - (above ? row.y - 2 - popup.height : row.y + control.height + 2)) < 0.01
            }, 1000, "beside the control")
            popup.close()
            tryCompare(popup, "visible", false)
        }
    }
}
