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
            tryVerify(() => {
                const item = viewport.itemAtIndex(60)
                return item && item.y >= viewport.contentY
                    && item.y + item.height <= viewport.contentY + viewport.height
            })
            compare(viewport.currentItem, viewport.itemAtIndex(60))
            verify(Ops.insertBeforeRename())
            page.model.reload()
            tryVerify(() => !page.model.loading && page.model.count === 71)
            compare(page.model.indexOf(path), 61)
            compare(page.model.selectedPaths(), [path])
            tryCompare(viewport, "currentIndex", 61)
            tryVerify(() => viewport.currentItem?.index === 61)
            compare(viewport.currentItem.path, path)
            tryVerify(() => !!viewport.itemAtIndex(61))
            compare(viewport.currentItem, viewport.itemAtIndex(61))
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

        function test_reveal_during_refresh() {
            const page = win.current
            const first = TestFolder + "/file-001.txt"
            const target = TestFolder + "/file-299.txt"
            page.navigate(TestFolder, first)
            tryVerify(() => !page.model.loading && page.model.selectionCount === 1)
            compare(page.model.selectedPaths(), [first])
            asked.clear()

            // Open File Location can stay in the same folder. Until the
            // refresh finishes, shortcuts must not act on the old link.
            page.model.reload()
            page.navigate(TestFolder, target)
            verify(page.model.loading)
            page.deleteSelection(false)
            compare(asked.count, 0)
            page.renameSelection()
            compare(page.renamingPath, "")
            compare(page.model.currentIndex, -1)
            tryVerify(() => !page.model.loading)
            compare(page.model.selectedPaths(), [target])

            page.navigate(TestFolder, TestFolder + "/missing.txt")
            compare(page.model.selectedPaths(), [])
            compare(page.model.currentIndex, -1)
            page.deleteSelection(false)
            compare(asked.count, 0)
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
