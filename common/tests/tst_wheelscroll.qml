// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtQuick.Controls.Basic as C
import QtTest
import Vela.Controls

// WheelScroll (docs/visual-coherence.md §6.13): 72 pixels a notch, none lost
// when they come faster than the view moves; at an end the wheel goes to
// what is around the view. What the wheel's device changes is in
// wheelscroller_test.cpp.
Item {
    id: root
    width: 400
    height: 400

    Flickable {
        id: outer
        width: 200
        height: 200
        contentHeight: 4000
        boundsBehavior: Flickable.StopAtBounds
        WheelScroll {}
        C.ScrollBar.vertical: C.ScrollBar { id: bar }
    }
    Flickable {
        id: around
        y: 280
        width: 200
        height: 100
        contentWidth: root.horizontal ? 400 : width
        contentHeight: 4000
        boundsBehavior: Flickable.StopAtBounds
        WheelScroll {}

        Flickable {
            id: inner
            width: 100
            height: 100
            contentWidth: root.horizontal ? 200 : width
            contentHeight: root.horizontal ? height : 200
            boundsBehavior: Flickable.StopAtBounds
            WheelScroll { strip: root.horizontal }
        }
    }

    ListView {
        id: rows
        x: 200
        width: 100
        height: 200
        topMargin: 10
        bottomMargin: 24
        model: 500
        interactive: false
        delegate: Item { width: 100; height: 20 }
        WheelScroll {
            area: beside
            zooms: true
            ownSideways: root.wide
            onSideways: distance => root.aside += distance
        }
    }
    // Rows of different heights: the list only estimates where it ends.
    ListView {
        id: uneven
        x: 300
        y: 200
        width: 100
        height: 200
        topMargin: 10
        bottomMargin: 24
        model: 500
        delegate: Item { width: 100; height: 20 + index % 3 * 10; required property int index }
        WheelScroll {}
    }
    Item { id: beside; x: 300; width: 100; height: 200 }
    property bool horizontal: false
    property bool wide: false
    property real aside: 0

    Flickable {
        id: tabs
        y: 200
        width: 200
        height: 30
        contentWidth: 2000
        contentHeight: height
        WheelScroll { strip: true }
    }
    Flickable {
        id: fits
        y: 240
        width: 200
        height: 30
        contentHeight: 30
        WheelScroll {}
    }

    TestCase {
        name: "WheelScroll"
        when: windowShown

        function init() {
            for (const view of [outer, around, inner, tabs]) {
                view.cancelFlick()
                view.contentX = 0
                view.contentY = 0
            }
            rows.cancelFlick()
            rows.positionViewAtBeginning()
            rows.contentY = -rows.topMargin
            root.aside = 0
            root.horizontal = false
            root.wide = false
        }
        function settle(view) {
            tryVerify(() => !view.moving, 5000)
        }
        // `count` notches at once, down if positive.
        function turn(view, count) {
            for (let i = 0; i < Math.abs(count); ++i)
                mouseWheel(view, 5, 5, 0, count > 0 ? -120 : 120)
        }

        function test_a_notch_is_three_lines() {
            turn(outer, 1)
            settle(outer)
            compare(outer.contentY, 72)
        }

        function test_no_notch_is_lost_data() {
            return [
                { tag: "at once", count: 30, gap: 0 },
                { tag: "every 10 ms", count: 30, gap: 10 },
                { tag: "every 50 ms", count: 10, gap: 50 }
            ]
        }
        function test_no_notch_is_lost(row) {
            for (let i = 0; i < row.count; ++i) {
                turn(outer, 1)
                if (row.gap > 0)
                    wait(row.gap)
            }
            settle(outer)
            compare(outer.contentY, row.count * 72)
        }

        // A new burst can start between pixels during another movement.
        // A short flick still has to land on the same pixel as a long one.
        function test_a_burst_from_between_pixels_data() {
            return [
                { tag: "down", from: 504.25, count: 3, end: 720 },
                { tag: "up", from: 935.75, count: -3, end: 720 },
                { tag: "fast", from: 0.125, count: 10, end: 720 }
            ]
        }
        function test_a_burst_from_between_pixels(row) {
            outer.contentY = row.from
            turn(outer, row.count)
            settle(outer)
            compare(outer.contentY, row.end)
        }

        function test_a_fine_wheel_adds_up_to_the_same() {
            for (let i = 0; i < 8; ++i) {
                mouseWheel(outer, 5, 5, 0, -15)
                wait(15)
            }
            settle(outer)
            compare(outer.contentY, 72)
        }

        // Settings > Mouse: the compositor multiplies the event.
        function test_more_lines_a_notch() {
            mouseWheel(outer, 5, 5, 0, -800) // 20 lines
            mouseWheel(outer, 5, 5, 0, -800)
            settle(outer)
            compare(outer.contentY, 960)
        }

        function test_the_other_way_starts_from_where_it_is() {
            outer.contentY = 1000
            turn(outer, 10)
            const here = outer.contentY
            verify(here < 1720)
            turn(outer, -1)
            settle(outer)
            compare(outer.contentY, Math.round(here - 72))
        }

        function test_moved_by_something_else_it_starts_from_there() {
            turn(outer, 10)
            outer.contentY = 2000
            turn(outer, 1)
            settle(outer)
            compare(outer.contentY, 2072)
        }

        // The scroll bar shows while the wheel moves the view, and the
        // touchpad's and a finger's flick stay as they were.
        function test_the_view_knows_it_moves() {
            const deceleration = outer.flickDeceleration
            const maximum = outer.maximumFlickVelocity
            turn(outer, 1)
            verify(outer.moving)
            verify(bar.active)
            settle(outer)
            compare(outer.flickDeceleration, deceleration)
            compare(outer.maximumFlickVelocity, maximum)
        }

        function test_effects_off_moves_at_once() {
            if (Theme.motion > 0)
                skip("with effects on it moves in Theme.normal")
            turn(outer, 1)
            wait(50)
            compare(outer.contentY, 72)
            verify(!outer.moving)
        }

        function test_at_an_end_the_view_around_scrolls() {
            turn(inner, 5) // 100 to go
            settle(inner)
            compare(inner.contentY, 100)
            compare(around.contentY, 0)
            turn(inner, 1)
            settle(around)
            compare(inner.contentY, 100)
            compare(around.contentY, 72)
        }

        function test_at_the_beginning_the_view_around_scrolls() {
            around.contentY = 50
            // The first half of the inner view is above the viewport.
            mouseWheel(inner, 5, 75, 0, 120)
            settle(around)
            compare(inner.contentY, 0)
            compare(around.contentY, 0)
        }

        function test_at_a_strip_end_the_view_around_scrolls() {
            root.horizontal = true
            inner.contentX = 100
            mouseWheel(inner, 5, 5, -120, 0)
            settle(around)
            compare(inner.contentX, 100)
            compare(around.contentX, 72)
        }

        function test_a_view_that_fits_leaves_the_wheel() {
            turn(fits, 1)
            verify(!fits.moving)
            compare(fits.contentY, 0)
        }

        function test_a_list_reaches_both_ends() {
            for (let i = 0; i < 2; ++i) {
                turn(uneven, 400)
                settle(uneven)
            }
            verify(uneven.atYEnd)
            compare(uneven.contentY, uneven.originY + uneven.contentHeight + 24 - uneven.height)
            for (let i = 0; i < 2; ++i) {
                turn(uneven, -400)
                settle(uneven)
            }
            compare(uneven.contentY, uneven.originY - 10)
        }

        function test_an_area_beside_it_scrolls_it_too() {
            turn(beside, 2)
            turn(rows, 1) // one movement, wherever the pointer is
            settle(rows)
            compare(rows.contentY, 206)
        }

        function test_ctrl_is_left_to_a_view_that_zooms() {
            mouseWheel(rows, 5, 5, 0, -120, Qt.NoButton, Qt.ControlModifier)
            verify(!rows.moving)
            compare(rows.contentY, -10)
            mouseWheel(outer, 5, 5, 0, -120, Qt.NoButton, Qt.ControlModifier)
            settle(outer)
            compare(outer.contentY, 72)
        }

        function test_a_strip_moves_sideways() {
            turn(tabs, 2)
            settle(tabs)
            compare(tabs.contentX, 144)
            mouseWheel(tabs, 5, 5, -120, 0)
            settle(tabs)
            compare(tabs.contentX, 216)
            turn(tabs, -10)
            settle(tabs)
            compare(tabs.contentX, 0)
        }

        function test_sideways_by_the_view_itself() {
            mouseWheel(rows, 5, 5, 0, -120, Qt.NoButton, Qt.ShiftModifier)
            settle(rows)
            compare(root.aside, 0)
            compare(rows.contentY, 62)
            root.wide = true
            mouseWheel(rows, 5, 5, 0, -120, Qt.NoButton, Qt.ShiftModifier)
            compare(root.aside, 72)
            mouseWheel(rows, 5, 5, 120, 0)
            compare(root.aside, 0)
            compare(rows.contentY, 62)
            turn(rows, 1)
            settle(rows)
            compare(rows.contentY, 134)
        }
    }
}
