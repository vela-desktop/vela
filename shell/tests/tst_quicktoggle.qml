// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls
import Vela.Test
import "../qml"

Item {
    id: root
    width: 430
    height: 170
    property bool setting
    property bool refuse
    property var calls: []
    Item { id: start; activeFocusOnTab: true; width: 10; height: 12 }
    QuickToggle {
        id: option
        y: 30
        width: 350
        label: "Magnifier"
        symbol: "zoom-in"
        checkedValue: root.setting
        onRequested: value => {
            root.calls.push(value)
            if (!root.refuse)
                root.setting = value
        }
    }
    Item { id: end; activeFocusOnTab: true; y: 100; width: 10; height: 12 }
    TestCase {
        name: "QuickToggle"
        when: windowShown
        function test_one_stop_and_one_request() {
            const control = findChild(option, "compactSwitch")
            verify(option.Accessible.ignored)
            compare(AccessibleProbe.state(control).name, "Magnifier")
            compare(AccessibleProbe.state(control).role, Accessible.CheckBox)
            start.forceActiveFocus()
            keyClick(Qt.Key_Tab)
            verify(control.activeFocus)
            keyClick(Qt.Key_Return)
            keyClick(Qt.Key_Space)
            verify(AccessibleProbe.toggle(control))
            keyClick(Qt.Key_Tab)
            verify(end.activeFocus)
            mouseClick(option, 45, 22)
            mouseClick(control)
            compare(root.calls, [true, false, true, false, true])
            root.setting = false
            verify(!control.checked)
            compare(root.calls.length, 5)
            root.refuse = true
            mouseClick(option, 45, 22)
            verify(!control.checked)
            compare(root.calls.length, 6)
        }
    }
}
