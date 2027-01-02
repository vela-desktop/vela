// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls
import "../qml"

Item {
    id: root
    width: 400
    height: 360
    Flickable {
        id: list
        anchors.fill: parent
        contentHeight: 1000
        boundsBehavior: Flickable.StopAtBounds

        AppRow {
            id: app
            width: list.width
            y: 80
            index: 0
            appId: "test.desktop"
            name: "Test"
            iconName: ""
            letter: "T"
            firstOfLetter: true
            secondLine: ""
            isNew: false
            launcherUrl: "file:///test.desktop"
        }
        ResultRow {
            id: result
            width: list.width
            y: 150
            index: 0
            kind: "app"
            resultId: "test.desktop"
            title: "Test"
            subtitle: ""
            iconName: ""
            launcherUrl: app.launcherUrl
        }
        AppTile {
            id: tile
            y: 210
            width: 116
            height: 116
            index: 0
            name: "Test"
            comment: ""
            iconName: ""
            launcherUrl: app.launcherUrl
        }
    }

    SignalSpy { id: launch; signalName: "activated" }
    SignalSpy { id: menu; signalName: "contextRequested" }
    SignalSpy { id: drag; signalName: "draggingChanged" }
    TestCase {
        name: "StartTouch"
        when: windowShown
        function init() {
            list.cancelFlick()
            list.contentY = 0
            waitForRendering(list)
        }
        function observe(item) {
            for (const spy of [launch, menu, drag]) {
                spy.target = item
                spy.clear()
            }
        }
        function test_only_the_app_row_can_pin() {
            const pin = "application/x-vela-start-pin"
            compare(app.Drag.mimeData[pin], app.appId)
            verify(result.Drag.mimeData[pin] === undefined)
            for (const row of [app, result])
                compare(row.Drag.mimeData["text/uri-list"], row.launcherUrl.toString())
        }
        function test_tap_and_hold_data() {
            return [{tag: "app", item: app}, {tag: "result", item: result}, {tag: "pin", item: tile}]
        }
        function test_tap_and_hold(data) {
            const item = data.item
            observe(item)
            const f = touchEvent(item)
            f.press(0, item, 88, 21).commit()
            f.release(0, item, 88, 21).commit()
            compare(launch.count, 1)
            compare(menu.count, 0)
            wait(30)
            f.press(0, item, 88, 21).commit()
            wait(600)
            compare(menu.count, 0, "the release must not select a menu entry")
            f.release(0, item, 88, 21).commit()
            compare(menu.count, 1)
            compare(menu.signalArguments[0][0], 88)
            compare(menu.signalArguments[0][1], 21)
            compare(launch.count, 1)
            wait(30)
            f.press(0, item, 88, 21).commit()
            wait(600)
            f.move(0, item, 54, 21).commit()
            f.release(0, item, 54, 21).commit()
            compare(menu.count, 1)
            compare(launch.count, 1)
            compare(drag.count, 0)
            wait(30)
            mousePress(item, 80, 15)
            wait(650)
            mouseRelease(item, 80, 15)
            compare(launch.count, 2, "a long mouse click still launches")
            mouseClick(item, 80, 15, Qt.RightButton)
            compare(menu.count, 2)
        }
        function test_middle_button_does_not_launch_a_pin() {
            observe(tile)
            mouseClick(tile, 60, 55, Qt.MiddleButton)
            compare(launch.count + menu.count, 0)
            mouseClick(tile, 60, 55, Qt.LeftButton)
            compare(launch.count, 1)
        }
        function test_tolerance_data() { return test_tap_and_hold_data() }
        function test_tolerance(data) {
            const previous = Style.touchTolerance
            try {
                verify(SettingsFile.setTouchTolerance(24))
                observe(data.item)
                const f = touchEvent(root)
                const y = data.item.y + 25
                // Move beyond Qt's usual drag distance, still within the
                // user's tolerance and still on the same row.
                f.press(0, root, 72, y).commit()
                for (let d = 2; d <= 18; d += 2) {
                    f.move(0, root, 72, y - d).commit()
                    wait(20)
                }
                wait(500)
                compare(menu.count, 0)
                f.release(0, root, 72, y - 18).commit()
                compare(menu.count, 1)
                compare(list.contentY, 0)
                wait(30)
                // Once outside the tolerance the list can still take over.
                f.press(0, root, 72, y).commit()
                for (const d of [6, 18, 24, 26, 34, 50, 70]) {
                    f.move(0, root, 72, y - d).commit()
                    wait(20)
                }
                f.release(0, root, 72, y - 70).commit()
                verify(list.contentY > 10)
                compare(menu.count, 1)
                compare(launch.count + drag.count, 0)
            } finally {
                verify(SettingsFile.setTouchTolerance(previous))
            }
        }
        function test_flick_data() {
            return test_tap_and_hold_data()
        }
        function test_flick(data) {
            const item = data.item
            observe(item)
            const f = touchEvent(root)
            const y = item.y + 24
            f.press(0, root, 88, y).commit()
            for (const delta of [15, 30, 45, 70, 90]) {
                f.move(0, root, 88, y - delta).commit()
                wait(18)
            }
            f.release(0, root, 88, y - 90).commit()
            verify(list.contentY > 20)
            compare(launch.count + menu.count + drag.count, 0)
        }
    }
}
