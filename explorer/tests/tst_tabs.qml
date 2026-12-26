// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import "../qml" as Files

Item {
    width: 900
    height: 600

    Component { id: windowComponent; Files.Main {} }
    SignalSpy { id: asked; target: Ops; signalName: "asked" }

    TestCase {
        name: "FilesTabs"
        when: windowShown
        property var win
        property var a
        property var b
        property var c
        readonly property string directory: TestFolder + "/.."

        function init() {
            win = createTemporaryObject(windowComponent, null)
            verify(win)
            win.show()
            win.requestActivate()
            tryVerify(() => win.active)
            a = win.current
            win.newTab(directory, "")
            b = win.current
            win.newTab(TestFolder, "")
            c = win.current
            asked.clear()
            Ops.launchOK = true
            waitForPolish(win.contentItem)
        }

        function openOnB() {
            const button = findChild(win.contentItem, "fileTab:1")
            verify(button)
            compare(button.modelData, b)
            compare(b.location, directory)
            tryVerify(() => button.x >= button.width)
            mouseClick(button, 30, 14, Qt.RightButton)
            verify(b.menus.isOpen)
            return b.menus.panels[0]
        }

        function test_resolve_tab_data() {
            const cases = []
            for (const command of ["duplicate", "move", "close", "others"]) {
                for (const change of ["reorder", "remove"]) {
                    for (const when of ["inMenu", "queued"])
                        cases.push({ tag: [command, change, when].join("-"), command, change, when })
                }
            }
            return cases
        }

        function test_resolve_tab(data) {
            const menu = openOnB()
            const index = { duplicate: 0, move: 1, close: 3, others: 4 }[data.command]
            const change = () => {
                if (data.change === "remove")
                    win.closeTab(1)
                else
                    win.moveTab(1, 2)
            }
            if (data.when === "inMenu") {
                change()
                wait(10) // Repeater destroyed the opening delegate.
            }
            menu.trigger(index, false)
            if (data.when === "queued")
                change()
            wait(20)
            compare(asked.count, data.change !== "remove" && data.command === "move" ? 1 : 0)
            if (data.change === "remove") {
                compare(win.tabs, [a, c])
                compare(win.current, c)
            } else if (data.command === "duplicate") {
                compare(win.tabs.length, 4)
                compare(win.current.location, directory)
                verify(win.current !== b)
            } else if (data.command === "others") {
                compare(win.tabs, [b])
                compare(win.current, b)
            } else {
                if (data.command === "move")
                    compare(asked.signalArguments[0][1], [directory])
                compare(win.tabs, [a, c])
                compare(win.current, c)
            }
        }

        function test_drag_resolves_both_tabs() {
            win.queueTabMove(b, c)
            win.moveTab(0, 2)
            tryVerify(() => win.tabs[0] === c)
            compare(win.tabs, [c, b, a])
            compare(win.current, c)
            win.queueTabMove(b, a)
            win.closeTab(2)
            wait(20)
            compare(win.tabs, [c, b])
        }

        function test_failed_launch_leaves_the_original_open() {
            Ops.launchOK = false
            openOnB().trigger(1, true)
            tryCompare(asked, "count", 1)
            compare(win.tabs, [a, b, c])
            compare(win.current, c)
        }

        function test_closing_an_earlier_tab_keeps_the_current_tab() {
            win.currentIndex = 1
            win.closeTab(0)
            compare(win.current, b)
            compare(win.currentIndex, 0)
        }
    }
}
