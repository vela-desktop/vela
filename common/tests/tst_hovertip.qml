// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls

// HoverTip: after a moment, beside its control and whole inside the window
// wherever the control is (docs/visual-coherence.md §6.14).
Item {
    id: root
    width: 400
    height: 300

    Rectangle {
        id: control
        width: 30
        height: 24
        HoverHandler { id: hover }
        HoverTip { id: tip; target: control; text: "A tooltip"; hovered: hover.hovered }
    }

    TestCase {
        name: "HoverTip"
        when: windowShown

        function init() {
            mouseMove(root, 200, 150)
            tryCompare(tip, "visible", false)
        }

        function test_touch_cancels_the_mouse_tip_until_pointer_motion() {
            control.x = 100
            control.y = 90
            mouseMove(control, 5, 6)
            tryVerify(() => tip.visible)
            const f = touchEvent(control)
            f.press(0, control, 7, 9).commit()
            verify(!tip.visible)
            f.release(0, control, 7, 9).commit()
            wait(720)
            verify(!tip.visible)
            mouseMove(root, 200, 150)
            mouseMove(control, 5, 7)
            tryVerify(() => tip.visible)
        }

        function test_place_data() {
            return [
                { tag: "middle", x: 180, y: 60, above: false },
                { tag: "bottom", x: 180, y: 274, above: true },
                { tag: "bottom right", x: 368, y: 274, above: true },
                { tag: "top left", x: 2, y: 2, above: false },
                { tag: "just enough room", x: 180, y: 300 - 24 - 6 - tip.height - 4, above: false },
                { tag: "one unit less", x: 180, y: 300 - 24 - 6 - tip.height - 3, above: true }
            ]
        }
        function test_place(row) {
            control.x = row.x
            control.y = row.y
            mouseMove(control, 5, 5)
            verify(!tip.visible)
            tryCompare(tip, "visible", true, 2000)
            compare(tip.Accessible.role, Accessible.ToolTip)
            const host = root.Window.window.contentItem
            const p = tip.mapToItem(host, 0, 0)
            verify(p.x >= 4 && p.x + tip.width <= host.width - 4, "x " + p.x)
            verify(p.y >= 4 && p.y + tip.height <= host.height - 4, "y " + p.y)
            compare(p.y, row.above ? row.y - 6 - tip.height : row.y + 24 + 6)
        }

        function test_text_wider_than_the_window_wraps() {
            const line = tip.height
            tip.text = "A tooltip in a language that takes many more words to say the same thing, " +
                "and more again, past what a window of this width has room for"
            control.x = 180
            control.y = 60
            mouseMove(control, 5, 5)
            tryCompare(tip, "visible", true, 2000)
            verify(tip.height > line)
            compare(tip.x, 4)
            verify(tip.x + tip.width <= root.Window.window.contentItem.width - 4, "width " + tip.width)
            tip.text = "A tooltip"
        }

        function test_dismissed_until_hovered_again() {
            control.x = 180
            control.y = 60
            mouseMove(control, 5, 5)
            tryCompare(tip, "visible", true, 2000)
            tip.dismiss()
            verify(!tip.visible)
            wait(800)
            verify(!tip.visible)
        }
    }
}
