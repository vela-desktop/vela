// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls
import Vela.Test

Item {
    id: root
    width: 730
    height: 420

    TestLook { id: look }
    Dialog {
        id: dialog
        title: "Keep editing"
        TextBox { id: edit; width: parent.width; text: "My draft" }
    }
    MenuStack { id: menu; anchors.fill: parent; z: 1100 }

    TestCase {
        name: "LiveLook"
        when: windowShown
        readonly property string expressive: "controls-variant=expressive\naccent=#bb5844\nfontBody=22\n"
        readonly property string standard: "accent=#5855bb\nfontBody=15\n"

        function cleanup() {
            menu.closeAll(false)
            dialog.close()
            tryCompare(dialog, "visible", false, 3000)
            verify(look.apply(""))
        }

        function test_open_menu_measures_the_new_font() {
            verify(look.apply(standard))
            menu.open([{ text: "Choose a destination", action: () => {} }], 10, 10)
            const panel = menu.panels[0]
            const natural = panel.contentWidth
            verify(look.apply(expressive))
            compare(menu.panels[0], panel)
            verify(panel.contentWidth > natural)
            verify(look.apply(standard))
            compare(panel.contentWidth, natural)
        }

        function test_dialog_and_menu() {
            dialog.open()
            edit.forceActiveFocus()
            edit.select(3, 8)
            const start = Style.generation
            verify(look.apply(expressive))
            compare(Style.generation, start + 1)
            compare(edit.selectedText, "draft")
            verify(edit.activeFocus)
            compare(edit.font.pixelSize, 22)
            compare(Theme.accent, "#bb5844")
            verify(dialog.expressive)
            verify(edit.expressive)
            edit.deselect()
            AccessibleProbe.compose(edit, "ネ")
            verify(edit.inputMethodComposing)
            verify(look.apply(standard))
            compare(edit.preeditText, "ネ")
            compare(edit.font.pixelSize, 15)
            verify(edit.activeFocus)
            AccessibleProbe.compose(edit, "")
            menu.open([{ text: "Choose", action: () => {} }], 10, 10)
            keyClick(Qt.Key_Down)
            const panel = menu.panels[0]
            compare(panel.currentIndex, 0)
            verify(!panel.expressive)
            for (const tokens of [expressive, "schema-version=500\n", standard]) {
                const before = Style.generation
                verify(look.apply(tokens))
                compare(Style.generation, before + (tokens.startsWith("schema") ? 0 : 1))
                compare(panel, menu.panels[0])
                compare(panel.currentIndex, 0)
                compare(panel.expressive, tokens !== standard)
                compare(dialog.expressive, panel.expressive)
                compare(Theme.accent, panel.expressive ? "#bb5844" : "#5855bb")
                verify(panel.activeFocus)
            }
            keyClick(Qt.Key_Escape)
            tryVerify(() => edit.activeFocus)
            compare(edit.text, "My draft")
            keyClick(Qt.Key_Tab)
            verify(findChild(dialog, "button:ok").activeFocus)
        }
    }
}
