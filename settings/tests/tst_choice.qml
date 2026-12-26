// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls
import "../qml"

// Choice.qml: a disabled drop-down looks disabled, all of it (Taskbar's
// alignment while a pill places the apps itself), and doesn't open.
Item {
    width: 400
    height: 300

    Choice {
        id: choice
        x: 20
        y: 20
        model: ["Center", "Left"]
    }
    Choice {
        id: many
        x: 200
        y: 20
        model: Array.from({ length: 60 }, (_, i) => "Entry " + i)
    }

    TestCase {
        name: "Choice"
        when: windowShown

        function cleanup() {
            choice.usable = true
            choice.popup.close()
        }

        function test_disabled_fades_text_and_chevron_too() {
            compare(choice.opacity, 1)
            choice.usable = false
            verify(!choice.enabled)
            // The whole control, not only its background: the text and the
            // chevron are its children.
            compare(choice.opacity, 0.45)
            mouseClick(choice)
            verify(!choice.popup.visible, "a disabled drop-down opened")
        }

        // The rows pass under a still pointer.
        function test_the_wheel_over_the_rows_data() {
            return [{ tag: "top", at: 0.05 }, { tag: "middle", at: 0.5 }, { tag: "bottom", at: 0.95 }]
        }
        function test_the_wheel_over_the_rows(row) {
            mouseClick(many)
            tryCompare(many.popup, "opened", true)
            const rows = many.popup.contentItem
            compare(rows.objectName, "choiceRows")
            const y = rows.height * row.at
            mouseMove(rows, 40, y - 3)
            mouseMove(rows, 40, y)
            tryVerify(() => rows.itemAt(40, y + rows.contentY).hovered)
            const from = rows.contentY
            for (let i = 0; i < 10; ++i) {
                mouseWheel(rows, 40, y, 0, -120)
                wait(10)
            }
            tryCompare(rows, "moving", false)
            // The row the pointer is on, once they stop, comes wholly into
            // view: less than a row.
            verify(Math.abs(rows.contentY - from - 720) < 36, "contentY " + from + " -> " + rows.contentY)
            mouseMove(rows, 40, y - 1)
            tryVerify(() => rows.itemAt(40, y - 1 + rows.contentY).hovered)
            many.popup.close()
            tryCompare(many.popup, "visible", false)
        }

        function test_enabled_opens() {
            mouseClick(choice)
            tryCompare(choice.popup, "visible", true)
        }
    }
}
