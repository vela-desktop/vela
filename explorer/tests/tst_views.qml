// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls
import Vela.Files.Backend
import "../qml"
import "../../common/tests/colors.js" as Colors

// Every other file selected; a scroll by an odd number of rows hands each
// recycled delegate a file in the other state. Its color must be the new
// state's at once: a fade from the old one would be caught halfway
// (docs/visual-coherence.md §6.8).
Item {
    id: root
    width: 700
    height: 500

    FolderModel { id: folder; path: TestFolder }

    QtObject {
        id: fakeTab
        property var model: folder
        property bool viewFocused: false
        property string renamingPath: ""
        property bool isTrash: false
        property bool writable: false
        property bool isFolder: true
        property string location: TestFolder
        property int zoomed: 0
        property var actions: []
        function pressItem(row, button, modifiers) { actions.push(["press", row, button]) }
        function releaseItem(row, button, modifiers) { actions.push(["release", row, button]) }
        function itemMenu(row, x, y) { actions.push(["menu", row]) }
        function backgroundMenu(x, y) { actions.push(["background"]) }
        function activate(row) { actions.push(["open", row]) }
        function zoom(steps) { zoomed += steps }
        function focusView() {}
        function dragUrls(row) { return [] }
    }

    DetailsView { id: details; width: 600; height: 400; tab: fakeTab; visible: false }
    IconView { id: icons; width: 300; height: 400; tab: fakeTab; mode: "small"; visible: false } // one column
    Loader {
        id: sidePane
        active: false
        visible: active
        width: 240
        height: 400
        sourceComponent: PreviewPane { tab: fakeTab; mode: "preview" }
    }

    TestCase {
        name: "FilesViews"
        when: windowShown

        function initTestCase() {
            tryCompare(folder, "count", 300, 5000)
            // Away from every row: no hover.
            mouseMove(root, 690, 490)
        }

        function cleanupTestCase() {
            // Release active and pooled delegates while the test window and
            // its QML engine can still process deferred deletions.
            for (const view of [details, icons]) {
                const items = flickable(view)
                items.reuseItems = false
                items.model = null
            }
            wait(0)
        }

        // The delegates on screen, with their Fill.
        function shown(view, flickable, name) {
            const out = []
            const top = flickable.contentY, bottom = top + flickable.height
            for (const item of flickable.contentItem.children) {
                if (item.selected === undefined || item.y + item.height <= top || item.y >= bottom) continue
                const fill = findChild(item, name)
                if (fill) out.push({ item: item, fill: fill })
            }
            return out
        }

        function expected(item) {
            return item.selected ? Theme.selection : Theme.subtleRest
        }

        function scrollAndCheck(view, flickable, name, step, perScreen) {
            const even = []
            for (let i = 0; i < folder.count; i += 2) even.push(i)
            folder.selectRows(even, false)
            view.visible = true
            const firstIndex = new Map() // delegate -> the file it was made for
            let reusedSelected = false
            let reusedUnselected = false
            for (let pass = 0; pass < 6; ++pass) {
                tryVerify(() => shown(view, flickable, name).every(d => Colors.same(d.fill.color, expected(d.item))), 5000,
                          "settled before scrolling")
                for (const d of shown(view, flickable, name))
                    if (!firstIndex.has(d.item)) firstIndex.set(d.item, d.item.index)
                flickable.contentY += step
                flickable.forceLayout() // the new rows now, not at the next frame
                const now = shown(view, flickable, name)
                verify(now.length >= perScreen, "a full screen of delegates: " + now.length)
                for (const d of now) {
                    verify(Colors.same(d.fill.color, expected(d.item)),
                           "row " + d.item.index + " (" + (d.item.selected ? "selected" : "not selected") + ") is " + d.fill.color)
                    if (firstIndex.has(d.item) && firstIndex.get(d.item) !== d.item.index) {
                        if (d.item.selected) reusedSelected = true
                        else reusedUnselected = true
                    }
                }
            }
            verify(reusedSelected, "the view recycled a delegate for a selected item")
            verify(reusedUnselected, "the view recycled a delegate for an unselected item")
            view.visible = false
        }

        // The view's ListView or GridView.
        function flickable(view) {
            for (let i = 0; i < view.children.length; ++i)
                if (view.children[i].reuseItems !== undefined) return view.children[i]
            return null
        }

        function test_details_view() {
            scrollAndCheck(details, flickable(details), "rowFill", details.rowHeight * 25, 10)
        }

        function test_icon_view() {
            scrollAndCheck(icons, flickable(icons), "cellFill", icons.cellHeight * 25, 10)
        }

        // Dragging the border between two header columns widens the left one
        // for the whole drag, not only for its first motion (issue #357).
        function test_details_column_resize() {
            details.visible = true
            const start = details.nameWidth
            const border = details.columnX(1) - 2 // inside the handle
            mousePress(details, border, 16)
            for (let dx = 10; dx <= 120; dx += 10) mouseMove(details, border + dx, 16)
            mouseRelease(details, border + 120, 16)
            compare(details.nameWidth, start + 120)
            // And narrower again, down to the minimum, from the half of the
            // handle that lies over the next column (not sorting by it).
            const back = details.columnX(1) + 2
            mousePress(details, back, 16)
            for (let dx = 10; dx <= 600; dx += 10) mouseMove(details, back - dx, 16)
            mouseRelease(details, back - 600, 16)
            compare(details.nameWidth, 60)
            compare(folder.sortColumn, 0)
            details.visible = false
        }

        // Regression: closed side pane must do zero preview I/O while selection changes;
        // once opened it loads asynchronously via Ops.loadPreview().
        function test_closed_preview_pane_does_no_io() {
            Ops.resetPreviewRequests()
            sidePane.active = false
            folder.select(0)
            folder.select(1)
            folder.select(2)
            compare(Ops.previewRequests, 0)

            sidePane.active = true
            tryVerify(() => Ops.previewRequests === 1 && sidePane.item && sidePane.item.info !== null)
            compare(sidePane.item.text, "preview content")

            // The same item chosen again is read again (it may have changed),
            // once; another item too, once for the selection and path change.
            folder.select(2)
            tryCompare(Ops, "previewRequests", 2)
            folder.select(0)
            compare(sidePane.item.info, null)
            tryCompare(Ops, "previewRequests", 3)
            wait(50)
            compare(Ops.previewRequests, 3)
            sidePane.active = false
        }

        function test_details_horizontal_scroll_and_reset_keeps_scroll() {
            details.visible = true
            const list = flickable(details)
            const origName = details.nameWidth
            details.setColumnWidth(0, 500)
            verify(details.maxHorizontalOffset > 0, "wide columns should enable horizontal scroll")
            const hBar = findChild(details, "horizontalScrollBar")
            verify(hBar && hBar.visible)
            const x0 = details.columnX(0)
            details.scrollHorizontalBy(80)
            compare(details.horizontalOffset, 80)
            compare(details.columnX(0), x0 - 80)
            details.scrollHorizontalBy(-200)
            compare(details.horizontalOffset, 0)
            details.setColumnWidth(0, origName)

            // Sorting resets the model within the same folder; contentY must stay steady.
            list.contentY = 400
            folder.sortBy(0, true)
            tryVerify(() => Math.abs(list.contentY - 400) <= 1, 2000, "contentY=" + list.contentY)
            folder.sortBy(0, false)
            tryVerify(() => Math.abs(list.contentY - 400) <= 1, 2000, "contentY=" + list.contentY)
            list.contentY = 0
            details.visible = false
        }

        function cleanup() {
            icons.visible = false
            details.visible = false
        }
        function test_touch_items_data() {
            return [{tag: "icons", view: icons, y: 22}, {tag: "details", view: details, y: 48}]
        }
        function startTouch(view) {
            view.visible = true
            const list = flickable(view)
            list.cancelFlick()
            list.contentY = 0
            list.forceLayout()
            waitForRendering(view)
            fakeTab.actions = []
            return touchEvent(view)
        }
        function test_touch_items(row) {
            const view = row.view
            const f = startTouch(view)
            folder.selectRows([0, 1, 2], false)
            f.press(0, view, 100, row.y).commit()
            wait(600)
            compare(fakeTab.actions, [], "keep the selection until the tap is known")
            f.release(0, view, 100, row.y).commit()
            compare(fakeTab.actions, [["press", 0, Qt.RightButton], ["menu", 0]])
            compare(folder.selectedRows().length, 3)
            fakeTab.actions = []
            for (let i = 0; i < 2; ++i) {
                wait(40)
                f.press(0, view, 100, row.y).commit()
                compare(fakeTab.actions.length, 2 * i, "open on the second release")
                f.release(0, view, 100, row.y).commit()
            }
            const tap = [["press", 0, Qt.LeftButton], ["release", 0, Qt.LeftButton]]
            compare(fakeTab.actions, tap.concat(tap, [["open", 0]]))
            fakeTab.actions = []
            wait(30)
            mouseClick(view, 100, row.y, Qt.RightButton)
            compare(fakeTab.actions, [["press", 0, Qt.RightButton], ["release", 0, Qt.RightButton], ["menu", 0]])
            view.visible = false
        }
        function test_touch_flick_data() { return test_touch_items_data() }
        function test_touch_flick(row) {
            const view = row.view
            const list = flickable(view)
            const f = startTouch(view)
            f.press(0, view, 100, 320).commit()
            for (let y = 300; y >= 100; y -= 20) {
                wait(16)
                f.move(0, view, 100, y).commit()
            }
            f.release(0, view, 100, 100).commit()
            verify(list.contentY > 150)
            const end = list.contentY
            tryVerify(() => list.contentY > end + 10, 500, "continue after release")
            f.press(0, view, 100, 200).commit()
            f.release(0, view, 100, 200).commit()
            const stopped = list.contentY
            wait(70)
            compare(list.contentY, stopped)
            compare(fakeTab.actions, [], "stopping a flick must not select or open a file")
            view.visible = false
        }
        function test_touch_sideways() {
            const f = startTouch(details)
            const width = details.nameWidth
            details.setColumnWidth(0, 500)
            f.press(0, details, 320, 128).commit()
            for (let x = 300; x >= 100; x -= 20)
                f.move(0, details, x, 128).commit()
            f.release(0, details, 100, 128).commit()
            verify(details.horizontalOffset > 150)
            compare(flickable(details).contentY, 0)
            compare(fakeTab.actions, [])
            details.horizontalOffset = 0
            details.setColumnWidth(0, width)
            details.visible = false
        }
        function test_touch_empty() {
            const f = startTouch(icons)
            folder.selectRows([0, 1, 2], false)
            f.press(0, icons, 280, 180).commit()
            f.move(0, icons, 280, 160).commit()
            f.move(0, icons, 280, 80).commit()
            f.release(0, icons, 280, 80).commit()
            verify(flickable(icons).contentY > 50)
            compare(folder.selectedRows().length, 3)
            flickable(icons).cancelFlick()
            wait(40)
            f.press(0, icons, 280, 180).commit()
            wait(600)
            f.release(0, icons, 280, 180).commit()
            compare(fakeTab.actions, [["background"]])
            wait(30)
            f.press(0, icons, 280, 180).commit()
            f.release(0, icons, 280, 180).commit()
            compare(folder.selectedRows().length, 0)
            // The very same gap still starts a mouse selection band.
            flickable(icons).contentY = 0
            wait(40)
            mousePress(icons, 280, 20)
            mouseMove(icons, 80, 80)
            mouseRelease(icons, 80, 80)
            compare(folder.selectedRows().length, 3)
            icons.visible = false
        }

        // Over the files, and over the header: 72 pixels a notch.
        function test_wheel_data() {
            return [
                { tag: "details", view: details, y: 200 },
                { tag: "the header", view: details, y: 16 },
                { tag: "icons", view: icons, y: 200 }
            ]
        }
        function test_wheel(row) {
            const view = row.view
            view.visible = true
            const list = flickable(view)
            list.contentY = 0
            for (let i = 0; i < 10; ++i)
                mouseWheel(view, 50, row.y, 0, -120)
            tryCompare(list, "contentY", 720)
            tryCompare(list, "moving", false)
            fakeTab.zoomed = 0
            mouseWheel(view, 50, row.y, 0, 120, Qt.NoButton, Qt.ControlModifier)
            compare(fakeTab.zoomed, 1)
            mouseWheel(view, 50, row.y, 0, -120, Qt.NoButton, Qt.ControlModifier)
            compare(fakeTab.zoomed, 0)
            compare(list.contentY, 720)
            for (let i = 0; i < 20; ++i)
                mouseWheel(view, 50, row.y, 0, 120)
            tryCompare(list, "contentY", 0)
            tryCompare(list, "moving", false)
            view.visible = false
        }

        function test_wheel_sideways() {
            details.visible = true
            const list = flickable(details)
            const width = details.nameWidth
            list.contentY = 0
            details.setColumnWidth(0, 500)
            mouseWheel(details, 50, 200, 0, -120, Qt.NoButton, Qt.ShiftModifier)
            compare(details.horizontalOffset, 72)
            mouseWheel(details, 50, 200, 120, 0)
            compare(details.horizontalOffset, 0)
            compare(list.contentY, 0)
            details.setColumnWidth(0, width)
            // Nothing beyond the edge: Shift scrolls down as without it.
            compare(details.maxHorizontalOffset, 0)
            mouseWheel(details, 50, 200, 0, -120, Qt.NoButton, Qt.ShiftModifier)
            tryCompare(list, "contentY", 72)
            tryCompare(list, "moving", false)
            list.contentY = 0
            details.visible = false
        }
    }
}
