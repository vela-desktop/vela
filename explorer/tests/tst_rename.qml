// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls

Item {
    width: 800
    height: 600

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
