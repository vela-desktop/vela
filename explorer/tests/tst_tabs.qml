// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest

Item {
    width: 900
    height: 600

    TabTestCase {
        name: "FilesTabs"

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

        function test_copy_only_drops_keep_the_original() {
            tryVerify(() => c.model.count > 0)
            const x = c.width - 80
            const y = c.height - 100
            verify(Ops.enterFiles(c, x, y))
            verify(Ops.dropFiles(c, x, y))
            tryCompare(asked, "count", 1)
            compare(Ops.lastDropAction(), 1)
            // A regular file drag still uses the automatic action.
            verify(Ops.enterFiles(c, x, y, Qt.CopyAction | Qt.MoveAction))
            verify(Ops.dropFiles(c, x, y, Qt.CopyAction | Qt.MoveAction))
            tryCompare(asked, "count", 2)
            compare(Ops.lastDropAction(), 0)
            verify(Ops.enterFiles(c, x, y, Qt.CopyAction))
            verify(Ops.dropFiles(c, x, y, Qt.CopyAction, 2))
            compare(Ops.lastDropAction(), 1)
            verify(Ops.enterFiles(c, x, y, Qt.MoveAction))
            verify(Ops.dropFiles(c, x, y, Qt.MoveAction))
            compare(Ops.lastDropAction(), 2)
            verify(Ops.enterFiles(c, x, y, Qt.MoveAction))
            verify(!Ops.dropFiles(c, x, y, Qt.MoveAction, 1))
            compare(asked.count, 4)
            // A refused transfer must keep the offer at its source.
            verify(Ops.enterFiles(c, x, y))
            verify(!Ops.dropFiles(c, x, y, Qt.CopyAction, 0, false))
            compare(asked.count, 5)
            verify(!Ops.enterFiles(c, x, y, Qt.LinkAction))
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
            // Deliver Escape without pumping the event loop. A slow keyClick
            // can finish the exit before we try the drag during dismissal.
            const prompt = findChild(win, "fileConflict")
            verify(prompt)
            Ops.shortcut(win, Qt.Key_Escape, Qt.NoModifier)
            verify(prompt.visible && prompt.closing)
            verify(win.inputBlocked)
            verify(!Ops.enterFiles(target, 30, 14))
            compare(win.current, c)
            tryCompare(prompt, "visible", false)
            verify(!win.inputBlocked)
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
            const tab = findChild(win.contentItem, "fileTab:1")
            const y = panel.rowY(3) + panel.rowHeight / 2
            compare(panel.visibleEntries[3].icon, "tab-close")
            Ops.conflict(1, "first.txt", TestFolder)
            verify(!panel.enabled)
            mouseClick(panel, panel.width / 2, y)
            Ops.press(tab)
            compare(win.current, c)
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
