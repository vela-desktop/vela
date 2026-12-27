// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound
import QtQuick
import QtTest
import Vela.Controls
import Vela.Gallery
import Vela.Test

TestCase {
    id: test
    name: "Gallery"
    when: windowShown
    property var win
    Component { id: demo; GalleryWindow {} }

    function show(key) {
        win = createTemporaryObject(demo, null, { current: key })
        verify(!!win)
        win.show()
        win.requestActivate()
        tryCompare(win, "active", true)
        tryVerify(() => !!win.example)
        waitForRendering(win.contentItem)
        keyClick(Qt.Key_F6)
        tryVerify(() => win.example.start.activeFocus)
        return win.example
    }
    function cleanup() {
        win?.hide()
        win = null
    }
    function item(name) {
        const child = findChild(win.contentItem, name)
        verify(!!child, name)
        return child
    }

    function test_direct_data() {
        return Array.from(Fixtures.cases).map(key => ({ key, tag: key }))
    }
    function test_direct(row) {
        const page = show(row.key)
        compare(page.actions, 0)
        verify(page.focusHint.length > 10)
        verify(page.guide.length > 10)
        verify(AccessibleProbe.state(page.start).name.length > 0)
        verify(AccessibleProbe.press(item("source")))
        verify(win.sourceShown)
        verify(item("code").text.includes("Example {"))
        verify(AccessibleProbe.press(item("source")))
        verify(!win.sourceShown)
        compare(win.example, page)
        verify(page.start.activeFocus)
        keyClick(Qt.Key_R, Qt.ControlModifier)
        tryVerify(() => win.example && win.example !== page)
        compare(win.current, row.key)
        compare(win.example.actions, 0)
    }

    function test_variants_and_navigation() {
        const page = show("text")
        keyClick(Qt.Key_Return)
        compare(page.actions, 1)
        const light = Theme.light
        const expressive = Theme.expressive
        const motion = Theme.spatialMotion
        const effects = Style.animationEffects
        const large = Theme.fontBody
        const accent = String(Theme.accent)
        function change(field) {
            verify(AccessibleProbe.toggle(item("setting:" + field)))
            verify(!win.settingFailed)
            compare(win.example, page)
        }
        change("warm")
        verify(String(Theme.accent) !== accent)
        change("light")
        compare(Theme.light, !light)
        change("expressive")
        compare(Theme.expressive, !expressive)
        compare(Theme.spatialMotion, motion)
        change("motion")
        compare(Theme.spatialMotion, !motion)
        compare(Style.animationEffects, effects)
        change("effects")
        compare(Style.animationEffects, !effects)
        change("large")
        compare(Theme.fontBody, 20)
        verify(large !== Theme.fontBody)
        change("rtl")
        verify(win.rtl)
        compare(page.actions, 1)
        win.width = 420
        tryVerify(() => win.compact && !win.railOnly)
        mouseClick(item("navigation"))
        tryVerify(() => win.railOnly)
        verify(AccessibleProbe.press(item("case:controls")))
        tryCompare(win, "current", "controls")
        verify(!win.railOnly)
        for (const field of ["large", "warm", "light", "expressive", "motion", "effects"])
            win[field] = field === "expressive" ? expressive : field === "motion" ? motion
                : field === "effects" ? effects : field === "light" ? light : false
        win.apply()
    }

    function test_drag_and_commit() {
        const page = show("controls")
        verify(AccessibleProbe.press(item("add")))
        compare(page.actions, 1)
        const switcher = item("lines")
        switcher.forceActiveFocus()
        keyClick(Qt.Key_Space)
        verify(switcher.checked)
        compare(page.actions, 2)
        const slider = item("zoom")
        slider.forceActiveFocus()
        const x = slider.handle.x + slider.handle.width / 2
        const y = slider.height / 2
        mousePress(slider, x, y)
        for (let i = 1; i < 10; ++i)
            mouseMove(slider, x + 12 * i, y)
        verify(page.previews > 2)
        compare(page.commits, 0)
        mouseRelease(slider, x + 108, y)
        compare(page.commits, 1)
        compare(page.actions, 3)
    }

    function test_back_and_overflow() {
        const page = show("navigation")
        keyClick(Qt.Key_Return)
        compare(page.history.current, "1")
        verify(page.commands.focusCommand("properties"))
        win.width = 370
        tryVerify(() => page.commands.overflow)
        tryVerify(() => page.commands.locate("more").activeFocus)
        keyClick(Qt.Key_Return)
        tryVerify(() => win.inputBlocked)
        keyClick(Qt.Key_Return)
        tryCompare(page, "actions", 2)
        keyClick(Qt.Key_Left, Qt.AltModifier)
        compare(page.history.current, "0")
        verify(page.history.canGoForward)
    }

    function test_nested_and_last_pin() {
        const page = show("menus")
        keyClick(Qt.Key_Return)
        const stack = page.menu
        keyClick(Qt.Key_Right)
        tryCompare(stack.panels, "length", 2)
        keyClick(Qt.Key_F4)
        tryVerify(() => page.hidden && stack.panels.length === 1)
        keyClick(Qt.Key_F3)
        tryCompare(stack.panels[0].visibleEntries, "length", 2)
        const panel = stack.panels[0]
        for (let i = 0; i < 2; ++i) {
            keyClick(Qt.Key_Home)
            keyClick(Qt.Key_Tab)
            verify(panel.pinFocused)
            keyClick(Qt.Key_Return)
            tryCompare(page, "actions", i + 1)
        }
        tryVerify(() => !stack.isOpen)
        mouseClick(page.start)
        verify(!stack.isOpen)
        keyClick(Qt.Key_F3)
        mouseClick(page.start)
        tryVerify(() => stack.isOpen)
        keyClick(Qt.Key_Escape)
        tryVerify(() => !win.inputBlocked)
    }

    function test_sheet_keys() {
        const page = show("sheets")
        const tree = page.tree
        const table = page.table
        tryCompare(tree, "rows", 10000)
        tree.forceActiveFocus()
        keyClick(Qt.Key_Return)
        tryCompare(tree, "rows", 10004)
        keyClick(Qt.Key_Down)
        tryCompare(page, "selected", 11)
        keyClick(Qt.Key_Right)
        compare(page.selectedColumn, 1)
        verify(AccessibleProbe.press(item("sort")))
        tryVerify(() => table.contentY > 200000 && tree.contentY > 200000)
        compare(page.selected, 11)
        compare(page.selectedColumn, 1)
        tree.forceActiveFocus()
        keyClick(Qt.Key_Return)
        tryCompare(tree, "rows", 10000)
        compare(page.selected, 10)
        verify(tree.activeFocus)
    }

    function test_dialog_keeps_draft() {
        const page = show("dialog")
        keyClick(Qt.Key_Return)
        tryVerify(() => page.dialog.current)
        for (let i = 0; i < 14; ++i)
            keyClick(Qt.Key_Tab)
        const field = item("stop:13")
        tryVerify(() => field.activeFocus)
        const title = page.dialog.title
        keyClick(Qt.Key_X)
        keyClick(Qt.Key_F7)
        keyClick(Qt.Key_F8)
        tryVerify(() => page.dialog.title !== title)
        compare(Theme.fontBody, 20)
        compare(field.text, "x")
        verify(field.activeFocus)
        tryVerify(() => {
            const y = field.mapToItem(win.contentItem, 0, 0).y
            return y > 0 && y + field.height < win.height - 60
        })
        keyClick(Qt.Key_F7)
        keyClick(Qt.Key_F8)
        tryCompare(page.dialog, "title", title)
        keyClick(Qt.Key_Escape)
        tryVerify(() => page.start.activeFocus)
        compare(page.actions, 1)
    }

    function test_service_replies() {
        const page = show("service")
        const client = page.client
        const toggle = item("sync")
        keyClick(Qt.Key_Space)
        verify(toggle.checked)
        keyClick(Qt.Key_Space)
        verify(!toggle.checked)
        compare(client.requests, 2)
        verify(AccessibleProbe.press(item("older")))
        verify(client.pending && !client.refused)
        verify(AccessibleProbe.press(item("accept")))
        verify(!client.pending && !toggle.checked)
        verify(AccessibleProbe.toggle(toggle))
        verify(toggle.checked)
        mouseClick(item("refuse"))
        verify(client.refused && !toggle.checked)
        verify(AccessibleProbe.toggle(toggle))
        const ticket = client.requests
        mouseClick(item("connection"))
        verify(!toggle.enabled && !toggle.checked && !client.pending)
        client.reply(ticket, true)
        verify(!toggle.checked)
    }

    function test_retry() {
        const page = show("feedback")
        keyClick(Qt.Key_Return)
        compare(page.message.mode, PageMessage.Error)
        page.message.focusRetry()
        keyClick(Qt.Key_Return)
        compare(page.message.mode, PageMessage.Loading)
        verify(page.start.activeFocus)
        compare(page.actions, 2)
    }
}
