// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls
import "../colors.js" as Colors

Item {
    id: root
    width: 400
    height: 400

    MenuStack { id: stack; anchors.fill: parent }
    property var menu
    SignalSpy { id: activated; target: root.menu || null; signalName: "activated" }

    TestCase {
        name: "ExpressiveMenu"
        when: windowShown

        function init() {
            if (!Theme.expressive)
                skip("with expressive controls")
            mouseMove(root, 390, 390)
            stack.open([
                { text: "Open", icon: "document-open" },
                { text: "Show hidden files", checked: true },
                { separator: true },
                { text: "Delete" }
            ], 20, 20)
            root.menu = stack.panels[0]
            activated.clear()
        }

        function cleanup() {
            root.menu = null
            stack.closeAll(false)
        }

        function fills() {
            const list = []
            const walk = item => {
                for (let i = 0; i < item.children.length; ++i) {
                    if (item.children[i].objectName === "rowFill")
                        list.push(item.children[i])
                    walk(item.children[i])
                }
            }
            walk(menu)
            return list
        }

        function test_menu_rows() {
            tryCompare(menu, "opacity", 1, 5000)
            const [open, hidden, del] = fills()
            // At rest: nothing; the checked entry in tertiary container.
            // (a fade from an earlier test's hover may still be ending)
            tryVerify(() => open.color.a === 0, 5000)
            // 4 inside the menu: its corners less that, every row alike
            // (Theme.nested); their own shapes in a menu no rounder than 4.
            compare(open.radius, Theme.nested(Theme.radiusOverlay, 4, Theme.shapeExtraSmall))
            compare(hidden.radius, Theme.nested(Theme.radiusOverlay, 4, Theme.shapeMedium))
            tryVerify(() => Colors.same(hidden.color, Theme.tertiaryContainer), 5000)
            mouseMove(hidden, 30, 16)
            tryVerify(() => Colors.same(hidden.color, Theme.mix(Theme.tertiaryContainer, Theme.tertiaryContainerText, Theme.stateHover)), 5000)
            // The current row: a state layer of on surface.
            mouseMove(open, 30, 16)
            tryVerify(() => Colors.same(open.color, Qt.rgba(Theme.surfaceText.r, Theme.surfaceText.g, Theme.surfaceText.b, Theme.stateHover)), 5000)
            mousePress(open, 30, 16)
            tryVerify(() => Math.abs(open.color.a - Theme.statePressed) < 0.01, 5000)
            mouseRelease(open, 30, 16)
            compare(activated.count, 1)
            compare(activated.signalArguments[0][0], 0)
            compare(activated.signalArguments[0][1], -1)
            verify(del !== undefined)
        }

        function test_menu_keyboard() {
            menu.forceActiveFocus()
            menu.currentIndex = -1
            keyClick(Qt.Key_Down)
            compare(menu.currentIndex, 0)
            keyClick(Qt.Key_Down)
            compare(menu.currentIndex, 1)
            keyClick(Qt.Key_Down)
            compare(menu.currentIndex, 3, "the separator is skipped")
            keyClick(Qt.Key_Return)
            compare(activated.count, 1)
        }
    }
}
