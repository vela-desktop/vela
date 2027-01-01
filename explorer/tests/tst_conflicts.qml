// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls

// Exercise the real window's shortcuts and the synchronous second question
// from FileOps.resolveConflict. The test service never copies a file.
Item {
    width: 800
    height: 600

    FileActionTestCase {
        name: "FilesConflicts"
        property var prompt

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

        function test_literal_file_name() {
            const name = "<b>report.txt"
            Ops.conflict(1, name, TestFolder)
            const body = findChild(findChild(win, "fileConflict"), "text")
            verify(body.text.includes(name))
            compare(body.textFormat, Text.PlainText)
            keyClick(Qt.Key_Escape)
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
            tryVerify(() => !page.model.loading && page.model.selectionCount === 1)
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
            asked.clear()
            entry.action()
            if (row.kind === "rename") {
                compare(page.renamingPath, row.changed ? "" : path)
                page.cancelRename()
            } else {
                compare(asked.count, row.changed ? 0 : 1)
                entry.action()
                compare(asked.count, row.changed ? 0 : 1)
            }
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
