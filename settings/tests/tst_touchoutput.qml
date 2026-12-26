// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import "../qml"

Item {
    width: 400
    height: 320
    TouchOutputChoice {
        id: choice
        x: 16
        y: 16
        outputs: []
        connector: ""
        property bool accept: false
        onSelected: name => {
            if (accept)
                connector = name
        }
    }
    SignalSpy { id: selected; target: choice; signalName: "selected" }

    TestCase {
        name: "TouchOutput"
        when: windowShown
        readonly property var laptop: ({name: "eDP-1", enabled: true})
        readonly property var external: ({name: "DP-2", enabled: true, description: "Studio"})
        readonly property var other: ({name: "DP-3", enabled: true, description: "Studio"})

        function init() {
            choice.accept = false
            choice.connector = ""
            selected.clear()
        }

        function test_retry_a_failed_write() {
            choice.outputs = [laptop, external]
            choice.forceActiveFocus()
            keyClick(Qt.Key_Down)
            compare(selected.count, 1)
            compare(choice.currentIndex, 0)
            choice.accept = true
            keyClick(Qt.Key_Down)
            compare(selected.count, 2)
            compare(choice.connector, laptop.name)
            compare(choice.currentIndex, 1)
        }

        function test_remember_a_disconnected_display() {
            choice.outputs = [laptop]
            verify(!choice.relevant)
            choice.outputs = [laptop, external, other]
            verify(choice.relevant)
            compare(choice.count, 4)
            compare(choice.currentIndex, 0)
            choice.connector = external.name
            compare(choice.currentIndex, 2)
            verify(choice.currentText.includes("DP-2"))
            choice.outputs = [external, laptop]
            compare(choice.currentIndex, 1)
            choice.outputs = [laptop, {name: "DP-2", enabled: false}]
            verify(choice.relevant)
            compare(choice.currentIndex, 2)
            verify(choice.currentText.includes("not available"))
            choice.outputs = [laptop, other, external]
            compare(choice.currentIndex, 3)
            verify(!choice.currentText.includes("not available"))
            choice.outputs = [laptop, other, external, {name: "DP-4", enabled: true}]
            compare(choice.currentIndex, 3)
            compare(selected.count, 0)
            choice.chosen(2)
            compare(selected.signalArguments[0][0], "DP-3")
            choice.chosen(0)
            compare(selected.signalArguments[1][0], "")
        }
    }
}
