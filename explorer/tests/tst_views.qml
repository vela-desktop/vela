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
        property int activated: -1
        function activate(row) { activated = row }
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

        function test_accessible_rows_data() {
            return [{tag: "Details", view: details}, {tag: "Icons", view: icons}]
        }
        function test_accessible_rows(data) {
            const view = data.view
            view.visible = true
            fakeTab.viewFocused = true
            fakeTab.activated = -1
            folder.select(0)
            const list = flickable(view)
            view.ensureVisible(0)
            tryVerify(() => !!list.itemAtIndex(0))
            const item = list.itemAtIndex(0)
            compare(item.Accessible.role, Accessible.ListItem)
            compare(item.Accessible.name, item.name)
            verify(item.Accessible.description.includes(item.modifiedText))
            verify(item.Accessible.description.includes(item.type))
            verify(item.Accessible.selectable && item.Accessible.selected)
            verify(item.Accessible.focusable && item.Accessible.focused)
            item.Accessible.pressAction()
            compare(fakeTab.activated, 0)
            folder.select(1)
            verify(!item.Accessible.selected && !item.Accessible.focused)
            fakeTab.viewFocused = false
            folder.clearSelection()
            view.visible = false
        }
        function test_keyboard_sort() {
            details.visible = true
            const button = findChild(details, "fileColumn:3")
            verify(button && button.activeFocusOnTab)
            compare(button.Accessible.role, Accessible.Button)
            button.forceActiveFocus(Qt.TabFocusReason)
            keyClick(Qt.Key_Return)
            compare(folder.sortColumn, 3)
            verify(!folder.sortDescending)
            keyClick(Qt.Key_Space)
            verify(folder.sortDescending)
            verify(button.Accessible.description.length > 0)
            folder.sortBy(0, false)
            details.horizontalOffset = 0
            details.visible = false
        }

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

        function test_selection_band_data() {
            return [ { tag: "Details", item: details }, { tag: "Icons", item: icons } ]
        }

        function test_selection_band_insert_data() {
            return test_selection_band_data().concat([{ tag: "two columns", item: icons, wide: true }])
        }

        function test_selection_band_insert(data) {
            const view = data.item
            const items = flickable(view)
            const width = view.width
            if (data.wide) view.width = 600
            view.visible = true
            try {
                folder.sortBy(0, false)
                folder.path = Ops.renameBatch(false)
                tryVerify(() => !folder.loading && folder.count === 70)
                waitForPolish(items)
                items.positionViewAtEnd()
                items.forceLayout()
                verify(Ops.insertBeforeRename())
                folder.reload()
                tryVerify(() => !folder.loading && folder.count === 71)
                waitForPolish(items)
                items.forceLayout()
                items.contentY = items.originY + items.contentHeight - items.height + items.bottomMargin
                items.forceLayout()
                // An insert before the viewport can move its origin. Match
                // the row under the pointer, not a row counted from y = 0.
                const x = 40
                const y = items.height - 16
                const dest = y - 50
                const row = items.indexAt(x + items.contentX, dest + items.contentY)
                compare(items.indexAt(x + items.contentX, y + items.contentY), -1)
                verify(row >= 0)
                mousePress(items, x, y, Qt.LeftButton)
                mouseMove(items, 88, dest, 20, Qt.LeftButton)
                mouseRelease(items, 88, dest, Qt.LeftButton)
                const expected = []
                const columns = view === icons ? view.columns : 1
                compare(columns, data.wide ? 2 : 1)
                for (let i = row; i < folder.count; i += columns) expected.push(i)
                compare(folder.selectedRows(), expected)
                dragToEnds(view, items)

                // A reset in the same folder keeps the scroll position
                // relative to the beginning, even if the origin moves back.
                items.contentY = items.originY + 320
                items.forceLayout()
                const offset = items.contentY - items.originY
                verify(offset > 0)
                folder.sortBy(0, true)
                folder.sortBy(0, false)
                wait(0)
                tryVerify(() => Math.abs(items.contentY - items.originY - offset) <= 1)
            } finally {
                waitForRendering(view)
                // A new folder cancels the previous folder's queued restore.
                folder.sortBy(0, true)
                folder.path = TestFolder
                folder.sortBy(0, false)
                tryVerify(() => !folder.loading && folder.count === 300)
                tryVerify(() => items.atYBeginning)
                view.visible = false
                view.width = width
            }
        }

        function dragToEnds(view, items) {
            const bar = view.children.find(child => child.flickable === items && child.scrollBy)
            verify(bar && bar.visible)
            items.positionViewAtBeginning()
            items.forceLayout()
            const x = bar.width / 2
            mousePress(bar, x, 8)
            mouseMove(bar, x, bar.height - 1, 20, Qt.LeftButton)
            mouseRelease(bar, x, bar.height - 1)
            tryVerify(() => items.atYEnd)
            mousePress(bar, x, bar.height - 8)
            mouseMove(bar, x, 1, 20, Qt.LeftButton)
            mouseRelease(bar, x, 1)
            tryVerify(() => items.atYBeginning)
        }

        function test_scrollbar_ends_data() { return test_selection_band_data() }

        function test_scrollbar_ends(data) {
            const view = data.item
            const items = flickable(view)
            view.visible = true
            try {
                waitForPolish(items)
                // The minimum thumb height exceeds a page's fraction of this folder.
                dragToEnds(view, items)
            } finally {
                items.positionViewAtBeginning()
                view.visible = false
            }
        }

        function test_selection_band(data) {
            const view = data.item
            const items = flickable(view)
            view.visible = true
            try {
                for (const reorder of [false, true]) {
                    folder.sortBy(0, false)
                    folder.select(0)
                    const first = folder.pathAt(0)
                    wait(0)
                    items.positionViewAtEnd()
                    items.forceLayout()
                    waitForPolish(items)
                    items.contentY = items.originY + items.contentHeight - items.height + items.bottomMargin
                    items.forceLayout()
                    const y = items.height - 16
                    compare(items.indexAt(40, y + items.contentY), -1)
                    mousePress(items, 40, y, Qt.LeftButton, Qt.ControlModifier)
                    if (reorder) {
                        folder.sortBy(0, true)
                        wait(0)
                        items.forceLayout()
                    }
                    mouseMove(items, 88, y - 50, 20, Qt.LeftButton)
                    mouseRelease(items, 88, y - 50, Qt.LeftButton, Qt.ControlModifier)
                    if (reorder) {
                        compare(folder.selectedPaths(), [first])
                    } else {
                        verify(folder.isSelected(0))
                        verify(folder.isSelected(folder.count - 1))
                    }
                }
            } finally {
                folder.sortBy(0, false)
                items.positionViewAtBeginning()
                view.visible = false
            }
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
