// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls

Item {
    id: root
    width: 400
    height: 400

    // The last row is initially outside the cache. Once it appears the
    // estimate moves beyond the position the wheel was heading for.
    Component {
        id: lateSize
        ListView {
            id: list
            x: 100; y: 120; z: 1
            width: 200; height: 200
            topMargin: 10; bottomMargin: 24
            leftMargin: 10; rightMargin: 24
            property string adjust
            property real previous
            flickDeceleration: 1357
            onFlickDecelerationChanged: {
                if (flickDeceleration !== 1357) return
                if (adjust === "turn") {
                    adjust = ""
                    contentY = 400
                    tests.turn(list, 1)
                } else if (adjust === "margin") {
                    previous = contentY
                    bottomMargin += 40
                } else if (adjust === "spacing") {
                    previous = contentY
                    spacing = 1
                } else if (adjust === "position") {
                    contentY = 870
                    previous = contentY
                }
            }
            cacheBuffer: 0
            model: 50
            delegate: Item {
                required property int index
                readonly property int extent: index === 49 ? 100 : 20
                width: list.orientation === Qt.Horizontal ? extent : 200
                height: list.orientation === Qt.Vertical ? extent : 200
            }
            property alias wheel: listWheel
            WheelScroll { id: listWheel; duration: 150 }
        }
    }

    Component {
        id: retarget
        Flickable {
            id: original
            x: 100; y: 120; z: 1
            width: 100; height: 100; contentHeight: 1600
            maximumFlickVelocity: 2468
            flickDeceleration: 1357
            property string switchAt
            property alias wheel: scroller
            property alias other: otherView
            property bool armed: false
            property bool addNotch: false
            function redirect(phase) {
                if (armed && phase === switchAt) {
                    armed = false
                    if (addNotch) tests.turn(original, 1)
                    else scroller.flickable = otherView
                }
            }
            onFlickDecelerationChanged: redirect(flickDeceleration === 1357 ? "release" : "glide")
            onMaximumFlickVelocityChanged: redirect(maximumFlickVelocity === 2468 ? "released" : "velocity")
            WheelScroll { id: scroller; duration: 100 }
            Flickable {
                id: otherView
                x: 120
                width: 100; height: 100; contentHeight: 1600
                maximumFlickVelocity: 5432
                flickDeceleration: 1234
            }
        }
    }

    Component {
        id: temporaryWheel
        WheelScroll { duration: 300 }
    }

    TestCase {
        id: tests
        name: "WheelLimits"
        when: windowShown

        function turn(view, count) {
            for (let i = 0; i < Math.abs(count); ++i)
                mouseWheel(view, 5, 5, 0, count > 0 ? -120 : 120)
        }
        function settle(view) {
            tryVerify(() => !view.moving)
        }

        function test_notch_during_launch_data() {
            return [{tag: "glide"}, {tag: "velocity"}]
        }
        function test_notch_during_launch(row) {
            const v = createTemporaryObject(retarget, root, { switchAt: row.tag, addNotch: true })
            v.armed = true
            turn(v, 1)
            settle(v)
            compare(v.contentY, 144)
            compare(v.maximumFlickVelocity, 2468)
            compare(v.flickDeceleration, 1357)
        }

        function test_filter_released_before_destruction() {
            const v = createTemporaryObject(lateSize, root)
            v.forceLayout()
            v.wheel.flickable = null
            const wheel = temporaryWheel.createObject(v, { flickable: v })
            v.adjust = "turn"
            turn(v, 1)
            verify(v.moving)
            wheel.destroy()
            tryCompare(v, "adjust", "")
            settle(v)
            compare(v.flickDeceleration, 1357)
        }

        function test_late_row_size_data() {
            return [
                { tag: "down", vertical: true, reversed: false },
                { tag: "up", vertical: true, reversed: true },
                { tag: "right", vertical: false, reversed: false },
                { tag: "left", vertical: false, reversed: true }
            ]
        }
        function test_late_row_size(row) {
            const v = createTemporaryObject(lateSize, root, {
                orientation: row.vertical ? Qt.Vertical : Qt.Horizontal,
                verticalLayoutDirection: row.reversed ? ListView.BottomToTop : ListView.TopToBottom,
                layoutDirection: row.reversed ? Qt.RightToLeft : Qt.LeftToRight
            })
            v.forceLayout()
            const delta = row.reversed ? 4800 : -4800
            mouseWheel(v, 5, 5, row.vertical ? 0 : delta, row.vertical ? delta : 0)
            settle(v)
            if (row.vertical)
                compare(v.contentY, row.reversed ? v.originY - v.topMargin
                    : v.originY + v.contentHeight + v.bottomMargin - v.height)
            else
                compare(v.contentX, row.reversed ? v.originX - v.leftMargin
                    : v.originX + v.contentWidth + v.rightMargin - v.width)
        }

        function test_estimated_end_burst_data() {
            return [{ tag: "notches" }, { tag: "fine" }, { tag: "diagonal" }]
        }
        function test_estimated_end_burst(row) {
            const v = createTemporaryObject(lateSize, root)
            if (row.tag === "diagonal") {
                v.orientation = Qt.Horizontal
                v.flickableDirection = Flickable.HorizontalAndVerticalFlick
                v.contentHeight = 500
            }
            v.forceLayout()
            if (row.tag === "notches") {
                turn(v, 40)
            } else if (row.tag === "fine") {
                mouseWheel(v, 5, 5, 0, -4800)
                mouseWheel(v, 5, 5, 0, -15)
            } else {
                mouseWheel(v, 5, 5, -4800, -120)
            }
            settle(v)
            if (row.tag === "diagonal")
                verify(v.atXEnd)
            else
                verify(v.atYEnd)
        }

        function test_no_unrequested_distance() {
            const v = createTemporaryObject(lateSize, root)
            v.forceLayout()
            v.contentY = 770
            turn(v, 1)
            settle(v)
            compare(v.contentY, 842)
            verify(!v.atYEnd)
        }

        function test_partial_distance_data() {
            return [{ tag: "down", reversed: false }, { tag: "up", reversed: true }]
        }
        function test_partial_distance(row) {
            const v = createTemporaryObject(lateSize, root, {
                verticalLayoutDirection: row.reversed ? ListView.BottomToTop : ListView.TopToBottom
            })
            v.forceLayout()
            v.positionViewAtBeginning()
            const from = v.contentY
            const sign = row.reversed ? -1 : 1
            mouseWheel(v, 5, 5, 0, -sign * 1440)
            settle(v)
            compare(v.contentY, Math.round(from + sign * 864))
        }

        function test_new_wheel_during_restore() {
            const v = createTemporaryObject(lateSize, root, { adjust: "turn" })
            v.forceLayout()
            turn(v, 40)
            settle(v)
            compare(v.adjust, "")
            compare(v.contentY, 472)
            compare(v.flickDeceleration, 1357)
        }

        function test_interruption() {
            const v = createTemporaryObject(lateSize, root)
            v.forceLayout()
            v.contentY = 400
            turn(v, 40)
            verify(v.moving)
            v.cancelFlick()
            verify(!v.moving)
            const position = v.contentY
            verify(!v.atYEnd)
            turn(v, -1)
            settle(v)
            compare(v.contentY, Math.round(position - 72))
        }

        function test_superseded_data() {
            return [{ tag: "margin" }, { tag: "position" }, { tag: "spacing" }]
        }
        function test_superseded(row) {
            const v = createTemporaryObject(lateSize, root, { adjust: row.tag })
            v.forceLayout()
            turn(v, 40)
            settle(v)
            compare(v.bottomMargin, row.tag === "margin" ? 64 : 24)
            compare(v.contentY, v.previous)
        }

        function test_reposition_on_stop_data() {
            return [
                { tag: "position", early: false, notch: false },
                { tag: "turn", early: false, notch: true },
                { tag: "early position", early: true, notch: false },
                { tag: "early turn", early: true, notch: true }
            ]
        }
        function test_reposition_on_stop(row) {
            const v = createTemporaryObject(lateSize, root)
            v.forceLayout()
            v.wheel.flickable = null
            let changed = false
            const stop = () => {
                if (v.moving || changed) return
                changed = true
                v.contentY = row.notch ? 400 : 870
                if (row.notch) turn(v, 1)
            }
            const stopped = row.early ? v.movingChanged : v.movementEnded
            stopped.connect(stop)
            v.wheel.flickable = v
            try {
                turn(v, 40)
                settle(v)
                verify(changed)
                compare(v.contentY, row.notch ? 472 : 870)
                compare(v.flickDeceleration, 1357)
            } finally {
                stopped.disconnect(stop)
            }
        }

        function test_new_wheel_before_the_old_end_handler() {
            const v = createTemporaryObject(retarget, root)
            v.wheel.flickable = v.other
            let count = 0
            // Start the next burst before the scroller receives movementEnded.
            // A second notch delivered after that handler must still add up.
            const start = () => { if (++count === 1) turn(v, 1) }
            const next = () => { if (count === 1) turn(v, 1) }
            v.movementEnded.connect(start)
            v.wheel.flickable = v
            v.movementEnded.connect(next)
            try {
                turn(v, 1)
                tryVerify(() => count > 1 && !v.moving)
                compare(v.contentY, 216)
                compare(v.maximumFlickVelocity, 2468)
                compare(v.flickDeceleration, 1357)
            } finally {
                v.movementEnded.disconnect(next)
                v.movementEnded.disconnect(start)
            }
        }

        function test_retarget_during_property_change_data() {
            return ["glide", "velocity", "release", "released"].map(tag => ({ tag }))
        }
        function test_retarget_during_property_change(row) {
            const v = createTemporaryObject(retarget, root, { switchAt: row.tag })
            v.armed = true
            turn(v, 1)
            settle(v)
            compare(v.wheel.flickable, v.other)
            verify(!v.other.moving)
            compare(v.other.contentY, 0)
            compare(v.other.maximumFlickVelocity, 5432)
            compare(v.other.flickDeceleration, 1234)
            compare(v.maximumFlickVelocity, 2468)
            compare(v.flickDeceleration, 1357)
        }
    }
}
