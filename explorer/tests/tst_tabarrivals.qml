// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest

Item {
    width: 900
    height: 600

    SignalSpy { id: resets; signalName: "modelReset" }
    SignalSpy { id: appeared; signalName: "pathAppeared" }
    SignalSpy { id: refreshed; signalName: "loadingChanged" }
    SignalSpy { id: otherRefresh; signalName: "loadingChanged" }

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
            if (data.tag === "switch") {
                otherRefresh.target = a.model
                otherRefresh.clear()
            }
            appeared.target = c.model
            appeared.clear()
            refreshed.target = c.model
            refreshed.clear()
            Ops.arrive(result, data.tag === "rename", request)
            if (data.tag === "conflict")
                tryVerify(() => !win.inputBlocked)
            const selected = ["active", "rename", "replace", "reorder", "earlier", "conflict"].includes(data.tag)
            compare(a.model.selectedPaths(), [first])
            // Closing a conflict during a refresh requires a second listing.
            // Wait for the model to confirm the arrival before reading the row.
            if (selected) {
                tryCompare(appeared, "count", 1)
                compare(appeared.signalArguments[0][0], c.model.indexOf(result))
                compare(appeared.signalArguments[0][1], data.tag === "rename")
            } else {
                tryVerify(() => refreshed.count >= 2 && !c.model.loading)
                compare(appeared.count, 0)
            }
            compare(c.model.selectedPaths(), [selected ? result : second])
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
                tryVerify(() => otherRefresh.count >= 2 && !a.model.loading)
                otherRefresh.target = null
                compare(a.renamingPath, first)
                a.cancelRename()
            }
            // Replaying the same notification cannot steal the selection.
            c.model.select(c.model.indexOf(second))
            appeared.clear()
            refreshed.clear()
            Ops.arrive(result, false, request)
            tryVerify(() => refreshed.count >= 2 && !c.model.loading)
            compare(appeared.count, 0)
            compare(c.model.selectedPaths(), [second])
            appeared.target = null
            refreshed.target = null
        }

        function test_arrival_after_merge_data() {
            return ["details", "large", "medium", "small"].map(tag => ({ tag }))
        }

        function test_arrival_after_merge(row) {
            const directory = Ops.renameBatch(false)
            verify(directory)
            const page = c
            win.setViewMode(directory, row.tag)
            page.navigate(directory)
            tryVerify(() => !page.model.loading && page.model.count === 70)
            const viewport = findChild(page, "folderContent").item.viewport
            waitForPolish(viewport)
            viewport.positionViewAtBeginning()
            page.model.select(0)
            const request = page.model.expectArrival()
            const path = directory + "/f139.txt"
            verify(request)
            resets.target = page.model
            resets.clear()
            compare(Ops.renameBatch(true), directory)
            Ops.arrive(path, false, request)
            page.model.reload()
            tryVerify(() => !page.model.loading && page.model.count === 140)
            compare(resets.count, 1)
            resets.target = null
            wait(0)
            waitForPolish(viewport)
            compare(page.model.selectedPaths(), [path])
            const current = viewport.itemAtIndex(page.model.indexOf(path))
            verify(current && current.y >= viewport.contentY
                && current.y + current.height <= viewport.contentY + viewport.height)
        }

        function test_arrival_replaced_after_notification() {
            const result = TestFolder + "/file-007.txt"
            tryVerify(() => c.model.count === 300)
            const selected = TestFolder + "/file-001.txt"
            c.model.select(c.model.indexOf(selected))
            c.createFolder()
            compare(asked.count, 1)
            const request = asked.signalArguments[0][1][1]
            const oldKey = c.model.listedKey(result)
            verify(oldKey)
            Ops.arrive(result, true, request)
            verify(Ops.replaceFixture())
            tryVerify(() => !c.model.loading && !!c.model.listedKey(result) && c.model.listedKey(result) !== oldKey)
            compare(c.renamingPath, "")
            compare(c.model.selectedPaths(), [selected])
        }
    }
}
