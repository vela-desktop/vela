// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Optional Qt Virtual Keyboard integration. Run with -input as described
// in docs/testing.md so the normal suite can run without this plugin.
import QtQuick
import QtTest
import QtQuick.VirtualKeyboard
import Vela.Controls
import Vela.Test

Item {
    width: 720
    height: 500
    ReplyField {
        id: answer
        question: "Test response"
        width: 340
        height: 44
    }
    InputPanel {
        id: panel
        visible: active
        anchors.bottom: parent.bottom
        width: parent.width
    }

    TestCase {
        name: "LiveKeyboard"
        when: windowShown
        function test_replace_active_answer() {
            answer.takeFocus()
            tryCompare(answer.editor, "activeFocus", true)
            Qt.inputMethod.show()
            tryCompare(panel, "active", true)
            failOnWarning(/Binding loop detected/)
            for (let i = 0; i < 5; ++i) {
                keyClick(Qt.Key_X)
                compare(answer.length, 1)
                verify(AccessibleProbe.privateInput(answer.editor))
                const previous = answer.editor
                answer.reset()
                answer.takeFocus()
                verify(answer.editor !== previous)
                compare(answer.editor.echoMode, TextInput.Password)
                compare(answer.editor.passwordMaskDelay, 0)
                compare(answer.editor.canUndo, false)
                compare(answer.length, 0)
                tryCompare(answer.editor, "activeFocus", true)
                verify(panel.active)
                verify(AccessibleProbe.privateInput(answer.editor))
            }
        }
    }
}
