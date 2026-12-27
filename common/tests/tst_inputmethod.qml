// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls
import Vela.Test

// The keyboard is an overlay owned outside the app. A translation of
// the whole window must not move its reported (window-relative) caret.
Item {
    id: root
    width: 540
    height: 480

    TestInputMethod { id: panel }

    Flickable {
        id: page
        anchors.fill: parent
        clip: true
        contentHeight: 1000
        WheelScroll {}
        Item {
            id: form
            x: 24
            y: 120
            width: 300
            height: 240
            transformOrigin: Item.TopLeft
            TextBox {
                id: address
                width: parent.width
                inputMethodHints: Qt.ImhUrlCharactersOnly
            }
            ReplyField {
                id: secret
                question: "Passphrase"
                y: 144
                width: parent.width
            }
        }
    }

    Rectangle {
        id: keyboard
        property bool floating: false
        width: floating ? 250 : root.width
        height: floating ? 105 : 164
        x: floating ? 28 : 0
        y: root.height - height - (floating ? 58 : 0)
        visible: panel.shown
    }

    TestCase {
        name: "InputMethod"
        when: windowShown
        function initTestCase() {
            panel.observe(root.Window.window)
        }
        function init() {
            panel.manual = false
            keyboard.floating = false
            page.contentY = 0
            form.scale = 1
            secret.reset()
            address.text = "https://example.org"
            address.forceActiveFocus()
            address.cursorPosition = 3
            tryCompare(address, "activeFocus", true)
        }

        function checkCursor(field) {
            tryVerify(() => {
                const expected = field.mapToItem(null, field.cursorRectangle)
                const actual = Qt.inputMethod.cursorRectangle
                return actual.height > 0 && Math.abs(actual.x - expected.x) < 1
                    && Math.abs(actual.y - expected.y) < 1 && Math.abs(actual.height - expected.height) < 1
            })
        }

        function test_private_context() {
            verify(!AccessibleProbe.privateInput(address), "The address is ordinary editable text")
            secret.takeFocus()
            tryCompare(secret.item, "activeFocus", true)
            secret.item.text = "synthetic"
            secret.item.select(2, 5)
            verify(AccessibleProbe.privateInput(secret.item), "No selection or surrounding text in a protected answer")
            checkCursor(secret.item)
            address.forceActiveFocus()
            tryCompare(address, "activeFocus", true)
            verify(!AccessibleProbe.privateInput(address))
        }

        function test_caret_data() {
            return [ { tag: "docked", detached: false }, { tag: "floating", detached: true } ]
        }
        function test_caret(data) {
            keyboard.floating = data.detached
            checkCursor(address)
            verify(panel.hints() >= 0)
            verify(panel.hints() & Qt.ImhUrlCharactersOnly)
            const before = Qt.inputMethod.cursorRectangle.y
            page.contentY = 62
            checkCursor(address)
            compare(Qt.inputMethod.cursorRectangle.y, before - 62)
            for (const factor of [1.25, 1.5, 1]) {
                form.scale = factor
                checkCursor(address)
                keyClick(Qt.Key_Right)
                checkCursor(address)
            }
            page.contentY = 0
            form.scale = 1.5
            secret.takeFocus()
            tryCompare(secret.item, "activeFocus", true)
            checkCursor(secret.item)
            const hints = panel.hints()
            verify(hints >= 0)
            verify(hints & Qt.ImhHiddenText)
            verify(hints & Qt.ImhSensitiveData)
            verify(hints & Qt.ImhNoPredictiveText)
            verify(!(hints & Qt.ImhUrlCharactersOnly))
            compare(secret.item.passwordMaskDelay, 0)
            const at = Qt.inputMethod.cursorRectangle
            const caret = Qt.rect(at.x, at.y, at.width, at.height)
            panel.manual = true
            verify(keyboard.visible)
            verify(caret.y + caret.height > keyboard.y && caret.y < keyboard.y + keyboard.height)
            verify(caret.x >= keyboard.x && caret.x < keyboard.x + keyboard.width)
            // Model the output's one translation to uncover the caret.
            const window = root.Window.window
            const initialY = window.y
            const top = initialY + keyboard.y
            try {
                window.y = Math.floor(top - caret.y - caret.height - 4)
                tryVerify(() => window.y + Qt.inputMethod.cursorRectangle.y
                          + Qt.inputMethod.cursorRectangle.height < top)
                compare(Qt.inputMethod.cursorRectangle, caret)
                compare(page.contentY, 0)
            } finally {
                window.y = initialY
            }
            keyClick(Qt.Key_K)
            verify(keyboard.visible)
            compare(secret.item.length, 1)
            checkCursor(secret.item)

            // Replace an active question while the keyboard stays open.
            const previous = secret.editor
            secret.reset()
            secret.takeFocus()
            verify(secret.editor !== previous)
            tryCompare(secret.editor, "activeFocus", true)
            compare(secret.editor.echoMode, TextInput.Password)
            compare(secret.length, 0)
            verify(!secret.editor.canUndo && !secret.composing)
            verify(AccessibleProbe.privateInput(secret.editor))
            checkCursor(secret.editor)

            secret.reset(false)
            secret.takeFocus()
            tryCompare(secret.item, "activeFocus", true)
            compare(panel.hints() & Qt.ImhHiddenText, 0)
            compare(secret.item.length, 0)
            checkCursor(secret.item)
        }

        function test_physical_key_after_contact_data() {
            return [ { tag: "touch", pen: false }, { tag: "pen", pen: true } ]
        }
        function test_physical_key_after_contact(data) {
            verify(!keyboard.visible)
            if (data.pen) {
                panel.penTap(root.Window.window, address.mapToItem(null, 12, 12))
            } else {
                const finger = touchEvent(address)
                finger.press(0, address, 12, 12).commit()
                finger.release(0, address, 12, 12).commit()
            }
            tryCompare(keyboard, "visible", true)
            verify(!panel.manual)
            keyClick(Qt.Key_End)
            tryCompare(keyboard, "visible", false)
            compare(address.cursorPosition, address.length)
            checkCursor(address)
        }
    }
}
