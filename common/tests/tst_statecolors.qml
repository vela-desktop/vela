// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls
import Vela.Test

Item {
    id: root
    width: 580
    height: 340

    TestLook { id: look }
    Button { id: button; x: 8; y: 8; text: "<b>Save</b>"; icon.name: "document-save"; accent: true }
    Button { id: tonal; x: 8; y: 70; text: "Reset" }
    TextBox { id: field; x: 8; y: 142; text: "Selection" }
    Icon { id: symbol; x: 8; y: 210; name: "go-up"; onAccent: true }

    TestCase {
        name: "StateColors"
        when: windowShown

        function cleanup() {
            mouseMove(root, 570, 330)
            verify(look.apply(""))
        }

        function over(top, below) {
            return Qt.rgba(top.r * top.a + below.r * (1 - top.a), top.g * top.a + below.g * (1 - top.a),
                           top.b * top.a + below.b * (1 - top.a), 1)
        }

        function check(ink, fill, minimum) {
            const ratio = Theme.contrastOf(over(ink, fill), fill)
            verify(ratio >= minimum, "ink " + ink + " on " + fill + " gives " + ratio + ", need " + minimum)
        }

        function test_selection_and_symbol() {
            for (const color of ["#ffffff", "#101040", "#ffb900", "#8b8b8b"]) {
                verify(look.apply("accent=" + color + "\n"))
                check(field.selectedTextColor, field.selectionColor, 4.5)
                check(Theme.accentText, Theme.accentFill, 3)
                const tint = String(symbol.source).match(/\/t([0-9a-f]{6})\//)
                verify(tint !== null)
                check(Qt.color("#" + tint[1]), Theme.accentFill, 3)
            }
        }

        function test_transparent_ink() {
            verify(look.apply("controls-variant=expressive\nprimary=#101010\nonPrimary=#00ffffff\n"))
            check(Theme.primaryText, Theme.primary, 4.5)
        }

        function test_state_layers_and_plain_labels() {
            verify(look.apply("controls-variant=expressive\nprimary=#767676\nonPrimary=#ffffff\nsecondaryContainer=#767676\nonSecondaryContainer=#ffffff\n"))
            for (const item of [button, tonal]) {
                const label = findChild(item, "label")
                mouseMove(root, 570, 330)
                tryVerify(() => Theme.contrastOf(label.color, item.background.color) >= 4.5)
                mouseMove(item, 10, 10)
                tryVerify(() => item.hovered)
                wait(Theme.fast + 50)
                check(label.color, item.background.color, 4.5)
                mousePress(item, 10, 10)
                wait(Theme.fast + 50)
                check(label.color, item.background.color, 4.5)
                mouseRelease(item, 10, 10)
                compare(label.textFormat, Text.PlainText)
            }
        }
    }
}
