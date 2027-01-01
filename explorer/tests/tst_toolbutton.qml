// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls
import "../qml"
import "../../common/tests/colors.js" as Colors

// File Explorer's ToolButton: Qt's tool button with Vela's subtle colors,
// faded; `checked` rests on the hover color; Tab focuses it, a click doesn't;
// the tooltip after a moment (docs/visual-coherence.md §6.8).
Item {
    id: root
    width: 400
    height: 300

    Item { id: start; focus: true; activeFocusOnTab: true; width: 10; height: 10 }
    ToolButton { id: copy; x: 20; y: 20; icon.name: "edit-copy"; tooltip: "Copy (Ctrl+C)" }
    ToolButton { id: sort; x: 80; y: 20; icon.name: "view-sort"; text: "Sort"; menu: true }
    ToolButton { id: pane; x: 200; y: 20; icon.name: "help-about"; text: "Details"; checked: true }
    ToolButton { id: paste; x: 20; y: 80; icon.name: "edit-paste"; usable: false }
    QtObject { id: files; property int count: 3; property int selectionCount: 0; property bool loading: false }
    StatusBar { id: status; anchors { left: parent.left; right: parent.right; bottom: parent.bottom } model: files }
    SignalSpy { id: clicks; target: copy; signalName: "clicked" }

    Component { id: filesWindow; Main {} }
    SignalSpy { id: asked; target: Ops; signalName: "asked" }
    TestCase {
        name: "FilesCopy"
        when: windowShown
        property var win
        property var page
        property var button
        readonly property string original: TestFolder + "/file-000.txt"
        readonly property string second: TestFolder + "/file-001.txt"

        function init() {
            win = createTemporaryObject(filesWindow, null, { minimumWidth: 300 })
            verify(win)
            win.show()
            win.requestActivate()
            tryVerify(() => win.active)
            page = win.current
            button = findChild(page, "command:file.copy")
            verify(button)
            tryVerify(() => page.model.indexOf(original) >= 0)
            page.model.select(page.model.indexOf(original))
            page.focusView()
            tryVerify(() => page.viewFocused && button.enabled)
            asked.clear()
        }

        function cleanup() { Languages.italian(false) }

        function selectSecond() {
            // The folder can deliver the two files in separate batches.
            tryVerify(() => page.model.indexOf(second) >= 0)
            page.model.select(page.model.indexOf(second))
            compare(page.model.selectedPaths(), [second])
        }

        function checkCopy(path) {
            tryCompare(asked, "count", 1)
            compare(asked.signalArguments[0][0], "copy")
            compare(asked.signalArguments[0][1], [path])
        }

        function test_overflow_focus_and_command() {
            const bar = findChild(page, "fileCommands")
            const more = findChild(bar, "command:more")
            const details = findChild(bar, "command:details")
            win.width = 1200
            tryVerify(() => button.visible)
            button.forceActiveFocus(Qt.TabFocusReason)
            verify(button.activeFocus)
            // Below the normal minimum to force Copy into overflow even
            // in English. Its position also depends on language and font.
            win.width = 300
            tryVerify(() => !button.visible)
            tryVerify(() => more.activeFocus, 800, "focus follows the relocated action")
            verify(more.mapToItem(bar, more.width, 0).x < details.x)
            win.width = 1200
            tryVerify(() => button.activeFocus, 800, "restore focus")
            win.width = 300
            tryVerify(() => more.activeFocus)
            keyClick(Qt.Key_Return)
            tryVerify(() => page.menus.isOpen)
            const panel = page.menus.panels[0]
            const at = panel.visibleEntries.findIndex(e => e.commandId === "file.copy")
            verify(at >= 0)
            compare(panel.currentIndex, at)
            compare(panel.visibleEntries[at].text, page.copyAction.text)
            compare(panel.visibleEntries[at].enabled, button.enabled)
            selectSecond()
            keyClick(Qt.Key_Return)
            checkCopy(original)
            page.focusView()
            win.width = 1200
            tryVerify(() => button.visible)
            verify(page.viewFocused)
        }

        function test_width_and_language() {
            const bar = findChild(page, "fileCommands")
            const more = findChild(bar, "command:more")
            const details = findChild(bar, "command:details")
            for (const italian of [true, false]) {
                verify(Languages.italian(italian))
                for (const width of [640, 740, 800, 1024, 1200, 660]) {
                    win.width = width
                    waitForPolish(bar)
                    tryVerify(() => more.mapToItem(bar, more.width, 0).x < details.x)
                    const entries = bar.overflowEntries()
                    for (const b of bar.commands)
                        compare(entries.some(e => e.commandId === b.commandId), !b.visible, b.commandId)
                }
            }
        }

        function test_dispatch_data() {
            return ["click", "space", "return", "enter", "assistive", "shortcut"].map(tag => ({ tag }))
        }

        function test_dispatch(data) {
            compare(button.width, Theme.expressive ? 28 : 32)
            compare(button.icon.name, "edit-copy")
            compare(button.Accessible.name, "Copy (Ctrl+C)")
            if (data.tag === "click")
                mouseClick(button)
            else if (data.tag === "assistive")
                verify(Ops.press(button))
            else if (data.tag === "shortcut")
                keyClick(Qt.Key_C, Qt.ControlModifier)
            else {
                button.forceActiveFocus(Qt.TabFocusReason)
                keyClick(({ space: Qt.Key_Space, return: Qt.Key_Return, enter: Qt.Key_Enter })[data.tag])
                Ops.repeatEnter(win)
            }
            checkCopy(original)
            wait(10)
            compare(asked.count, 1)
        }

        function test_text_and_other_pages_data() {
            return ["editor", "home:", "thispc:", "noSelection", "inactive"].map(tag => ({ tag }))
        }

        function test_text_and_other_pages(data) {
            if (data.tag === "editor") {
                page.focusAddress()
                const editor = findChild(page, "addressEditor")
                tryVerify(() => editor.activeFocus && editor.selectedText.length > 0)
                compare(page.model.selectedPaths(), [original])
            } else if (data.tag === "noSelection") {
                page.model.clearSelection()
                verify(!button.enabled)
                mouseClick(button)
            } else if (data.tag === "inactive") {
                win.newTab(TestFolder, "")
                tryVerify(() => !button.enabled)
                page.copyAction.trigger()
            } else {
                page.navigate(data.tag)
                verify(!button.enabled)
                mouseClick(button)
            }
            keyClick(Qt.Key_C, Qt.ControlModifier)
            wait(20)
            compare(asked.count, 0)
        }

        function test_menu_opens_on_one_file_toolbar_follows_the_selection() {
            page.itemMenu(page.model.indexOf(original), 50, 50, false)
            const panel = page.menus.panels[0]
            const row = panel.visibleEntries[0].iconRow
            const index = row.findIndex(entry => entry.key === "file.copy")
            verify(index >= 0)
            compare(row[index].text, page.copyAction.text)
            selectSecond()
            panel.activated(0, index)
            checkCopy(original)
            asked.clear()
            mouseClick(button)
            checkCopy(second)
        }
    }

    TestCase {
        name: "ToolButton"
        when: windowShown
        function stateLayerColor(amount) {
            const c = Theme.surfaceVariantText
            return Qt.rgba(c.r, c.g, c.b, amount)
        }
        readonly property color rest: Theme.expressive ? stateLayerColor(0) : Theme.subtleRest
        readonly property color hover: Theme.expressive ? stateLayerColor(Theme.stateHover) : Theme.subtleHover
        readonly property color pressed: Theme.expressive ? stateLayerColor(Theme.statePressed) : Theme.subtlePressed

        function init() {
            mouseMove(root, 390, 290)
            start.forceActiveFocus()
            clicks.clear()
            tryVerify(() => Colors.same(copy.background.color, rest), 2000)
        }

        function test_states_reach_their_colors() {
            mouseMove(copy, 5, 5)
            tryVerify(() => Colors.same(copy.background.color, hover), 2000, "hovered")
            mousePress(copy, 5, 5)
            tryVerify(() => Colors.same(copy.background.color, pressed), 2000, "pressed")
            mouseRelease(copy, 5, 5)
            mouseMove(root, 390, 290)
            tryVerify(() => Colors.same(copy.background.color, rest), 2000, "back at rest")
            verify(Colors.same(pane.background.color, Theme.expressive ? Theme.secondaryContainer : hover), "checked rests on the hover color")
        }

        function test_hover_fades() {
            mouseMove(copy, 5, 5)
            wait(Theme.fast / 3)
            verify(Colors.between(copy.background.color, rest, hover))
        }

        function test_size_and_content() {
            compare(copy.width, Theme.expressive ? 28 : 32)
            compare(copy.height, 32)
            verify(sort.width > 60)
            const content = sort.contentItem.children[0]
            verify(content.children[2].visible, "the menu's arrow")
            verify(!copy.contentItem.children[0].children[2].visible)
            compare(String(content.children[0].source), Theme.icons + "view-sort")
        }

        function test_click_space_and_enter_activate_tab_shows_the_ring() {
            mouseClick(copy)
            compare(clicks.count, 1)
            verify(!copy.activeFocus, "a click keeps the keyboard with the view")
            keyClick(Qt.Key_Tab)
            verify(copy.activeFocus)
            verify(copy.background.children[0].visible)
            keyClick(Qt.Key_Space)
            keyClick(Qt.Key_Return)
            keyClick(Qt.Key_Enter)
            compare(clicks.count, 4)
            mouseClick(pane)
            verify(pane.checked, "the caller's binding decides, not a click")
        }

        function test_unusable() {
            compare(paste.enabled, false)
            compare(paste.opacity, 0.4)
            const spy = createTemporaryObject(spyComponent, root, { target: paste, signalName: "clicked" })
            mouseClick(paste)
            compare(spy.count, 0)
        }

        function test_tooltip() {
            compare(copy.Accessible.name, "Copy (Ctrl+C)")
            compare(sort.Accessible.name, "Sort")
            // Under the button or, once shown, in the window's content.
            const tip = findChild(copy, "tooltip") || findChild(copy.Window.window.contentItem, "tooltip")
            mouseMove(copy, 5, 5)
            verify(!tip.visible)
            tryVerify(() => tip.visible, 2000, "after a moment")
            mouseClick(copy)
            verify(!tip.visible, "a click hides it")
        }

        // At the bottom of the window, where there is no room below.
        function test_tooltip_of_the_status_bar() {
            const button = status.children[1].children[0]
            compare(button.tooltip, "Details")
            const tip = findChild(button, "tooltip")
            mouseMove(button, 5, 5)
            tryVerify(() => tip.visible, 2000)
            const host = root.Window.window.contentItem
            const p = tip.mapToItem(host, 0, 0)
            verify(p.y >= 0 && p.y + tip.height <= host.height, "inside the window: " + p.y)
        }

        Component { id: spyComponent; SignalSpy {} }
    }
}
