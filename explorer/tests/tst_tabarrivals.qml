// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest

Item {
    width: 900
    height: 600

    TabTestCase {
        name: "FilesTabArrivals"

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
    }
}
