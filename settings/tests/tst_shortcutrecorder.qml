// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls
import "../qml"

Item {
    id: root
    width: 640
    height: 480

    QtObject {
        id: fake
        property int stops: 0
        property int presses: 0
        property bool modifierFirst: false
        function startRecording(window) {}
        function stopRecording() { ++stops }
        function press(scanCode, modifiers) {
            ++presses
            if (modifierFirst && presses === 1)
                return { state: "modifier" }
            return { state: "ok", modifiers }
        }
    }
    Dialog {
        id: editor
        keyRecorder: recorder.active ? recorder : null
        ShortcutRecorder { id: recorder; shortcuts: fake }
    }
    SignalSpy { id: recorded; target: recorder; signalName: "recorded" }
    TestCase {
        name: "ShortcutRecorder"
        when: windowShown
        function init() {
            recorded.clear()
            fake.stops = 0
            fake.presses = 0
            editor.open()
            recorder.start()
            verify(recorder.activeFocus)
        }
        function cleanup() {
            editor.close()
            tryCompare(editor, "visible", false)
        }
        function test_tab_data() {
            return [{ tag: "plain", modifier: Qt.NoModifier }, { tag: "ctrl", modifier: Qt.ControlModifier },
                    { tag: "alt", modifier: Qt.AltModifier }, { tag: "meta", modifier: Qt.MetaModifier }]
        }
        function test_tab(row) {
            fake.modifierFirst = row.modifier !== Qt.NoModifier
            keyClick(Qt.Key_Tab, row.modifier)
            compare(recorded.count, 1)
            compare(recorded.signalArguments[0][0].modifiers, row.modifier)
            compare(fake.stops, 1)
            verify(!recorder.active)
            keyClick(Qt.Key_Tab, Qt.ControlModifier)
            compare(recorded.count, 1)
            verify(editor.current)
        }
    }
}
