// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls
import "../qml"

// A menu with its submenus (MenuStack.qml), as the shell's window and Files
// host it: what opens and closes, when the host hears of it, and that nothing
// is left over the window once there is nothing to show.
Item {
    id: root
    width: 800
    height: 500

    MouseArea {
        id: below
        property int clicks: 0
        anchors.fill: parent
        onClicked: ++clicks
    }
    MenuStack { id: stack; anchors.fill: parent }

    SignalSpy { id: opening; target: stack; signalName: "opening" }
    SignalSpy { id: closed; target: stack; signalName: "closed" }

    SignalSpy { id: pointed; target: stack; signalName: "barEntryRequested" }
    SignalSpy { id: stepped; target: stack; signalName: "barStepRequested" }

    TestCase {
        name: "MenuStack"
        when: windowShown

        property var ran: []
        property int onClosed: 0

        function init() {
            stack.closeAll(false)
            mouseMove(root, 790, 490)
            ran = []
            onClosed = 0
            below.clicks = 0
            opening.clear()
            closed.clear()
            pointed.clear()
            stepped.clear()
        }
        function run(name) { ran = ran.concat([name]) }
        function entry(name) { return { text: name, action: () => run(name) } }
        function open(entries, options) {
            stack.open(entries, 20, 20, Object.assign({ onClosed: () => ++onClosed }, options || {}))
        }
        // The middle of a row, in the panel.
        function click(level, index, button) {
            const panel = stack.panels[level]
            mouseClick(panel, 60, panel.rowY(index) + panel.rowHeight / 2, button || Qt.LeftButton)
        }
        function hover(level, index) {
            const panel = stack.panels[level]
            const y = panel.rowY(index) + panel.rowHeight / 2
            mouseMove(panel, 60, y)
            mouseMove(panel, 62, y)
        }

        function test_an_entry_runs_once_with_the_menu_closed() {
            let openThen = null
            open([{ text: "Open", action: () => { run("Open"); openThen = stack.isOpen } }])
            verify(stack.isOpen)
            compare(opening.count, 1)
            compare(stack.areas.length, 1)
            click(0, 0)
            tryCompare(this, "ran", ["Open"])
            compare(openThen, false)
            compare(onClosed, 1)
            compare(closed.count, 1)
            compare(stack.areas, [], "nothing left to blur")
            wait(20)
            compare(ran, ["Open"])
        }

        function test_a_click_outside_closes_and_stops_there() {
            open([entry("Open")])
            mouseClick(root, 700, 400)
            verify(!stack.isOpen)
            compare(onClosed, 1)
            compare(below.clicks, 0)
            mouseClick(root, 700, 400)
            compare(below.clicks, 1)
        }

        function test_nothing_to_show_opens_nothing() {
            open([{ separator: true }, { header: "Recent" }])
            verify(!stack.isOpen)
            compare(opening.count, 0)
            compare(onClosed, 1, "the caller hears that it is over")
            mouseClick(root, 700, 400)
            compare(below.clicks, 1)
        }

        function test_another_menu_takes_the_place() {
            open([entry("First")])
            closed.clear()
            open([entry("Second"), entry("Third")])
            verify(stack.isOpen)
            compare(stack.panels.length, 1)
            compare(closed.count, 0, "the host's window stays")
            compare(onClosed, 0)
        }

        function test_submenus_wait_for_the_mouse_to_rest() {
            open([{ text: "New", children: [entry("Folder")] }, entry("Refresh"), entry("Properties")])
            hover(0, 0)
            compare(stack.panels.length, 1)
            tryVerify(() => stack.panels.length === 2, 2000)
            // Across another entry and into the submenu: it stays.
            hover(0, 1)
            hover(1, 0)
            wait(500)
            compare(stack.panels.length, 2)
            compare(stack.areas.length, 2)
            // Resting on another entry closes it.
            hover(0, 2)
            tryVerify(() => stack.panels.length === 1, 2000)
        }

        function test_submenus_from_the_keyboard() {
            open([{ text: "New", children: [entry("Folder"), entry("Shortcut")] }, entry("Refresh")], { keyboard: true })
            compare(stack.panels[0].currentIndex, 0)
            keyClick(Qt.Key_Right)
            compare(stack.panels.length, 2)
            compare(stack.panels[1].currentIndex, 0)
            keyClick(Qt.Key_Left)
            compare(stack.panels.length, 1)
            keyClick(Qt.Key_Right)
            keyClick(Qt.Key_Down)
            keyClick(Qt.Key_Return)
            tryCompare(this, "ran", ["Shortcut"])
            verify(!stack.isOpen)
        }

        // A jump list (Taskbar.qml) rebuilds its rows after the pin.
        function pins(files) {
            return files.map(name => ({ text: name, action: () => run(name),
                pin: { pinned: true, toggle: () => { files.splice(files.indexOf(name), 1) } } }))
        }
        function clickPin(index) {
            hover(0, index) // the pin shows under the mouse
            const panel = stack.panels[0]
            mouseClick(panel, panel.width - 22 - panel.padding, panel.rowY(index) + panel.rowHeight / 2)
        }

        function test_unpinning_keeps_the_menu_while_it_has_rows() {
            const files = ["a.txt", "b.txt"]
            open(pins(files), { rebuild: () => pins(files), minWidth: 256 })
            clickPin(0)
            compare(files, ["b.txt"])
            verify(stack.isOpen)
            compare(stack.panels[0].visibleEntries.map(e => e.text), ["b.txt"])
            compare(onClosed, 0)
        }

        // The last pinned file, with the other entries hidden in Settings: an
        // empty menu used to stay, taking the next click.
        function test_unpinning_the_last_row_closes_the_menu() {
            const files = ["a.txt"]
            open(pins(files), { rebuild: () => pins(files), minWidth: 256 })
            clickPin(0)
            compare(files, [])
            verify(!stack.isOpen)
            compare(stack.panels.length, 0)
            compare(onClosed, 1)
            compare(closed.count, 1)
            mouseClick(root, 700, 400)
            compare(below.clicks, 1)
        }

        function test_changed_rows_close_the_submenu() {
            open([{ text: "New", children: [entry("Folder")] }, entry("Refresh")])
            stack.openSubmenu(stack.panels[0], 0, 0, false)
            compare(stack.panels.length, 2)
            stack.panels[0].entries = [entry("Refresh")]
            compare(stack.panels.length, 1)
            verify(stack.isOpen)
        }

        function test_empty_submenu_closes_itself() {
            open([{ text: "New", children: [entry("Folder")] }, entry("Refresh")])
            stack.openSubmenu(stack.panels[0], 0, 0, false)
            compare(stack.panels.length, 2)
            stack.panels[1].entries = []
            compare(stack.panels.length, 1)
            verify(stack.isOpen)
        }

        // A menu bar (docs/renderer.md §9.7) from y 100 to 132, its menu under it.
        function openBar(entries, options) {
            stack.open(entries, 100, 132, Object.assign({
                onClosed: () => ++onClosed, flipY: 100,
                bar: { id: 1, y: 100, height: 32, entries: [{ id: 1, x: 100, width: 50 }, { id: 2, x: 150, width: 60 }] }
            }, options || {}))
        }

        function test_the_pointer_goes_along_the_bar() {
            openBar([entry("Open")])
            mouseMove(root, 170, 110)
            mouseMove(root, 172, 110)
            verify(pointed.count > 0)
            compare(pointed.signalArguments[pointed.count - 1][0], 2)
            verify(stack.isOpen)
            mouseClick(root, 170, 110)
            verify(!stack.isOpen)
            compare(onClosed, 1)
            compare(below.clicks, 0)
        }

        function test_a_resting_pointer_is_not_a_choice() {
            mouseMove(root, 170, 110)
            openBar([entry("Open")], { keyboard: true })
            waitForRendering(stack)
            mouseMove(root, 170, 110)
            compare(pointed.count, 0)
            mouseMove(root, 175, 112)
            mouseMove(root, 176, 112)
            verify(pointed.count > 0)
        }

        function test_the_arrows_leave_for_the_next_menu() {
            openBar([entry("Open"), { text: "New", children: [entry("Folder")] }], { keyboard: true })
            keyClick(Qt.Key_Right)
            keyClick(Qt.Key_Left)
            compare(stepped.signalArguments.map(a => a[0]), [1, -1])
            verify(stack.isOpen)
            // On a submenu's entry it opens, and Left comes back from it.
            keyClick(Qt.Key_Down)
            keyClick(Qt.Key_Right)
            compare(stack.panels.length, 2)
            compare(stepped.count, 2)
            keyClick(Qt.Key_Left)
            compare(stack.panels.length, 1)
            compare(stepped.count, 2)
            // Right in the submenu: on to the next menu.
            keyClick(Qt.Key_Right)
            keyClick(Qt.Key_Right)
            compare(stepped.count, 3)
        }

        function test_an_underlined_letter_comes_first() {
            const entries = [{ text: "Copy file location", action: () => run("location") },
                { text: "&Copy", action: () => run("copy") }]
            open(entries, { keyboard: true })
            keyClick(Qt.Key_C)
            verify(stack.isOpen, "a choice between the two")
            openBar(entries, { keyboard: true })
            keyClick(Qt.Key_C)
            tryCompare(this, "ran", ["copy"])
        }

        function test_other_menus_have_no_bar() {
            open([entry("Open")], { keyboard: true })
            keyClick(Qt.Key_Right)
            compare(stepped.count, 0)
            keyClick(Qt.Key_Left)
            verify(!stack.isOpen)
        }

        // Without room below the bar, the menu ends above it, not over it.
        function test_above_the_bar_without_room() {
            const many = []
            for (let i = 0; i < 8; ++i) {
                many.push(entry("Entry " + i))
            }
            stack.open(many, 100, 432, { flipY: 400, bar: { id: 1, y: 400, height: 32, entries: [] } })
            const panel = stack.panels[0]
            tryVerify(() => panel.y + panel.height <= 400)
            verify(panel.y >= 0)
        }
    }
}
