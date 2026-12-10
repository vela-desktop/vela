// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls

// NavigationShortcuts: routes both keyboard StandardKey.Back/Forward and the
// mouse side-button Navigation singleton signals for its owning window.
Item {
    id: root
    width: 200
    height: 150

    NavigationShortcuts {
        id: nav
        onBack: backSpy.trigger()
        onForward: forwardSpy.trigger()
    }

    QtObject {
        id: backSpy
        property int count: 0
        function trigger() { count += 1 }
    }

    QtObject {
        id: forwardSpy
        property int count: 0
        function trigger() { count += 1 }
    }

    Window {
        id: otherWindow
        visible: false
    }

    TestCase {
        name: "NavigationShortcuts"
        when: windowShown

        function init() {
            nav.targetWindow = Qt.binding(() => root.Window.window)
            nav.backEnabled = true
            nav.forwardEnabled = true
            backSpy.count = 0
            forwardSpy.count = 0
        }

        function test_matchesOwningWindowOnly() {
            Navigation.backRequested(otherWindow)
            Navigation.forwardRequested(otherWindow)
            compare(backSpy.count, 0)
            compare(forwardSpy.count, 0)

            Navigation.backRequested(root.Window.window)
            Navigation.forwardRequested(root.Window.window)
            compare(backSpy.count, 1)
            compare(forwardSpy.count, 1)
        }

        function test_ignoresNullWindow() {
            nav.targetWindow = null
            Navigation.backRequested(null)
            Navigation.forwardRequested(null)
            compare(backSpy.count, 0)
            compare(forwardSpy.count, 0)
        }

        // StandardKey.Back and Forward: Alt+arrows and the keyboard's own
        // Back and Forward keys.
        function test_keyboard() {
            keyClick(Qt.Key_Left, Qt.AltModifier)
            compare(backSpy.count, 1)
            keyClick(Qt.Key_Back)
            compare(backSpy.count, 2)
            keyClick(Qt.Key_Right, Qt.AltModifier)
            compare(forwardSpy.count, 1)
            keyClick(Qt.Key_Forward)
            compare(forwardSpy.count, 2)
        }

        function test_respectsEnabledFlags() {
            nav.backEnabled = false
            nav.forwardEnabled = false
            Navigation.backRequested(root.Window.window)
            Navigation.forwardRequested(root.Window.window)
            keyClick(Qt.Key_Left, Qt.AltModifier)
            keyClick(Qt.Key_Right, Qt.AltModifier)
            compare(backSpy.count, 0)
            compare(forwardSpy.count, 0)
        }
    }
}
