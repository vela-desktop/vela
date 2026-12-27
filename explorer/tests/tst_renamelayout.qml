// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest

Item {
    width: 800
    height: 600

    SignalSpy { id: resets; signalName: "modelReset" }

    FileActionTestCase {
        name: "FilesRenameLayout"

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
            // A late row before the selected file moves its delegate. The
            // current item and the visible row must still be the same file.
            const viewport = findChild(page, "folderContent").item.viewport
            tryVerify(() => viewport.currentItem?.path === path)
            verify(Ops.insertBeforeRename())
            page.model.reload()
            tryVerify(() => !page.model.loading && page.model.count === 71)
            compare(page.model.indexOf(path), 61)
            compare(page.model.selectedPaths(), [path])
            tryVerify(() => viewport.currentIndex === 61 && viewport.currentItem?.index === 61
                && viewport.currentItem.path === path && viewport.currentItem === viewport.itemAtIndex(61))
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
            tryVerify(() => !page.model.loading && page.model.count === 141)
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
    }
}
