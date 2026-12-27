// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls

Item {
    width: 800
    height: 600

    SignalSpy { id: resets; signalName: "modelReset" }

    FileActionTestCase {
        name: "FilesRename"

        function test_replaced_while_renaming_data() {
            return ["menu", "editor", "retry"].map(tag => ({ tag }))
        }

        function test_replaced_while_renaming(row) {
            const path = TestFolder + "/file-007.txt"
            const page = win.current
            page.navigate(TestFolder, path)
            tryVerify(() => !page.model.loading && page.model.selectionCount === 1)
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
            asked.clear()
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
            compare(asked.count, 0)
        }

        function editorOnRow(page, editor, path) {
            const view = findChild(page, "folderContent").item
            const row = view.viewport.itemAtIndex(page.model.indexOf(path))
            if (!row || row.path !== path || !editor || !editor.visible || editor.width <= 0)
                return false
            const x = editor.width / 2
            const y = editor.height / 2
            return row.contains(editor.mapToItem(row, x, y))
                && view.viewport.contains(editor.mapToItem(view.viewport, x, y))
        }

        function test_rename_during_merge_data() {
            return ["details", "large", "medium", "small"].map(tag => ({ tag }))
        }

        function test_rename_during_merge(row) {
            const directory = Ops.renameBatch(false)
            verify(directory)
            const path = directory + "/f120.txt"
            const page = win.current
            win.setViewMode(directory, row.tag)
            page.navigate(directory, path)
            tryVerify(() => !page.model.loading && page.model.count === 70)
            compare(page.model.selectedPaths(), [path])
            tryVerify(() => page.viewFocused)
            asked.clear()
            keyClick(Qt.Key_F2)
            tryVerify(() => win.activeFocusItem?.selectedText === "f120")
            const editor = win.activeFocusItem
            tryVerify(() => editorOnRow(page, editor, path))
            keyClick(Qt.Key_X)
            keyClick(Qt.Key_Y)
            keyClick(Qt.Key_Left, Qt.ShiftModifier)
            compare(editor.selectedText, "y")
            const cursor = editor.cursorPosition

            resets.target = page.model
            resets.clear()
            compare(Ops.renameBatch(true), directory)
            page.model.reload()
            tryVerify(() => !page.model.loading && page.model.count === 140)
            compare(resets.count, 1)
            resets.target = null
            waitForRendering(page)
            compare(asked.count, 0)
            compare(page.renamingPath, path)
            compare(win.activeFocusItem, editor)
            compare(editor.text, "xy.txt")
            compare(editor.selectedText, "y")
            compare(editor.cursorPosition, cursor)
            verify(editor.canUndo)
            tryVerify(() => editorOnRow(page, editor, path))
            keyClick(Qt.Key_Return)
            tryCompare(asked, "count", 1)
            compare(asked.signalArguments[0][1].slice(0, 2), [path, "xy.txt"])
            verify(win.inputBlocked)
            keyClick(Qt.Key_Return)
            tryVerify(() => !win.inputBlocked && win.activeFocusItem?.selectedText === "xy.txt")
            tryVerify(() => editorOnRow(page, win.activeFocusItem, path))
            keyClick(Qt.Key_Escape)
            compare(page.renamingPath, "")
            compare(asked.count, 1)
        }

        function test_rename_keeps_target() {
            const path = TestFolder + "/file-001.txt"
            const other = TestFolder + "/file-002.txt"
            const page = win.current
            page.navigate(TestFolder, path)
            tryVerify(() => !page.model.loading && page.model.selectionCount === 1)
            const delayed = page.itemEntries([other])[0].iconRow.find(e => e.key === "file.rename")
            verify(delayed.enabled)
            asked.clear()
            keyClick(Qt.Key_F2)
            tryVerify(() => win.activeFocusItem?.selectedText === "file-001")
            keyClick(Qt.Key_X)
            delayed.action()
            keyClick(Qt.Key_Return)
            tryCompare(asked, "count", 1)
            compare(asked.signalArguments[0][1].slice(0, 2), [path, "x.txt"])
            verify(win.inputBlocked)
            delayed.action()
            compare(page.renamingPath, "")
            keyClick(Qt.Key_Return)
            tryVerify(() => !win.inputBlocked && win.activeFocusItem?.selectedText === "x.txt")
            compare(page.renamingPath, path)
            keyClick(Qt.Key_Escape)
        }

        function test_rename_scrolled_column() {
            const path = TestFolder + "/file-001.txt"
            const page = win.current
            page.navigate(TestFolder, path)
            tryVerify(() => !page.model.loading && page.model.selectionCount === 1)
            const view = findChild(page, "folderContent").item
            const width = view.dateWidth
            try {
                view.setColumnWidth(1, view.width)
                view.scrollHorizontalBy(view.maxHorizontalOffset)
                verify(view.horizontalOffset > view.nameWidth)
                asked.clear()
                keyClick(Qt.Key_F2)
                tryVerify(() => win.activeFocusItem?.selectedText === "file-001")
                const editor = win.activeFocusItem
                tryVerify(() => editorOnRow(page, editor, path))
                mouseClick(editor)
                compare(asked.count, 0)
                compare(win.activeFocusItem, editor)
                keyClick(Qt.Key_A, Qt.ControlModifier)
                keyClick(Qt.Key_X)
                const sibling = view.viewport.itemAtIndex(page.model.indexOf(path) + 1)
                verify(sibling)
                mouseClick(sibling, 60, sibling.height / 2)
                tryCompare(asked, "count", 1)
                compare(asked.signalArguments[0][1].slice(0, 2), [path, "x"])
                verify(win.inputBlocked)
                view.scrollHorizontalBy(view.maxHorizontalOffset)
                keyClick(Qt.Key_Return)
                tryVerify(() => !win.inputBlocked && win.activeFocusItem?.selectedText === "x")
                tryVerify(() => editorOnRow(page, win.activeFocusItem, path))
                keyClick(Qt.Key_Escape)
                compare(asked.count, 1)
            } finally {
                view.setColumnWidth(1, width)
            }
        }

        function test_rename_error_keeps_focus() {
            win.current.navigate(TestFolder, TestFolder + "/file-001.txt")
            tryVerify(() => !win.current.model.loading && win.current.model.selectionCount === 1)
            asked.clear()
            keyClick(Qt.Key_F2)
            tryCompare(win.current, "renamingPath", TestFolder + "/file-001.txt")
            tryVerify(() => win.activeFocusItem && win.activeFocusItem.selectAll !== undefined)
            keyClick(Qt.Key_A, Qt.ControlModifier)
            keyClick(Qt.Key_X)
            keyClick(Qt.Key_Return)
            tryCompare(asked, "count", 1)
            verify(win.inputBlocked)
            keyClick(Qt.Key_Return)
            if (win.inputBlocked)
                compare(win.current.renamingPath, "")
            tryVerify(() => !win.inputBlocked)
            tryVerify(() => win.activeFocusItem?.selectedText === "x")
            wait(2 * Theme.normal)
            compare(asked.count, 1)
            keyClick(Qt.Key_Escape)
            compare(win.current.renamingPath, "")
        }
    }
}
