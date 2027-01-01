// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Test
import "../qml"

Item {
    id: root
    width: 360
    height: 100

    readonly property var first: ({ ssid: "A", secure: true, known: false, active: false })
    readonly property var second: ({ ssid: "B", secure: true, known: false, active: false })
    WifiDraft {
        id: draft
        available: true
        networks: [root.first, root.second]
        retry: ""
    }
    WifiKey {
        id: a
        width: 320
        height: 32
        draft: draft
        ssid: "A"
        requested: true
        prompt: "Key A"
        screenPoint: () => Qt.point(0, 0)
    }
    WifiKey {
        id: b
        y: 40
        width: 320
        height: 32
        draft: draft
        ssid: "B"
        requested: true
        prompt: "Key B"
        screenPoint: () => Qt.point(0, 0)
    }
    SignalSpy { id: accepted; target: a; signalName: "accepted" }

    TestCase {
        name: "WifiKey"
        when: windowShown
        function init() {
            draft.select("")
            draft.networks = [root.first, root.second]
            draft.retry = ""
            draft.available = true
            a.requested = true
            draft.select("A")
            verify(a.item)
            verify(!b.item)
            a.item.forceActiveFocus()
            accepted.clear()
            keyClick(Qt.Key_X)
            compare(draft.value.length, 1)
        }
        function test_switchNetwork() {
            verify(AccessibleProbe.state(a.item).protectedText)
            verify(AccessibleProbe.conceals(a.item, "x"))
            verify(AccessibleProbe.privateInput(a.item))
            verify(a.item.inputMethodHints & Qt.ImhNoPredictiveText)
            compare(a.item.passwordMaskDelay, 0)
            AccessibleProbe.compose(a.item, "test")
            verify(a.composing)
            draft.select("B")
            verify(!a.item)
            verify(b.item)
            compare(b.item.length, 0)
            verify(!b.composing)
            b.item.forceActiveFocus()
            keyClick(Qt.Key_Z, Qt.ControlModifier)
            compare(b.item.length, 0)
            draft.select("A")
            compare(a.item.length, 0)
            verify(!a.composing)
            compare(accepted.count, 0)
        }
        function test_scanAndRemoval() {
            draft.networks = [root.second, root.first]
            compare(draft.value.length, 1)
            // Recreate the row while a scan keeps the same target.
            a.requested = false
            a.requested = true
            compare(a.item.length, 1)
            draft.networks = [root.second]
            compare(draft.ssid, "")
            compare(draft.value.length, 0)
            verify(!a.item)
        }
        function test_dismissAndReconnect() {
            draft.available = false
            compare(draft.ssid, "")
            compare(draft.value.length, 0)
            draft.available = true
            draft.select("A")
            compare(a.item.length, 0)
            a.item.forceActiveFocus()
            keyClick(Qt.Key_Y)
            draft.retry = "A"
            draft.networks = [{ ssid: "A", secure: true, known: true, active: false }]
            compare(draft.value.length, 1)
            draft.retry = ""
            compare(draft.value.length, 0)
            compare(a.item.length, 0)
        }
        function test_submit() {
            compare(draft.take("B").length, 0)
            compare(draft.value.length, 1)
            keyClick(Qt.Key_Return)
            compare(accepted.count, 1)
            compare(draft.take("A").length, 1)
            compare(draft.value.length, 0)
            compare(a.item.length, 0)
        }
    }
}
