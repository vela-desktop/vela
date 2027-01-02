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
    // A held mouse area next to the files, like a navigation pane entry.
    MouseArea { id: outside; x: 620; width: 75; height: 400 }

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

    SignalSpy { id: flicks; signalName: "flickStarted" }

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
            fakeTab.actions = []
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
            compare(fakeTab.actions, [["open", 0]])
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
            flickable.positionViewAtBeginning()
            flickable.forceLayout()
            const firstIndex = new Map() // delegate -> the file it was made for
            let reusedSelected = false
            let reusedUnselected = false
            // Include jumps past both caches. Qt 6.7 and 6.8 can discard
            // grid cells on a small scroll and reuse them only on a jump.
            for (const distance of [1, 1, 1, 1, 1, 1, 4, -8]) {
                tryVerify(() => shown(view, flickable, name).every(d => Colors.same(d.fill.color, expected(d.item))), 5000,
                          "settled before scrolling")
                for (const d of shown(view, flickable, name))
                    if (!firstIndex.has(d.item)) firstIndex.set(d.item, d.item.index)
                flickable.contentY += distance * step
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
            tryVerify(() => shown(view, flickable, name).every(d => d.fill.animated))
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
        function test_touch_chooser_data() { return test_touch_items_data() }
        function test_touch_chooser(row) {
            const view = row.view
            view.chooser = true
            try {
                const f = startTouch(view)
                f.press(0, view, 100, row.y).commit()
                wait(600)
                f.release(0, view, 100, row.y).commit()
                wait(32)
                mouseClick(view, 100, row.y, Qt.RightButton)
                mouseClick(view, 100, row.y, Qt.MiddleButton)
                if (view === icons) {
                    f.press(0, view, 280, 180).commit()
                    wait(600)
                    f.release(0, view, 280, 180).commit()
                }
                compare(fakeTab.actions, [], "no Files commands in a chooser")
                for (let i = 0; i < 2; ++i) {
                    wait(40)
                    f.press(0, view, 100, row.y).commit()
                    f.release(0, view, 100, row.y).commit()
                }
                const tap = [["press", 0, Qt.LeftButton], ["release", 0, Qt.LeftButton]]
                compare(fakeTab.actions, tap.concat(tap, [["open", 0]]))
            } finally {
                view.chooser = false
            }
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
            flicks.target = list
            flicks.clear()
            const start = 320, finish = 100
            const end = list.contentY + start - finish
            f.press(0, view, 100, start).commit()
            // Qt estimates release speed from the last samples. Give the
            // final stroke enough distance even when Memcheck takes much
            // longer than 16 ms to deliver a move.
            for (const y of [300, 280, finish]) {
                wait(16)
                f.move(0, view, 100, y).commit()
            }
            // Qt can deliver the last move with the release. Only inertia
            // can carry the list past the full distance of the drag.
            f.release(0, view, 100, finish).commit()
            verify(list.contentY > 150)
            compare(flicks.count, 1)
            tryVerify(() => list.contentY > end + 10, 500, "continue after release")
            compare(fakeTab.actions, [], "a swipe must not select or open a file")
            list.cancelFlick()
            view.visible = false
        }
        function test_touch_stops_flick_data() { return test_touch_items_data() }
        function test_touch_stops_flick(row) {
            const view = row.view
            const list = flickable(view)
            const f = startTouch(view)
            // Start at a known speed so the list is moving at the press.
            list.flick(0, -1200)
            verify(list.flicking)
            f.press(0, view, 100, 200).commit()
            f.release(0, view, 100, 200).commit()
            verify(!list.flicking)
            const stopped = list.contentY
            wait(70)
            compare(list.contentY, stopped)
            compare(fakeTab.actions, [], "stopping a flick must not select or open a file")
            view.visible = false
        }
        function test_continue_with_second_finger_data() {
            const rows = []
            for (const r of test_touch_items_data()) {
                rows.push(r)
                rows.push({tag: r.tag + "-outside", view: r.view, y: r.y, outside: true})
                rows.push({tag: r.tag + "-together", view: r.view, y: r.y, together: true})
                rows.push({tag: r.tag + "-from-bar", view: r.view, fromBar: true})
                rows.push({tag: r.tag + "-to-bar", view: r.view, y: r.y, bar: true})
            }
            return rows
        }
        function test_continue_with_second_finger(row) {
            const view = row.view
            const list = flickable(view)
            const f = startTouch(view)
            const start = row.outside ? outside : view
            const startX = row.outside ? 5 : row.fromBar ? view.width - 5 : 100
            const startY = row.fromBar ? list.y + 12 : row.y
            const x = row.bar ? view.width - 5 : 180
            if (row.together) {
                // The previous gesture ended on the bar. Both contacts
                // of this one begin in the folder in the same frame.
                const barX = view.width - 5, barY = list.y + 12
                f.press(0, view, barX, barY).commit()
                f.release(0, view, barX, barY).commit()
                f.press(0, start, startX, startY).press(1, view, x, 320).commit()
            } else {
                f.press(0, start, startX, startY).commit()
                f.stationary(0).press(1, view, x, 320).commit()
            }
            if (!row.outside)
                f.release(0, start, startX, startY).stationary(1).commit()
            for (let y = 300; y >= 100; y -= 20) {
                wait(16)
                if (row.outside)
                    f.stationary(0)
                f.move(1, view, x, y).commit()
            }
            if (row.outside)
                f.release(0, start, startX, startY)
            f.release(1, view, x, 100).commit()
            if (row.bar)
                compare(list.contentY, 0)
            else
                verify(list.contentY > 150)
            view.visible = false
        }
        function test_drag_with_two_fingers_data() { return test_touch_items_data() }
        function test_drag_with_two_fingers(row) {
            const view = row.view
            const list = flickable(view)
            const f = startTouch(view)
            f.press(0, view, 100, 160).press(1, view, 180, 320).commit()
            for (let d = 20; d <= 100; d += 20) {
                f.move(0, view, 100, 160 - d).move(1, view, 180, 320 - d).commit()
                wait(18)
            }
            compare(list.contentY, 100)
            f.release(0, view, 100, 60).release(1, view, 180, 220).commit()
            compare(list.contentY, 100)
            view.visible = false
        }
        function test_add_finger_while_scrolling_data() { return test_touch_items_data() }
        function test_add_finger_while_scrolling(row) {
            const view = row.view
            const list = flickable(view)
            const f = startTouch(view)
            f.press(0, view, 100, 240).commit()
            for (let d = 20; d <= 100; d += 20)
                f.move(0, view, 100, 240 - d).commit()
            tryCompare(list, "contentY", 100)
            f.stationary(0).press(1, view, 180, 380).commit()
            for (let d = 20; d <= 100; d += 20) {
                f.move(0, view, 100, 140 - d).move(1, view, 180, 380 - d).commit()
                tryCompare(list, "contentY", 100 + d)
            }
            f.release(0, view, 100, 40).release(1, view, 180, 280).commit()
            view.visible = false
            compare(list.contentY, 200)
            compare(fakeTab.actions, [])
        }
        function test_lift_finger_while_scrolling_data() {
            const rows = []
            for (const r of test_touch_items_data()) {
                rows.push({tag: r.tag + "-first", view: r.view, lift: 0})
                rows.push({tag: r.tag + "-second", view: r.view, lift: 1})
            }
            return rows
        }
        function test_lift_finger_while_scrolling(row) {
            const view = row.view
            const list = flickable(view)
            const f = startTouch(view)
            f.press(0, view, 100, 240).commit()
            f.stationary(0).press(1, view, 180, 320).commit()
            for (let d = 20; d <= 60; d += 20)
                f.move(0, view, 100, 240 - d).move(1, view, 180, 320 - d).commit()
            const keep = 1 - row.lift
            const x = [100, 180], y = [180, 260]
            f.release(row.lift, view, x[row.lift], y[row.lift]).stationary(keep).commit()
            const afterLift = list.contentY
            for (let d = 20; d <= 100; d += 20)
                f.move(keep, view, x[keep], y[keep] - d).commit()
            f.release(keep, view, x[keep], y[keep] - 100).commit()
            view.visible = false
            compare(afterLift, 60)
            compare(list.contentY, 160)
            compare(fakeTab.actions, [])
        }
        function test_scroll_with_a_finger_resting_on_a_file_data() { return test_touch_items_data() }
        function test_scroll_with_a_finger_resting_on_a_file(row) {
            const view = row.view
            const list = flickable(view)
            const f = startTouch(view)
            f.press(0, view, 100, row.y).commit()
            f.stationary(0).press(1, view, 180, 320).commit()
            for (let d = 20; d <= 100; d += 20)
                f.stationary(0).move(1, view, 180, 320 - d).commit()
            f.stationary(0).release(1, view, 180, 220).commit()
            f.release(0, view, 100, row.y).commit()
            view.visible = false
            compare(list.contentY, 50)
            compare(fakeTab.actions, [])
        }
        function test_returning_finger_does_not_select_data() { return test_touch_items_data() }
        function test_returning_finger_does_not_select(row) {
            const view = row.view
            const list = flickable(view)
            const f = startTouch(view)
            f.press(0, view, 100, 240).commit()
            f.move(0, view, 100, 176).commit()
            f.stationary(0).press(1, view, 180, 320).commit()
            f.release(0, view, 100, 176).stationary(1).commit()
            f.move(1, view, 180, 256).commit()
            tryCompare(list, "contentY", 128)
            f.press(0, view, 100, row.y).stationary(1).commit()
            f.stationary(0).move(1, view, 180, 246).commit()
            f.release(0, view, 100, row.y).stationary(1).commit()
            f.release(1, view, 180, 246).commit()
            view.visible = false
            compare(list.contentY, 133)
            compare(fakeTab.actions, [])
        }
        function test_bar_contact_stays_on_the_bar_data() { return test_touch_items_data() }
        function test_bar_contact_stays_on_the_bar(row) {
            const view = row.view
            const list = flickable(view)
            const f = startTouch(view)
            const x = view.width - 5, y = list.y + 12
            f.press(0, view, x, y).commit()
            f.stationary(0).press(1, view, 180, 320).commit()
            f.move(0, view, x - 24, y).stationary(1).commit()
            for (let d = 20; d <= 100; d += 20)
                f.stationary(0).move(1, view, 180, 320 - d).commit()
            // Only the finger on the list scrolls. Its release can start
            // a flick, so measure the drag while that finger is down.
            tryCompare(list, "contentY", 100)
            f.stationary(0).release(1, view, 180, 220).commit()
            f.release(0, view, x - 24, y).commit()
            list.cancelFlick()
            view.visible = false
        }
        function test_touch_scroll_bars_data() {
            return [{ tag: "icons", item: icons }, { tag: "details", item: details },
                    { tag: "sideways", item: details, horizontal: true }]
        }
        function test_touch_scroll_bars(row) {
            const view = row.item
            view.visible = true
            const list = flickable(view)
            list.cancelFlick()
            list.contentY = 0
            details.horizontalOffset = 0
            const nameWidth = details.nameWidth
            if (row.horizontal)
                details.setColumnWidth(0, 500)
            const bar = row.horizontal ? findChild(view, "horizontalScrollBar") : view
            verify(bar.visible)
            waitForRendering(view)
            const x = row.horizontal ? 50 : view.width - 5
            const y = row.horizontal ? bar.height / 2 : list.y + 12
            const f = touchEvent(bar)
            f.press(0, bar, x, y).commit()
            for (let d = 5; d <= 100; d += 5) {
                f.move(0, bar, x + (row.horizontal ? d : 0), y + (row.horizontal ? 0 : d)).commit()
                wait(15)
            }
            f.release(0, bar, x + (row.horizontal ? 100 : 0), y + (row.horizontal ? 0 : 100)).commit()
            // The thumb follows the finger. A drag on the list would scroll
            // the other way and leave it at the very beginning.
            if (row.horizontal) {
                verify(details.horizontalOffset > 50, "offset = " + details.horizontalOffset)
                details.setColumnWidth(0, nameWidth)
                details.horizontalOffset = 0
            } else {
                verify(list.contentY > 1000, "contentY = " + list.contentY)
            }
            verify(!list.flicking)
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
