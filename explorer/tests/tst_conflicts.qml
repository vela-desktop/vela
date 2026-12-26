// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls
import "../qml" as Files

// Exercise the real window's shortcuts and the synchronous second question
// from FileOps.resolveConflict. The test service never copies a file.
Item {
    id: root
    width: 800
    height: 600

    Component { id: windowComponent; Files.Main {} }
    SignalSpy { id: renames; target: Ops; signalName: "asked" }
    SignalSpy { id: answers; target: Ops; signalName: "resolved" }

    TestCase {
        name: "FilesConflicts"
        when: windowShown
        property var win
        property var prompt

        function init() {
            win = createTemporaryObject(windowComponent, null)
            verify(win)
            win.show()
            win.requestActivate()
            tryVerify(() => win.active)
            win.newTab(TestFolder, "")
            win.current.navigate(TestFolder + "/..")
            win.current.focusView()
            verify(!findChild(win, "fileConflict"))
            answers.clear()
        }

        function firstConflict() {
            Ops.conflict(1, "first.txt", TestFolder)
            prompt = findChild(win, "fileConflict")
            verify(prompt)
        }

        function blocked() {
            const page = win.current
            const location = page.location
            Navigation.backRequested(win)
            Ops.shortcut(win, Qt.Key_Left, Qt.AltModifier)
            Ops.shortcut(win, Qt.Key_Tab, Qt.ControlModifier)
            Ops.shortcut(win, Qt.Key_W, Qt.ControlModifier)
            compare(win.current, page)
            compare(win.tabs.length, 2)
            compare(page.location, location)
            verify(win.inputBlocked)
        }

        function test_hold_through_next_question_data() {
            return test_next_question_data()
        }

        function test_hold_through_next_question(data) {
            firstConflict()
            const button = findChild(prompt, "button:replace")
            waitForRendering(prompt)
            mousePress(button)
            verify(button.pressed)
            if (data.accessible)
                verify(Ops.press(button))
            else
                keyClick(Qt.Key_Return)
            tryCompare(answers, "count", 1)
            verify(prompt.text.includes("second.txt"))
            mouseRelease(button)
            waitForRendering(prompt)
            compare(answers.count, 1)
            mouseClick(button)
            compare(answers.count, 2)
        }

        function test_error_above_pending_conflict() {
            firstConflict()
            win.showError("Failed elsewhere")
            const top = win.inputRoute.overlay
            verify(top !== prompt)
            waitForRendering(top)
            mouseClick(findChild(top, "button:ok"))
            tryCompare(top, "visible", false)
            compare(answers.count, 0)
            verify(prompt.current)
            keyClick(Qt.Key_Escape)
            tryCompare(answers, "count", 1)
            compare(answers.signalArguments[0][0], "cancel")
        }

        function test_delayed_action_data() {
            const rows = []
            for (const kind of ["item", "overflow", "rename"]) {
                rows.push({ tag: kind, kind, changed: false })
                rows.push({ tag: kind + "-changed", kind, changed: true })
            }
            return rows
        }

        function test_delayed_action(row) {
            const path = TestFolder + "/file-007.txt"
            const page = win.current
            page.navigate(TestFolder, path)
            tryCompare(page.model, "selectionCount", 1)
            const key = page.model.listedKey(path)
            verify(key)
            const command = row.kind === "rename" ? "file.rename" : "file.delete"
            const button = findChild(page, "command:" + command)
            tryVerify(() => button && button.enabled)
            const entry = row.kind === "item"
                ? page.itemEntries([path])[0].iconRow.find(e => e.key === command)
                : button.entry([path])
            if (row.changed) {
                verify(Ops.replaceFixture())
                page.model.reload()
                tryVerify(() => !page.model.loading && !!page.model.listedKey(path)
                    && page.model.listedKey(path) !== key)
                page.model.select(page.model.indexOf(path))
            }
            renames.clear()
            entry.action()
            if (row.kind === "rename") {
                compare(page.renamingPath, row.changed ? "" : path)
                page.cancelRename()
            } else {
                compare(renames.count, row.changed ? 0 : 1)
                entry.action()
                compare(renames.count, row.changed ? 0 : 1)
            }
        }

        function test_replaced_while_renaming_data() {
            return ["menu", "editor", "retry"].map(tag => ({ tag }))
        }

        function test_replaced_while_renaming(row) {
            const path = TestFolder + "/file-007.txt"
            const page = win.current
            page.navigate(TestFolder, path)
            tryCompare(page.model, "selectionCount", 1)
            const key = page.model.listedKey(path)
            verify(key)
            const rename = page.itemEntries([path])[0].iconRow.find(entry => entry.key === "file.rename")
            if (row.tag !== "menu") {
                keyClick(Qt.Key_F2)
                tryCompare(page, "renamingPath", path)
                tryVerify(() => win.activeFocusItem?.selectAll !== undefined)
                keyClick(Qt.Key_X)
                if (row.tag === "retry") {
                    keyClick(Qt.Key_Return)
                    tryVerify(() => win.inputBlocked)
                }
            }
            renames.clear()
            verify(Ops.replaceFixture())
            page.model.reload()
            tryVerify(() => !page.model.loading && !!page.model.listedKey(path)
                && page.model.listedKey(path) !== key)
            if (row.tag === "retry") {
                keyClick(Qt.Key_Return)
                tryVerify(() => !win.inputBlocked)
            } else if (row.tag === "menu") {
                rename.action()
            }
            wait(0)
            compare(page.renamingPath, "")
            compare(renames.count, 0)
        }

        function test_rename_error_keeps_focus() {
            win.current.navigate(TestFolder, TestFolder + "/file-001.txt")
            tryCompare(win.current.model, "selectionCount", 1)
            renames.clear()
            keyClick(Qt.Key_F2)
            tryCompare(win.current, "renamingPath", TestFolder + "/file-001.txt")
            tryVerify(() => win.activeFocusItem && win.activeFocusItem.selectAll !== undefined)
            keyClick(Qt.Key_A, Qt.ControlModifier)
            keyClick(Qt.Key_X)
            keyClick(Qt.Key_Return)
            tryCompare(renames, "count", 1)
            verify(win.inputBlocked)
            keyClick(Qt.Key_Return)
            if (win.inputBlocked)
                compare(win.current.renamingPath, "")
            tryVerify(() => !win.inputBlocked)
            tryVerify(() => win.activeFocusItem?.selectedText === "x")
            wait(2 * Theme.normal)
            compare(renames.count, 1)
            keyClick(Qt.Key_Escape)
            compare(win.current.renamingPath, "")
        }

        function test_next_question_data() {
            return [{ tag: "keyboard", accessible: false }, { tag: "assistive", accessible: true }]
        }

        function test_next_question(data) {
            firstConflict()
            verify(prompt.current && prompt.text.includes("first.txt"))
            blocked()
            if (data.accessible)
                verify(Ops.press(findChild(prompt, "button:replace")))
            else
                keyPress(Qt.Key_Return)
            tryCompare(answers, "count", 1)
            compare(answers.signalArguments[0][0], "replace")
            verify(prompt.visible && !prompt.closing && prompt.text.includes("second.txt"))
            Ops.repeatEnter(win)
            keyRelease(Qt.Key_Return)
            compare(answers.count, 1)
            blocked()
            Ops.shortcut(win, Qt.Key_Escape, Qt.NoModifier)
            compare(answers.count, 2)
            compare(answers.signalArguments[1][0], "cancel")
            verify(prompt.closing)
            blocked()
            tryCompare(prompt, "visible", false, 3000)
            verify(!win.inputBlocked)
            tryVerify(() => win.current.viewFocused)
            Ops.shortcut(win, Qt.Key_Tab, Qt.ControlModifier)
            compare(win.currentIndex, 0)
            Ops.shortcut(win, Qt.Key_W, Qt.ControlModifier)
            compare(win.tabs.length, 1)
        }
    }
}
