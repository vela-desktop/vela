// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

// Own all keys for the duration of a recording, including Tab.
Item {
    required property var shortcuts
    signal recorded(var result)
    width: 1
    height: 1
    property bool active: false
    function start() {
        active = true
        forceActiveFocus()
        shortcuts.startRecording(Window.window)
    }
    function stop() {
        if (!active) {
            return
        }
        active = false
        shortcuts.stopRecording()
    }
    // Only while recording: afterwards the keys go up to the
    // dialog (Enter saves) instead of recording a plain Enter.
    Keys.enabled: active
    Keys.onPressed: event => {
        event.accepted = true
        if (event.key === Qt.Key_Escape && event.modifiers === Qt.NoModifier) {
            stop()
            return
        }
        const result = shortcuts.press(event.nativeScanCode, event.modifiers)
        if (result.state === "modifier") {
            return
        }
        recorded(result)
        stop()
    }
    Keys.onReleased: event => { event.accepted = true }
    onActiveFocusChanged: if (!activeFocus) stop()
}
