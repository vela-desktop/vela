// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound
import QtQuick
import QtTest
import Vela.Test
import "../../prompt/qml" as Prompt

Item {
    id: root
    width: 640
    height: 480
    TextInput { id: clipboard; selectByMouse: true }
    Prompt.Dialog {
        id: prompt
        width: 640
        height: 480
    }

    TestCase {
        name: "ProtectedPrompt"
        when: windowShown
        property var reply
        readonly property var field: reply?.item

        function init() {
            reply = findChild(prompt.contentItem, "reply")
            verify(!!field)
            prompt.show()
            prompt.requestActivate()
            tryCompare(prompt, "active", true)
            Request.start()
            tryVerify(() => field.activeFocus)
            waitForRendering(prompt.contentItem)
        }
        function cleanup() {
            Request.cancel()
            prompt.hide()
        }
        function edit() {
            AccessibleProbe.compose(field, "", "sample")
            verify(field.length === 6)
        }

        function test_accessibility_and_clipboard() {
            const app = findChild(prompt.contentItem, "appName")
            compare(app.textFormat, Text.PlainText)
            compare(app.text, Request.appName)
            edit()
            const state = AccessibleProbe.state(field)
            // Qt may withhold the accessible name of a protected field.
            verify(state.valid)
            compare(state.description, Request.promptText)
            verify(state.protectedText)
            verify(AccessibleProbe.conceals(field, "sample"))
            verify(AccessibleProbe.privateInput(field))
            const hints = Qt.ImhHiddenText | Qt.ImhSensitiveData | Qt.ImhNoPredictiveText
            compare(field.inputMethodHints & hints, hints)
            clipboard.text = "marker"
            clipboard.selectAll()
            clipboard.copy()
            for (const key of [Qt.Key_C, Qt.Key_X]) {
                field.selectAll()
                keyClick(key, Qt.ControlModifier)
                clipboard.text = ""
                clipboard.paste()
                verify(clipboard.text === "marker")
            }
        }

        function test_discard_data() {
            return ["identity", "echo", "cancel", "retry", "failed", "done"].map(name => ({tag: name, name}))
        }
        function test_discard(row) {
            edit()
            AccessibleProbe.compose(field, "イ")
            verify(field.inputMethodComposing)
            switch (row.name) {
            case "identity": Request.selectIdentity(32); break
            case "echo": Request.ask(true); break
            case "cancel": keyClick(Qt.Key_Escape); verify(Request.closing); break
            case "retry": Request.retry(); break
            case "failed":
                Request.unavailable = true
                Request.asking = false
                Request.conversationChanged()
                break
            case "done": Request.closing = true; break
            }
            verify(field.length === 0)
            verify(!field.inputMethodComposing)
            verify(field.preeditText.length === 0)
            verify(!field.canUndo)
            verify(!field.canRedo)
            compare(Request.responses, 0)
        }

        function test_deletion_before_echo_change() {
            edit()
            field.selectAll()
            keyClick(Qt.Key_Backspace)
            verify(!field.length)
            Request.ask(true)
            verify(!field.canUndo)
            verify(!field.canRedo)
            keyClick(Qt.Key_Z, Qt.ControlModifier)
            verify(!field.length)
        }

        function test_incomplete_composition() {
            AccessibleProbe.compose(field, "ネ")
            verify(field.inputMethodComposing)
            Request.ask(true)
            verify(!field.canUndo)
            verify(!field.inputMethodComposing)
            verify(!field.preeditText && !field.length)
        }

        function test_clear_before_displaying_plain_text() {
            edit()
            const old = field
            Request.ask(true)
            verify(field !== old)
            verify(!old || (!old.enabled && !old.length && old.echoMode === TextInput.Password))
            verify(!field.length)
            verify(field.echoMode === TextInput.Normal)
            edit()
            keyClick(Qt.Key_Return)
            tryCompare(Request, "responses", 1)
            verify(Request.matched)
        }

        function test_commit_once() {
            edit()
            AccessibleProbe.compose(field, "イ")
            prompt.answer()
            compare(Request.responses, 0)
            AccessibleProbe.compose(field, "")
            keyClick(Qt.Key_Return)
            prompt.answer()
            keyClick(Qt.Key_Return)
            compare(Request.responses, 1)
            verify(Request.matched && !field.length)
            Request.retry()
            Request.ask(false)
            keyClick(Qt.Key_Return)
            compare(Request.responses, 1)
        }
    }
}
