// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound

import QtQuick
import QtTest
import Vela.Controls
import Vela.Test

Item {
    id: root
    width: 380
    height: 300
    property var places: []
    property string selected
    property var visits: []
    TextInput { id: editor; y: 180; width: 210; height: 32 }
    NavigationPane {
        id: pane
        width: 204
        height: 110
        Repeater {
            model: root.places
            delegate: NavigationRow {
                required property string modelData
                objectName: "entry:" + modelData
                pane: root.paneOwner
                destination: modelData
                text: "My documents <b>label</b>"
                icon.name: "folder"
                selected: root.selected === modelData
                trailing: Icon { name: "window-pin"; size: 14 }
                onActivated: {
                    root.visits = root.visits.concat(destination)
                    root.selected = destination
                }
            }
        }
    }
    readonly property alias paneOwner: pane

    TestCase {
        name: "NavigationPane"
        when: windowShown
        function row(key) { return findChild(root, "entry:" + key) }
        function init() {
            editor.forceActiveFocus()
            root.places = ["a", "b", "c", "d", "e"]
            root.selected = "b"
            root.visits = []
            tryVerify(() => row("b") !== null && row("e").y > pane.height)
        }
        function test_accessible_and_clipped() {
            const item = row("b")
            const state = AccessibleProbe.state(item)
            compare(state.name, item.text)
            compare(state.role, Accessible.ListItem)
            verify(state.selected)
            const label = findChild(item, "label")
            compare(label.textFormat, Text.PlainText)
            verify(label.truncated)
            verify(AccessibleProbe.press(row("a")))
            compare(root.visits, ["a"])
        }
        function test_keyboard_reorder() {
            row("b").forceActiveFocus(Qt.TabFocusReason)
            root.places = ["d", "a", "c", "e", "b"]
            tryVerify(() => row("b")?.activeFocus)
            verify(row("b").selected)
            tryVerify(() => row("b").mapToItem(pane, 0, row("b").height).y <= pane.height)
            keyClick(Qt.Key_Up)
            verify(row("e").activeFocus)
            keyClick(Qt.Key_Space)
            keyClick(Qt.Key_Home)
            verify(row("d").activeFocus)
            keyClick(Qt.Key_Return)
            keyClick(Qt.Key_End)
            keyClick(Qt.Key_Enter)
            compare(root.visits, ["e", "d", "b"])
        }
        function test_remove_and_do_not_steal_focus() {
            row("c").forceActiveFocus(Qt.TabFocusReason)
            root.places = ["a", "b", "e"]
            tryVerify(() => row("b").activeFocus)
            editor.forceActiveFocus()
            root.places = ["e", "b", "a"]
            wait(30)
            verify(editor.activeFocus)
            compare(root.visits, [])
        }
        function test_replaced_while_pressed() {
            const item = row("a")
            mousePress(item, 10, 12)
            item.destination = "other"
            mouseRelease(item, 10, 12)
            compare(root.visits, [])
        }
    }
}
