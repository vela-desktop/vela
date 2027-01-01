// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls
import Vela.Test

// One level of a menu (MenuPanel.qml) as the entries change under it: the
// icon row reachable from the keyboard, as wide as its buttons, no taller
// than the output with its rows scrolling, and the keyboard selection
// following its entry when Settings hides another.
Item {
    id: root
    width: 600
    height: 300

    TestLook { id: look }

    readonly property var iconRow: ({ iconRow: [
        { key: "file.cut", icon: "edit-cut", text: "Cut" },
        { key: "file.copy", icon: "edit-copy", text: "Copy" },
        { key: "file.rename", icon: "edit-rename", text: "Rename" },
        { key: "file.share", icon: "document-share", text: "Share" },
        { key: "file.delete", icon: "edit-delete", text: "Delete" }
    ] })

    Component {
        id: stackComponent
        MenuStack { anchors.fill: parent }
    }

    TestCase {
        name: "MenuPanel"
        when: windowShown

        function make(properties) {
            const stack = createTemporaryObject(stackComponent, root)
            stack.open(properties.entries, 10, 10, { keyboard: !!properties.keyboardMode })
            const panel = stack.panels[0]
            panel.currentIndex = -1
            return panel
        }
        function texts(panel) {
            return panel.visibleEntries.map(e => e.separator ? "|" : e.iconRow ? "[icons]" : e.text)
        }

        function test_middle_button_does_not_trigger_a_command() {
            const panel = make({ entries: [{ text: "Notes" }] })
            let opened = 0
            panel.activated.connect(() => ++opened)
            waitForRendering(panel)
            mouseClick(panel, 52, 18, Qt.MiddleButton)
            compare(opened, 0)
            mouseClick(panel, 52, 18, Qt.LeftButton)
            compare(opened, 1)
        }

        function test_hold_a_recent_file_for_pin_and_remove() {
            const entries = [{ text: "Notes", pin: { pinned: false }, context: [{ text: "Pin" }] }]
            for (let i = 0; i < 15; ++i)
                entries.push({ text: "File " + i })
            const panel = make({ entries: entries })
            let opened = 0, menus = 0
            panel.activated.connect(() => ++opened)
            panel.contextRequested.connect(() => ++menus)
            waitForRendering(panel)
            const list = findChild(panel, "menuRows")
            tryVerify(() => Math.abs(list.mapToItem(panel, 0, 0).y) < 1)
            verify(list.interactive)
            const f = touchEvent(panel)
            const stack = panel.parent
            const previous = Style.touchTolerance
            try {
                verify(look.setTouchTolerance(24))
                compare(Style.touchTolerance, 24)
                f.press(0, panel, 52, 30).commit()
                for (const y of [26, 22, 18, 14, 12]) {
                    f.move(0, panel, 52, y).commit()
                    wait(20)
                }
                wait(500)
                compare(menus, 0)
                f.release(0, panel, 52, 12).commit()
            } finally {
                verify(look.apply(""))
                compare(Style.touchTolerance, previous)
            }
            compare(opened, 0)
            compare(menus, 1)
            compare(list.contentY, 0)
            compare(stack.panels.length, 2)
            stack.closeFrom(1)
            mouseClick(panel, 52, 18, Qt.RightButton)
            compare(menus, 2)
            stack.closeFrom(1)
            wait(32)
            f.press(0, panel, 52, 18).commit()
            f.release(0, panel, 52, 18).commit()
            compare(opened, 1)
        }

        function test_icon_row_buttons_are_rows_from_the_keyboard() {
            const entries = [root.iconRow, { text: "Open" }]
            compare(texts(make({ entries: entries })), ["[icons]", "Open"])
            const keyboard = make({ entries: entries, keyboardMode: true })
            compare(texts(keyboard), ["Cut", "Copy", "Rename", "Share", "Delete", "|", "Open"])
            keyboard.move(1)
            compare(keyboard.currentIndex, 0, "the arrows reach Cut")
        }

        function test_the_icon_row_counts_in_the_width() {
            const panel = make({ entries: [root.iconRow] })
            verify(panel.width >= 8 + 5 * 36 + 4 * 4 + 8, "width " + panel.width)
        }

        function test_a_long_menu_scrolls_within_the_output() {
            const entries = []
            for (let i = 0; i < 20; ++i) {
                entries.push({ text: "Entry " + i })
            }
            const panel = make({ entries: entries, keyboardMode: true })
            verify(panel.contentHeight > root.height)
            compare(panel.height, root.height - 16)
            verify(panel.y >= 8 && panel.y + panel.height <= root.height - 8)
            const scroller = findChild(panel, "menuRows")
            verify(scroller.interactive)
            compare(scroller.contentY, 0)
            keyClick(Qt.Key_End)
            compare(panel.currentIndex, 19)
            verify(scroller.contentY > 0, "the last row scrolled into view")
            verify(panel.rowY(19) + panel.rowHeight <= scroller.contentY + scroller.height + panel.padding)
        }

        // The rows pass under a still pointer, near an edge too.
        function test_the_wheel_over_the_rows_data() {
            return [{ tag: "top", at: 0.05 }, { tag: "middle", at: 0.5 }, { tag: "bottom", at: 0.97 }]
        }
        function test_the_wheel_over_the_rows(row) {
            const panel = make({ entries: Array.from({ length: 60 }, (_, i) => ({ text: "Entry " + i })) })
            const scroller = findChild(panel, "menuRows")
            const y = scroller.height * row.at
            mouseMove(scroller, 40, y - 3)
            mouseMove(scroller, 40, y)
            tryVerify(() => panel.currentIndex >= 0)
            const from = scroller.contentY
            for (let i = 0; i < 10; ++i) {
                mouseWheel(scroller, 40, y, 0, -120)
                // With effects off, 10 ms is the shortest flick itself.
                // Wait for it to finish before sending the next notch.
                if (Theme.motion === 0) {
                    tryCompare(scroller, "moving", false)
                    compare(scroller.contentY, from + 72 * (i + 1))
                } else {
                    wait(10)
                }
            }
            tryCompare(scroller, "moving", false)
            compare(scroller.contentY, from + 720)
            tryCompare(panel, "currentIndex", Math.floor((from + 720 + y - panel.padding) / panel.rowHeight))
            mouseMove(root, 590, 290)
        }

        function test_a_short_menu_does_not_scroll() {
            const panel = make({ entries: [{ text: "A" }, { text: "B" }] })
            compare(panel.height, panel.contentHeight)
            verify(!findChild(panel, "menuRows").interactive)
        }

        function test_the_selection_follows_its_entry_when_the_rows_change() {
            const panel = make({ entries: [{ commandId: "a", text: "View" }, { commandId: "b", text: "Sort by" }, { commandId: "c", text: "Refresh" }] })
            const changed = signalSpy.createObject(root, { target: panel, signalName: "layoutChanged" })
            panel.currentIndex = 1
            panel.entries = [{ commandId: "b", text: "Sort by" }, { commandId: "c", text: "Refresh" }]
            compare(panel.currentIndex, 0, "still on Sort by")
            compare(changed.count, 1)
            panel.entries = [{ commandId: "c", text: "Refresh" }]
            compare(panel.currentIndex, -1, "Sort by gone: no selection, not Refresh")
            keyClick(Qt.Key_Right) // nothing selected: no submenu, no error
        }

        Component {
            id: signalSpy
            SignalSpy {}
        }
    }
}
