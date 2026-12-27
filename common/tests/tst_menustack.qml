// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls
import Vela.Test 1.0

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

    TestCase {
        name: "MenuStack"
        when: windowShown

        property var ran: []
        property int onClosed: 0

        function init() {
            stack.closeAll(false)
            stack.hiddenEntries = []
            mouseMove(root, 790, 490)
            ran = []
            onClosed = 0
            below.clicks = 0
            opening.clear()
            closed.clear()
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

        function test_window_menu_covers_its_contents() {
            open([entry("Documents")])
            compare(stack.panels[0].fill, Theme.flyout)
            compare(stack.panels[0].fill.a, 1)
        }

        function test_only_the_stack_is_public() {
            let error = ""
            try {
                Qt.createQmlObject("import Vela.Controls; MenuPanel {}", root)
            } catch (e) {
                error = e.toString()
            }
            verify(error.includes("MenuPanel is not a type"), error)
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

        function file(path) {
            return { commandId: path, key: "taskbar.pinned", text: "report.pdf", action: () => run(path) }
        }

        function test_same_label_and_visibility_key_data() {
            return [{ tag: "hide" }, { tag: "reorder" }, { tag: "remove" }, { tag: "ambiguous" }]
        }

        function test_same_label_and_visibility_key(data) {
            open([{ key: "other", text: "First" }, file("A/report.pdf"), file("B/report.pdf")], { keyboard: true })
            const panel = stack.panels[0]
            keyClick(Qt.Key_End)
            compare(panel.currentIndex, 2)
            stack.hiddenEntries = ["other"]
            compare(panel.currentIndex, 1)
            if (data.tag === "reorder")
                panel.entries = [file("B/report.pdf"), file("A/report.pdf")]
            else if (data.tag === "remove")
                panel.entries = [file("A/report.pdf")]
            else if (data.tag === "ambiguous")
                panel.entries = [file("B/report.pdf"), file("B/report.pdf")]
            if (data.tag === "ambiguous" || data.tag === "remove") {
                compare(panel.currentIndex, -1)
                keyClick(Qt.Key_Return)
                wait(20)
                compare(ran, [])
                verify(stack.isOpen)
            } else {
                compare(panel.currentIndex, data.tag === "reorder" ? 0 : 1)
                keyClick(Qt.Key_Return)
                tryCompare(this, "ran", ["B/report.pdf"])
                compare(onClosed, 1)
            }
        }

        function test_first_swap_can_show_the_panel() {
            open([{ text: "&View", children: [entry("Details")] }, entry("Refresh")])
            const motion = findChild(stack.panels[0], "menuEntrance")
            verify(motion.opacity > 0 && motion.opacity < 1)
            keyClick(Qt.Key_Home)
            keyClick(Qt.Key_Right)
            const submenu = findChild(stack.panels[1], "menuEntrance")
            verify(submenu.opacity > 0 && submenu.opacity < 1)
            let previous = 1
            for (const hz of [60, 90, 120, 144, 180, 240, 360]) {
                const sample = Theme.firstFade(hz)
                verify(sample > 0 && sample < previous)
                previous = sample
            }
            compare(Theme.firstFade(0), Theme.firstFade(60))
            stack.closeAll(false)
            wait(0)
            verify(!findChild(stack, "menuEntrance"))
            verify(!stack.pending)
            compare(stack.panels.length, 0)
        }

        function test_keyboard_keeps_plain_rows() {
            open([{ text: "&View", children: [entry("Details")] }, entry("Refresh")])
            const panel = stack.panels[0]
            const row = findChild(panel, "menuRow:0")
            verify(!findChild(panel, "menuPin:0"))
            const previous = panel.visibleEntries
            verify(row)
            keyClick(Qt.Key_Home)
            keyClick(Qt.Key_Right)
            compare(stack.panels.length, 2)
            verify(panel.keyboardMode)
            verify(panel.visibleEntries === previous)
            wait(0)
            compare(findChild(panel, "menuRow:0"), row)
            compare(panel.expandedIndex, 0)
            if ("expanded" in row.Accessible) {
                verify(AccessibleProbe.state(row).expanded)
                keyClick(Qt.Key_Left)
                tryVerify(() => !AccessibleProbe.state(row).expanded)
            }
        }

        function test_arrows_after_pointer_or_touch_data() {
            return [{ tag: "hover" }, { tag: "tap" }]
        }

        function test_arrows_after_pointer_or_touch(data) {
            open([{ iconRow: [entry("Cut"), entry("Copy")] },
                  { text: "Open with", children: [entry("App")] }])
            const panel = stack.panels[0]
            if (data.tag === "hover") {
                hover(0, 1)
                verify(stack.pending)
                keyClick(Qt.Key_Up)
            } else {
                // Touch menus have no hover and start without a selection.
                keyClick(Qt.Key_Down)
                keyClick(Qt.Key_Down)
            }
            compare(panel.currentIndex, 1)
            compare(panel.visibleEntries[panel.currentIndex].text, "Copy")
            wait(500)
            compare(stack.panels.length, 1)
            compare(panel.currentIndex, 1)
            keyClick(Qt.Key_Return)
            tryCompare(this, "ran", ["Copy"])
        }

        function test_rebuild_keeps_the_same_submenu_and_cancels_stale_hover() {
            const item = () => ({ commandId: "folder", text: "Folder", children: [file("A"), file("B")] })
            open([{ key: "unrelated", text: "Extra" }, item()], { keyboard: true })
            keyClick(Qt.Key_Down)
            keyClick(Qt.Key_Right)
            keyClick(Qt.Key_Down)
            stack.hiddenEntries = ["unrelated"]
            compare(stack.panels.length, 2)
            compare(stack.panels[0].currentIndex, 0)
            compare(stack.panels[1].currentIndex, 1)
            stack.panels[0].entries = [item(), entry("Extra")]
            compare(stack.panels.length, 2)
            compare(stack.panels[1].currentIndex, 1)
            keyClick(Qt.Key_Return)
            tryCompare(this, "ran", ["B"])

            open([{ key: "old", text: "Old", children: [entry("A")] },
                  { key: "new", text: "New", children: [entry("B")] }])
            hover(0, 0)
            verify(stack.pending)
            stack.hiddenEntries = ["old"]
            verify(!stack.pending, "old hover queued")
            wait(70)
            verify(!stack.pending, "new hover queued")
            wait(500)
            compare(stack.panels.length, 1)
            stack.hiddenEntries = ["new", "old"]
            verify(!stack.isOpen)
            compare(stack.areas, [])
        }

        function test_tab_and_accessible_actions_reach_the_pin() {
            const pinned = file("B")
            pinned.pin = { pinned: true, label: "&Unpin", toggle: () => run("unpin") }
            open([pinned, { text: "Disabled", enabled: false, action: () => run("bad") }], { keyboard: true })
            const panel = stack.panels[0]
            const pin = findChild(panel, "menuPin:0")
            const row = findChild(panel, "menuRow:0")
            const disabled = findChild(panel, "menuRow:1")
            compare(pin.width, 28)
            compare(pin.height, 28)
            compare(pin.mapToItem(row, 0, 0).x, row.width - 36)
            verify(AccessibleProbe.state(disabled).disabled)
            verify(AccessibleProbe.state(row).selected)
            keyClick(Qt.Key_Tab)
            verify(panel.pinFocused)
            compare(AccessibleProbe.state(pin).name, "Unpin report.pdf")
            verify(AccessibleProbe.state(pin).checked)
            keyClick(Qt.Key_Space)
            compare(ran, ["unpin"])
            verify(pin.visible && pin.enabled)
            verify(panel.visibleEntries[0] === row.entry, "initial entry")
            verify(AccessibleProbe.press(pin))
            tryCompare(this, "ran", ["unpin", "unpin"])
            verify(AccessibleProbe.press(row))
            tryCompare(this, "ran", ["unpin", "unpin", "B"])
            verify(!stack.isOpen)
        }

        function test_repeated_delivery_and_late_disable() {
            let ready = true
            const item = { text: "Open", get enabled() { return ready }, action: () => run("Open") }
            open([item])
            verify(stack.panels[0].entries[0] === item, "input converted")
            verify(stack.panels[0].visibleEntries[0] === item, "filter converted")
            stack.panels[0].trigger(0, false)
            ready = false
            verify(!item.enabled, "closure")
            wait(20)
            compare(ran, [])
            ready = true
            for (let i = 0; i < 2; ++i) {
                open([item])
                stack.panels[0].trigger(0, false)
            }
            tryCompare(this, "ran", ["Open", "Open"])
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
    }
}
