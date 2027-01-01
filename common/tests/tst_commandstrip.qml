// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls
import Vela.Test

Item {
    id: root
    width: 820
    height: 420
    property int edits: 0

    Command { id: refresh; commandId: "refresh"; text: "Refresh" }
    Command { id: edit; commandId: "edit"; text: "Edit title"; onTriggered: ++root.edits }
    Command { id: details; commandId: "details"; text: "Details" }
    CommandStrip {
        id: strip
        menus: menu
        moreLabel: "More actions"
        commands: [refresh, edit, details]
        x: 8
        y: 8
    }
    TextBox { id: other; y: 80 }
    MenuStack { id: menu; anchors.fill: parent }
    TestCase {
        name: "CommandStrip"
        when: windowShown
        function button(key) {
            return findChild(strip, "command:" + key)
        }
        function init() {
            root.edits = 0
            menu.closeAll(false)
            edit.enabled = true
            edit.text = "Edit title"
            strip.commands = [refresh, edit, details]
            strip.width = 700
            other.forceActiveFocus()
            tryCompare(strip, "shown", 3)
        }
        function test_placement() {
            verify(strip.focusCommand("edit"))
            verify(button("edit").activeFocus)
            keyClick(Qt.Key_Return)
            compare(root.edits, 1)
            strip.width = 44
            tryVerify(() => button("more").activeFocus)
            compare(strip.shown, 0)
            compare(strip.currentCommand, "edit")
            compare(AccessibleProbe.state(button("more")).name, "More actions")
            keyClick(Qt.Key_Return)
            tryCompare(menu, "isOpen", true)
            compare(menu.panels[0].currentIndex, 1)
            strip.width = 700
            verify(menu.panels[0].activeFocus)
            keyClick(Qt.Key_Return)
            tryCompare(root, "edits", 2)
            tryVerify(() => button("edit").activeFocus)
            strip.width = 44
            tryVerify(() => button("more").activeFocus)
            strip.width = 700
            tryVerify(() => button("edit").activeFocus)
            compare(root.edits, 2)
        }
        function test_queued_disable_and_relabel() {
            strip.width = 44
            verify(strip.focusCommand("edit"))
            keyClick(Qt.Key_Space)
            tryVerify(() => menu.isOpen)
            const panel = menu.panels[0]
            edit.text = "Modifica titolo"
            compare(panel.visibleEntries[1].text, edit.text)
            const disable = () => { edit.enabled = false }
            menu.closed.connect(disable)
            keyClick(Qt.Key_Return)
            menu.closed.disconnect(disable)
            tryVerify(() => !menu.isOpen)
            wait(20)
            compare(root.edits, 0)
            verify(!strip.focusCommand("edit"))
            strip.openOverflow()
            verify(!menu.panels[0].selectable(menu.panels[0].visibleEntries[1]))
            keyClick(Qt.Key_Escape)
            strip.width = 700
            verify(!button("edit").enabled)
        }
        function test_removed_live_action() {
            strip.width = 44
            verify(strip.focusCommand("edit"))
            keyClick(Qt.Key_Return)
            tryVerify(() => menu.isOpen)
            const remove = () => { strip.commands = [refresh, details] }
            menu.closed.connect(remove)
            keyClick(Qt.Key_Return)
            menu.closed.disconnect(remove)
            wait(20)
            compare(root.edits, 0)
            strip.width = 700
            verify(!strip.focusCommand("edit"))
            tryVerify(() => button("refresh").activeFocus)
        }
        function test_focus_in_editor() {
            other.forceActiveFocus()
            strip.width = 44
            wait(20)
            verify(other.activeFocus)
            strip.width = 700
            wait(20)
            verify(other.activeFocus)
        }
    }
}
