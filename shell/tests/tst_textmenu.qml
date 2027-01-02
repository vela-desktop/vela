// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Test
import "../qml"

Item {
    width: 360
    height: 100

    MenuTextField { id: bare; width: 320; height: 32 }
    MenuTextBox { id: box; y: 40; width: 320 }

    TestCase {
        name: "TextMenu"
        when: windowShown
        function init_data() {
            return [{ tag: "field", input: bare }, { tag: "box", input: box }]
        }
        function init() {
            for (const field of [bare, box]) {
                AccessibleProbe.compose(field, "")
                field.readOnly = false
                field.enabled = true
                field.visible = true
                field.echoMode = TextInput.Normal
                field.text = "a sample"
                field.select(2, 5)
            }
        }
        function entries(field) {
            const result = {}
            const menu = findChild(field, "textMenu")
            verify(menu)
            for (const entry of menu.entries())
                if (entry.commandId)
                    result[entry.commandId] = entry
            return result
        }
        function test_selection(data) {
            const editor = data.input
            const queued = entries(editor)
            verify(queued.copy.enabled)
            verify(queued.delete.enabled)
            editor.select(0, 1)
            editor.select(2, 5)
            verify(!queued.delete.enabled)
            queued.delete.action()
            compare(editor.text, "a sample")
            entries(editor).delete.action()
            compare(editor.text, "a ple")
            const changed = entries(editor)
            verify(changed.undo.enabled)
            changed.undo.action()
            compare(editor.text, "a sample")
        }
        function test_readOnlyAndHidden(data) {
            const editor = data.input
            const queued = entries(editor)
            editor.readOnly = true
            editor.selectAll()
            verify(!queued.cut.enabled)
            verify(entries(editor).copy.enabled)
            verify(!entries(editor).cut.enabled)
            editor.readOnly = false
            const second = entries(editor)
            editor.visible = false
            editor.visible = true
            second.delete.action()
            compare(editor.text, "a sample")
        }
        function test_password(data) {
            const editor = data.input
            entries(editor).copy.action()
            const queued = entries(editor)
            editor.echoMode = TextInput.Password
            editor.selectAll()
            queued.cut.action()
            compare(editor.text, "a sample")
            const hidden = entries(editor)
            verify(!hidden.copy.enabled)
            verify(!hidden.cut.enabled)
            verify(!hidden.undo.enabled)
            verify(hidden.paste.enabled)
            hidden.paste.action()
            compare(editor.text, "sam")
        }
        function test_composition(data) {
            const editor = data.input
            editor.forceActiveFocus()
            const queued = entries(editor)
            AccessibleProbe.compose(editor, "su")
            verify(editor.inputMethodComposing)
            verify(!queued.all.enabled)
            verify(!entries(editor).all.enabled)
            AccessibleProbe.compose(editor, "")
            verify(!queued.all.enabled)
            verify(entries(editor).all.enabled)
        }
    }
}
