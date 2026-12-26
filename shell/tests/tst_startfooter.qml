// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls
import Vela.Test
import "../qml"

Item {
    id: root
    width: 600
    height: 420

    readonly property var shortcuts: [
        { id: "one", name: "Files", icon: "folder" },
        { id: "two", name: "Documents", icon: "folder" },
        { id: "three", name: "Files", icon: "folder" }
    ]

    TextInput {
        id: search
        width: 270
        height: 32
        focus: true
        Keys.onPressed: event => {
            if (event.key === Qt.Key_Return)
                footer.activate()
            else if (event.key === Qt.Key_Right)
                footer.select(footer.currentIndex + 1)
            else
                return
            event.accepted = !inputMethodComposing
        }
    }
    StartFooter {
        id: footer
        editor: search
        availableWidth: 300
        shortcuts: root.shortcuts
        onOpenMore: id => menu.open(entries(), 30, 50, { keyboard: true, initialCommand: id })
    }
    MenuStack { id: menu; anchors.fill: parent; fallbackFocus: search }
    SignalSpy { id: power; target: footer; signalName: "powerRequested" }
    SignalSpy { id: opened; target: footer; signalName: "openShortcut" }

    TestCase {
        name: "StartFooter"
        when: windowShown
        function init() {
            search.clear()
            search.forceActiveFocus()
            footer.shortcuts = root.shortcuts
            footer.availableWidth = 300
            footer.select(2)
            power.clear()
            opened.clear()
        }
        function cleanup() {
            AccessibleProbe.compose(search, "")
            menu.closeAll(false)
        }
        function test_relocate_and_return() {
            compare(footer.announcement, "Files, button, 3 of 4")
            footer.availableWidth = 100
            compare(footer.shown, 1)
            compare(footer.currentIndex, 1)
            compare(footer.announcement, "More shortcuts, button, 2 of 3")
            footer.availableWidth = 132
            compare(footer.announcement, "Files, button, 3 of 4")
            compare(footer.selectedId, "shortcut:three")
            verify(search.activeFocus)
            keyClick(Qt.Key_J)
            compare(search.text, "j")
            keyClick(Qt.Key_Return)
            compare(opened.count, 1)
            compare(opened.signalArguments[0][0], "three")
            compare(power.count, 0)
        }

        function test_hidden_selection_opens_on_the_original_shortcut() {
            footer.availableWidth = 100
            keyClick(Qt.Key_Return)
            verify(menu.isOpen)
            const panel = menu.panels[0]
            compare(panel.currentIndex, 1)
            compare(panel.visibleEntries[1].text, "Files")
            keyClick(Qt.Key_Return)
            tryCompare(opened, "count", 1)
            compare(opened.signalArguments[0][0], "three")
            compare(power.count, 0)
            tryVerify(() => search.activeFocus)
        }
        function test_never_retarget_after_removal() {
            footer.shortcuts = [root.shortcuts[2], root.shortcuts[1], root.shortcuts[0]]
            compare(footer.currentIndex, 0)
            footer.shortcuts = root.shortcuts.slice(0, 2)
            compare(footer.currentIndex, -1)
            keyClick(Qt.Key_Return)
            compare(power.count, 0)
            compare(opened.count, 0)
        }
        function test_remove_after_dismissal() {
            footer.availableWidth = 100
            keyClick(Qt.Key_Return)
            const panel = menu.panels[0]
            panel.trigger(panel.currentIndex, true)
            verify(!menu.isOpen)
            compare(opened.count, 0)
            footer.shortcuts = root.shortcuts.slice(0, 2)
            wait(20)
            compare(power.count, 0)
            compare(opened.count, 0)
        }
        function test_ime_data() {
            return [{ tag: "shortcut", index: 0 }, { tag: "power", index: 3 }]
        }
        function test_ime(data) {
            footer.select(data.index)
            AccessibleProbe.compose(search, "su")
            verify(search.inputMethodComposing)
            keyClick(Qt.Key_Right)
            compare(footer.currentIndex, data.index)
            AccessibleProbe.compose(search, "sui")
            keyClick(Qt.Key_Return)
            compare(power.count, 0)
            compare(opened.count, 0)
            verify(search.activeFocus)
            AccessibleProbe.compose(search, "", "水")
            verify(!search.inputMethodComposing)
            verify(search.text.includes("水"))
            keyClick(Qt.Key_Return)
            compare(power.count, data.index === 3 ? 1 : 0)
            compare(opened.count, data.index === 3 ? 0 : 1)
        }
    }
}
