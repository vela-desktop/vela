// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound

import QtQuick
import QtTest
import Vela.Controls
import Vela.Test

Item {
    id: root
    width: 580
    height: 300
    TestSheet { id: dataSource }
    component Cell: Item {
        implicitWidth: 80
        implicitHeight: 28
    }

    Flickable {
        id: outer
        anchors.fill: parent
        contentWidth: 5000
        contentHeight: 5000
        boundsBehavior: Flickable.StopAtBounds
        WheelScroll {}

        TableView {
            id: table
            width: 260
            height: 240
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            model: dataSource
            delegate: Cell {}
            WheelScroll {}
        }
        TreeView {
            id: tree
            x: 290
            width: 260
            height: 240
            clip: true
            boundsBehavior: Flickable.StopAtBounds
            model: dataSource
            delegate: Cell {}
            WheelScroll {}
        }
    }

    TestCase {
        name: "LargeViews"
        when: windowShown
        function initTestCase() {
            tryCompare(table, "rows", 10000)
            tryCompare(tree, "rows", 10000)
            tree.expand(0)
            tryCompare(tree, "rows", 10004)
            for (const view of [table, tree]) {
                tryVerify(() => view.contentHeight > 200000 && view.contentWidth > 7000)
                compare(view.columns, 100)
            }
        }
        function init() {
            for (const view of [outer, table, tree]) {
                view.cancelFlick()
                view.contentX = 0
                view.contentY = 0
            }
            wait(20)
        }
        function axes() {
            const cases = []
            for (const view of [table, tree]) {
                for (const field of ["contentX", "contentY"]) {
                    cases.push({ tag: (view === tree ? "tree " : "table ") + field,
                                 view, field, horizontal: field === "contentX" })
                }
            }
            return cases
        }
        function wheel(row, notches) {
            for (let i = 0; i < Math.abs(notches); ++i) {
                const delta = notches > 0 ? -120 : 120
                mouseWheel(row.view, 35, 40, row.horizontal ? delta : 0, row.horizontal ? 0 : delta)
            }
        }
        function settle(view) { tryVerify(() => !view.moving) }

        function test_burst_data() { return axes() }
        function test_burst(row) {
            const view = row.view
            wheel(row, 6)
            settle(view)
            const burst = view[row.field]
            compare(burst, 432)
            for (let i = 0; i < 6; ++i) {
                wheel(row, 1)
                settle(view)
            }
            compare(view[row.field] - burst, burst)
            wheel(row, 8)
            tryVerify(() => view[row.field] > 2 * burst)
            const at = view[row.field]
            wheel(row, -1)
            settle(view)
            fuzzyCompare(view[row.field], at - 72, 1.5)
            compare(outer[row.field], 0)
        }

        function test_boundary_data() { return axes() }
        function test_boundary(row) {
            const view = row.view
            const last = row.horizontal ? view.contentWidth - view.width : view.contentHeight - view.height
            view[row.field] = last - 24
            wait(30)
            wheel(row, 1)
            settle(view)
            fuzzyCompare(view[row.field], last, 1.5)
            compare(outer[row.field], 0)
            wheel(row, 1)
            settle(outer)
            compare(outer[row.field], 72)
        }

        function test_touchpad_data() { return axes() }
        function test_touchpad(row) {
            const view = row.view
            const acceleration = view.flickDeceleration
            wheel(row, 2)
            dataSource.swipe(view, row.horizontal ? -10 : 0, row.horizontal ? 0 : -10)
            verify(view[row.field] > 90)
            compare(view.flickDeceleration, acceleration)
            compare(outer[row.field], 0)
            settle(view)
        }
    }
}
