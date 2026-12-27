// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import "../qml"

// A file's menu (TabPage.qml) acts on the files it was opened on: a copy that
// ends, or a new file, takes the selection while the menu is open.
Item {
    id: root
    width: 900
    height: 600

    QtObject {
        id: win
        property bool showHidden: false
        property int navWidth: 200
        property int colDateWidth: 160
        property int colTypeWidth: 170
        property int colSizeWidth: 100
        property int colPathWidth: 260
        property int paneWidth: 280
        property string pane: ""
        property var confirmed: null
        property string question: ""
        function viewModeFor(location) { return "details" }
        function confirm(title, text, yes, action) { question = title; confirmed = action }
    }
    QtObject {
        id: menu
        property var entries: []
        function open(items, x, y, options) { entries = items }
    }
    TabPage { id: page; anchors.fill: parent; win: win; menus: menu }
    SignalSpy { id: asked; target: Ops; signalName: "asked" }

    TestCase {
        name: "FilesTabMenus"
        when: windowShown

        readonly property string first: TestFolder + "/file-000.txt"
        readonly property string second: TestFolder + "/file-001.txt"

        function init() {
            Places.trash = "trash:"
            page.navigate(TestFolder)
            tryVerify(() => page.model !== null && page.model.count === 300, 5000)
            page.model.select(page.model.indexOf(first))
            win.confirmed = null
            menu.entries = []
            asked.clear()
        }
        function cleanup() { Places.trash = "trash:" }

        function entry(text) {
            return page.itemEntries(page.model.selectedPaths()).find(e => e.text === text)
        }
        // As a paste or an extraction that ends (TabPage's onCreated).
        function anotherFileAppears() {
            Ops.created(second, false)
            compare(page.model.selectedPaths(), [second])
        }

        function test_touch_hold_keeps_the_whole_selection() {
            const fill = findChild(page, "rowFill")
            verify(fill)
            const row = fill.parent.index
            page.model.selectRows([row, row + 1, row + 2], false)
            const selected = page.model.selectedPaths()
            compare(selected.length, 3)
            const f = touchEvent(fill)
            f.press(0, fill, 60, 16).commit()
            wait(600)
            compare(menu.entries.length, 0)
            f.release(0, fill, 60, 16).commit()
            compare(page.model.selectedPaths(), selected)
            menu.entries.find(e => e.text === "&Open").action()
            compare(asked.count, 1)
            compare(asked.signalArguments[0][1], selected)
        }

        function test_open_keeps_its_file() {
            const open = entry("&Open")
            anotherFileAppears()
            open.action()
            compare(asked.count, 1)
            compare(asked.signalArguments[0][0], "open")
            compare(asked.signalArguments[0][1], [first])
        }

        function test_open_from_the_keyboard_takes_the_selection() {
            anotherFileAppears()
            page.openSelection()
            compare(asked.signalArguments[0][1], [second])
        }

        function test_open_leaves_out_what_is_gone() {
            page.openItems([TestFolder + "/gone.txt"])
            compare(asked.count, 0)
            page.openItems([TestFolder + "/gone.txt", first])
            compare(asked.signalArguments[0][1], [first])
        }

        function test_delete_permanently_keeps_its_file() {
            Places.trash = TestFolder
            verify(page.isTrash)
            const remove = entry("&Delete permanently")
            page.model.select(page.model.indexOf(second))
            remove.action()
            verify(win.question.indexOf("file-000.txt") >= 0, win.question)
            compare(asked.count, 0, "only after the answer")
            page.model.select(page.model.indexOf(second))
            win.confirmed()
            compare(asked.signalArguments[0][0], "delete")
            compare(asked.signalArguments[0][1], [first])
        }
    }
}
