// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls
import Vela.Test
import "../qml"

// Choice.qml: a disabled drop-down looks disabled, all of it (Taskbar's
// alignment while a pill places the apps itself), and doesn't open.
Item {
    width: 400
    height: 300

    TestLook { id: look }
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

    ChoiceRow {
        id: adapter
        title: "Adapter"
        controlName: "adapter"
        property var addresses: []
        property var selected: []
        options: addresses.map(k => ({ key: k, text: "Adapter " + k }))
        currentIndex: addresses.indexOf("A")
        onChosen: (index, key) => selected.push([index, key])
        y: 120
    }
    SignalSpy { id: selections; target: choice; signalName: "chosen" }

    TestCase {
        name: "Choice"
        when: windowShown

        function init() {
            adapter.addresses = ["A", "B", "C"]
            adapter.selected = []
            choice.model = ["Center", "Left"]
            selections.clear()
        }
        function cleanup() {
            findChild(adapter, "adapter").popup.close()
            adapter.usable = true
            choice.usable = true
            choice.popup.close()
        }

        function test_live_font() {
            const original = choice.contentWidth
            try {
                verify(look.apply("fontBody=26\n"))
                compare(choice.font.pixelSize, 26)
                verify(choice.contentWidth > original)
            } finally {
                verify(look.apply(""))
            }
            compare(choice.contentWidth, original)
        }

        function test_changing_options_data() {
            const cases = []
            for (const keyboard of [false, true]) {
                for (const change of ["reorder", "remove", "disable", "duplicate", "none"])
                    cases.push({tag: (keyboard ? "keyboard " : "pointer ") + change, keyboard, change})
            }
            return cases
        }

        function test_changing_options(data) {
            const picker = findChild(adapter, "adapter")
            mouseMove(choice, 5, 5)
            picker.forceActiveFocus(Qt.TabFocusReason)
            keyClick(Qt.Key_Space)
            tryCompare(picker.popup, "opened", true)
            const rows = picker.popup.contentItem
            tryVerify(() => !!rows.itemAtIndex(1))
            const item = rows.itemAtIndex(1)
            const point = item.mapToItem(adapter, 16, item.height / 2)
            if (data.keyboard) {
                keyClick(Qt.Key_Down)
                compare(picker.highlightedIndex, 1)
            } else {
                mousePress(adapter, point.x, point.y)
                verify(item.pressed)
            }
            if (data.change === "reorder")
                adapter.addresses = ["B", "C", "A"]
            else if (data.change === "remove")
                adapter.addresses = ["A", "C"]
            else if (data.change === "duplicate")
                adapter.addresses = ["A", "B", "B"]
            else if (data.change === "disable")
                adapter.usable = false
            if (data.keyboard)
                keyClick(Qt.Key_Return)
            else
                mouseRelease(adapter, point.x, point.y)
            tryCompare(picker.popup, "visible", false)
            compare(adapter.selected, data.change === "reorder" ? [[0, "B"]] : data.change === "none" ? [[1, "B"]] : [])
            tryCompare(picker, "presented", null)
            tryCompare(picker, "currentIndex", adapter.addresses.indexOf("A"))
        }

        function test_keyed_current_index_after_update() {
            const picker = findChild(adapter, "adapter")
            adapter.addresses = ["C", "B", "A"]
            tryCompare(picker, "currentIndex", 2)
            compare(picker.displayText, "Adapter A")
            picker.forceActiveFocus(Qt.TabFocusReason)
            keyClick(Qt.Key_Up)
            compare(adapter.selected, [[1, "B"]])
            compare(picker.currentIndex, 2)
        }

        function test_index_only_cancels_on_revision() {
            choice.forceActiveFocus(Qt.TabFocusReason)
            keyClick(Qt.Key_Space)
            tryCompare(choice.popup, "opened", true)
            keyClick(Qt.Key_Down)
            choice.model = ["Left", "Center"]
            tryCompare(choice.popup, "visible", false)
            keyClick(Qt.Key_Return)
            compare(selections.count, 0)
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
