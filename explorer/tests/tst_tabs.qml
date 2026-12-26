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

        function cleanup() { Ops.jobs = [] }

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

        function test_extend_from_a_keyboard_cursor_before_first_selection() {
            tryCompare(c.model, "count", 300)
            c.focusView()
            keyClick(Qt.Key_Home, Qt.ControlModifier)
            compare(c.model.currentIndex, 0)
            compare(c.model.selectionCount, 0)
            keyClick(Qt.Key_End, Qt.ShiftModifier)
            compare(c.model.selectionCount, 300)
            keyClick(Qt.Key_Up, Qt.ShiftModifier)
            compare(c.model.selectionCount, 299)
        }

        function test_shift_follows_the_entry_across_sorting() {
            tryCompare(c.model, "count", 300)
            c.model.sortBy(0, false)
            const start = c.model.pathAt(2)
            c.pressItem(2, Qt.LeftButton, Qt.NoModifier)
            c.releaseItem(2, Qt.LeftButton, Qt.NoModifier)
            c.model.sortBy(0, true)
            const row = c.model.indexOf(start)
            verify(row > 10)
            c.pressItem(row - 1, Qt.LeftButton, Qt.ShiftModifier)
            c.releaseItem(row - 1, Qt.LeftButton, Qt.ShiftModifier)
            compare(c.model.selectionCount, 2)
            compare(c.model.selectedPaths(), [c.model.pathAt(row - 1), start])

            // A release at the previous coordinates must not collapse
            // the selection onto a different row that moved underneath.
            c.pressItem(row, Qt.LeftButton, Qt.NoModifier)
            c.model.sortBy(0, false)
            c.releaseItem(row, Qt.LeftButton, Qt.NoModifier)
            compare(c.model.selectionCount, 2)
            verify(c.model.isSelected(2))
        }

        function test_modal_blocks_external_drags() {
            const target = findChild(win.contentItem, "fileTab:1")
            tryVerify(() => target.width > 0)
            tryVerify(() => c.model.count > 0)
            const x = c.width - 80
            const y = c.height - 100
            verify(Ops.enterFiles(c, x, y))
            Ops.conflict(1, "first.txt", TestFolder)
            verify(!Ops.dropFiles(c, x, y))
            compare(asked.count, 0)
            verify(!Ops.enterFiles(target, 30, 14))
            compare(win.current, c)
            keyClick(Qt.Key_Escape)
            verify(win.inputBlocked)
            verify(!Ops.enterFiles(target, 30, 14))
            compare(win.current, c)
            tryVerify(() => !win.inputBlocked)
            verify(Ops.enterFiles(c, x, y))
            verify(Ops.dropFiles(c, x, y))
            tryCompare(asked, "count", 1)
            compare(asked.signalArguments[0][0], "drop")
            verify(Ops.enterFiles(target, 30, 14))
            compare(win.current, b)
            Ops.dropFiles(target, 30, 14)
        }

        function test_modal_covers_menu_actions() {
            const panel = openOnB()
            const row = findChild(panel, "menuRow:3")
            verify(row)
            Ops.conflict(1, "first.txt", TestFolder)
            Ops.press(row)
            wait(20)
            compare(win.tabs.length, 3)
            verify(win.tabs.includes(b))
            keyClick(Qt.Key_Escape)
            tryVerify(() => !findChild(win, "fileConflict").visible)
            if (b.menus.isOpen)
                keyClick(Qt.Key_Escape)
            tryVerify(() => !win.inputBlocked)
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

        function test_destination_data() {
            const cases = []
            for (const command of ["folder", "file", "shortcut", "paste", "links"]) {
                for (const change of ["navigate", "switch", "close", "remove", "clipboard"]) {
                    if (change === "clipboard" && command !== "paste" && command !== "links")
                        continue
                    for (const when of ["inMenu", "queued"])
                        cases.push({ tag: [command, change, when].join("-"), command, change, when })
                }
            }
            return cases
        }

        function test_destination(data) {
            Ops.clipboardToken = "first"
            const origin = data.change === "remove" ? Ops.disposableDirectory(false) : TestFolder
            verify(origin.length > 0)
            if (origin !== TestFolder)
                c.navigate(origin)
            const menus = c.menus
            const key = c.model.directoryId
            const entries = c.backgroundEntries()
            const create = entries.find(e => e.key === "folder.new")
            const target = data.command === "paste" ? entries.find(e => e.key === "folder.paste")
                : data.command === "links" ? entries.find(e => e.key === "folder.pasteShortcut")
                : create.children[{ folder: 0, shortcut: 1, file: 3 }[data.command]]
            menus.open([target], 20, 20, { keyboard: true })
            const change = () => {
                if (data.change === "navigate") c.navigate(directory)
                if (data.change === "switch") win.currentIndex = 1
                if (data.change === "close") win.closeTab(2)
                if (data.change === "remove") compare(Ops.disposableDirectory(true), origin)
                if (data.change === "clipboard") Ops.clipboardToken = "changed"
            }
            if (data.when === "inMenu") {
                change()
                wait(10)
            }
            menus.panels[0].trigger(0, true)
            if (data.when === "queued")
                change()
            wait(20)
            if (["close", "remove", "clipboard"].includes(data.change)) {
                compare(asked.count, 0)
            } else {
                compare(asked.count, 1)
                compare(asked.signalArguments[0][0], data.command)
                compare(asked.signalArguments[0][1][0], origin)
                if (data.command === "shortcut") {
                    verify(key)
                    compare(asked.signalArguments[0][1][1], key)
                } else
                    compare(asked.signalArguments[0][1][1], "", "no selection in a different view")
            }
        }

        function test_arrival_data() {
            return ["active", "rename", "switch", "navigate", "reopen", "superseded",
                    "reorder", "earlier", "replace", "conflict"].map(tag => ({ tag }))
        }

        function test_arrival(data) {
            const first = TestFolder + "/file-000.txt"
            const second = TestFolder + "/file-001.txt"
            const result = TestFolder + (data.tag === "replace" ? "/file-007.txt" : "/file-002.txt")
            tryVerify(() => a.model.count === 300 && c.model.count === 300)
            a.model.select(a.model.indexOf(first))
            c.model.select(c.model.indexOf(second))
            c.paste()
            compare(asked.count, 1)
            const request = asked.signalArguments[0][1][1]
            verify(request.length > 0)
            if (data.tag === "switch") {
                win.currentIndex = 0
                a.renamingPath = first
            } else if (data.tag === "navigate") {
                c.navigate(directory)
                c.navigate(TestFolder, second)
            } else if (data.tag === "reopen") {
                win.closeTab(2)
                win.newTab(TestFolder, second)
                c = win.current
            } else if (data.tag === "reorder") {
                win.moveTab(2, 0)
            } else if (data.tag === "earlier") {
                win.closeTab(1)
            } else if (data.tag === "replace") {
                verify(Ops.replaceFixture())
            } else if (data.tag === "conflict") {
                Ops.conflict(1, "file-002.txt", TestFolder)
                tryVerify(() => win.inputBlocked)
            } else if (data.tag === "superseded") {
                c.paste()
                verify(asked.signalArguments[1][1][1] !== request)
            }
            tryVerify(() => c.model.selectedPaths()[0] === second)
            if (data.tag === "conflict")
                findChild(win, "fileConflict").close("keep")
            Ops.arrive(result, data.tag === "rename", request)
            if (data.tag === "conflict")
                tryVerify(() => !win.inputBlocked)
            const selected = ["active", "rename", "replace", "reorder", "earlier", "conflict"].includes(data.tag)
            compare(a.model.selectedPaths(), [first])
            if (data.tag === "replace")
                wait(450)
            tryVerify(() => c.model.selectedPaths()[0] === (selected ? result : second), 1500)
            compare(c.renamingPath, data.tag === "rename" ? result : "")
            if (data.tag === "switch") {
                compare(a.renamingPath, first)
                compare(win.current, a)
            } else if (data.tag === "superseded") {
                Ops.arrive(result, false, asked.signalArguments[1][1][1])
                tryVerify(() => c.model.selectedPaths()[0] === result)
            }
            if (data.tag === "rename")
                c.cancelRename()
            if (data.tag === "switch") {
                wait(350) // A filesystem refresh must leave the other editor alone.
                compare(a.renamingPath, first)
                a.cancelRename()
            }
            // Replaying the same notification cannot steal the selection.
            c.model.select(c.model.indexOf(second))
            Ops.arrive(result, false, request)
            compare(c.model.selectedPaths(), [second])
        }

        function test_arrival_replaced_after_notification() {
            const result = TestFolder + "/file-007.txt"
            tryVerify(() => c.model.count === 300)
            const selected = TestFolder + "/file-001.txt"
            c.model.select(c.model.indexOf(selected))
            c.createFolder()
            compare(asked.count, 1)
            const request = asked.signalArguments[0][1][1]
            Ops.arrive(result, true, request)
            verify(Ops.replaceFixture())
            wait(500)
            compare(c.renamingPath, "")
            compare(c.model.selectedPaths(), [selected])
        }

        function test_preview_belongs_to_the_requested_tab() {
            tryVerify(() => c.model.count > 1)
            verify(!a.peek && !b.peek && !c.peek)
            c.focusView()
            keyClick(Qt.Key_Home)
            keyClick(Qt.Key_Space)
            tryVerify(() => c.peek?.visible === true)
            verify(!a.peek && !b.peek)
            const item = c.peek
            compare(item.path, c.model.selectedPaths()[0])
            keyClick(Qt.Key_Down)
            compare(item.path, c.model.selectedPaths()[0])
            keyClick(Qt.Key_Escape)
            verify(!item.visible)
            keyClick(Qt.Key_Space)
            compare(c.peek, item)
            verify(item.visible)
            c.navigate(directory)
            verify(!item.visible)
        }

        function test_interrupted_deletions_wait_for_the_active_overlay() {
            const menu = openOnB()
            Ops.interruptedDeletions([TestFolder])
            verify(!findChild(win, "interruptedDeletion"))
            keyClick(Qt.Key_Escape)
            tryVerify(() => findChild(win, "interruptedDeletion")?.visible === true)
            verify(win.inputBlocked)
            keyClick(Qt.Key_Return)
            tryCompare(win, "currentIndex", 3)
            compare(win.current.location, TestFolder)
            tryVerify(() => !win.inputBlocked)
            compare(win.recovered.length, 0)
        }

        function test_deletion_report() {
            verify(!findChild(win, "deletionReport"))
            Ops.jobs = [{ id: 725, title: "Deleting", doneTitle: "Deleted", done: 1, total: 2,
                           finished: true, error: "Partial", hasResults: true }]
            tryVerify(() => !!findChild(win.contentItem, "deletionResults:725"))
            mouseClick(findChild(win.contentItem, "deletionResults:725"))
            const report = findChild(win, "deletionReport")
            tryVerify(() => report.visible)
            const list = findChild(report, "deletionItems")
            compare(list.count, 2)
            tryVerify(() => list.height > 0 && !!list.itemAtIndex(0))
            compare(list.itemAtIndex(0).Accessible.name, "<b>plain text</b>, Deleted")
            verify(win.inputBlocked)
            keyClick(Qt.Key_Escape)
            tryVerify(() => !win.inputBlocked)
            Ops.jobs = []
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
