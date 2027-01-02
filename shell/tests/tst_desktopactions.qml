// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import "../qml"

Item {
    QtObject {
        id: desktops
        property var keys: []
        property var names: []
        property var calls: []
        function moveWindow(window, key) { calls.push(window + " to " + key) }
        function move(key, delta) { calls.push("move " + key + " " + delta) }
        function remove(key) { calls.push("close " + key) }
    }
    DesktopActions {
        id: actions
        source: desktops
        onRenameRequested: key => desktops.calls.push("rename " + key)
    }
    TestCase {
        name: "DesktopActions"
        function init() {
            desktops.keys = ["a", "b", "c"]
            desktops.names = ["Same", "Same", "Same"]
            desktops.calls = []
        }

        function test_removed_predecessor_and_reorder() {
            const menu = actions.desktopMenu("b")
            const target = actions.destinations("window", 0)[0]
            desktops.keys = ["b", "c"]
            desktops.names = ["B & B", "Same"]
            verify(!menu[3].enabled && menu[4].enabled)
            compare(target.text, "B && B")
            const invoke = [menu[0].action, menu[3].action, menu[4].action, menu[6].action, target.action]
            desktops.keys = ["c", "b"]
            invoke.forEach(action => action())
            compare(desktops.calls, ["rename b", "move b -1", "close b", "window to b"])
        }

        function test_removed_target_before_delivery() {
            const menu = actions.desktopMenu("b")
            const target = actions.destinations("window", 0)[0]
            const invoke = [menu[0].action, menu[3].action, menu[4].action, menu[6].action, target.action]
            desktops.keys = ["a", "c", "d"]
            verify(!target.enabled && !menu[0].enabled && !menu[6].enabled)
            invoke.forEach(action => action())
            compare(desktops.calls, [])
        }
    }
}
