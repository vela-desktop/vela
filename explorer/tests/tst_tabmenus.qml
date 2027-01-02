// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import "../qml"
import Vela.Controls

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
        property int paneWidth: 280
        property int colDateWidth: 160
        property int colTypeWidth: 170
        property int colSizeWidth: 100
        property int colPathWidth: 260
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
    // Also cross the signal boundary used by the shell and NavPane.
    signal openRequested(var entries)
    onOpenRequested: entries => stack.open(entries, 10, 10, { keyboard: true })
    MenuStack { id: stack; anchors.fill: parent }
    SignalSpy { id: asked; target: Ops; signalName: "asked" }
    SignalSpy { id: favorites; target: Places; signalName: "favoritesRequested" }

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
        function cleanup() {
            stack.closeAll(false)
            Languages.italian(false)
            Places.trash = "trash:"
        }

        function entry(text) {
            return page.itemEntries(page.model.selectedPaths()).find(e => e.text === text)
        }
        // As a paste or an extraction that ends (TabPage's onCreated).
        function anotherFileAppears() {
            Ops.arrive(second, false, page.model.expectArrival())
            tryVerify(() => page.model.selectedPaths()[0] === second)
        }

        function test_open_submenu_switches_language_and_keeps_its_file_data() {
            return [{ tag: "direct" }, { tag: "viaSignal" }]
        }

        function test_open_submenu_switches_language_and_keeps_its_file(data) {
            const entries = page.itemEntries(page.model.selectedPaths())
            if (data.tag === "direct")
                stack.open(entries, 10, 10, { keyboard: true })
            else
                root.openRequested(entries)
            const menu = stack.panels[0]
            const index = menu.visibleEntries.findIndex(e => e.key === "file.openWith")
            verify(index >= 0)
            menu.currentIndex = index
            keyClick(Qt.Key_Right)
            compare(stack.panels.length, 2)
            const submenu = stack.panels[1]
            const parent = findChild(menu, "menuRow:" + index)
            const item = findChild(submenu, "menuRow:0")
            compare(parent.Accessible.name, "Open with")
            compare(item.Accessible.name, "Choose another app")
            compare(menu.accessKey(menu.visibleEntries[index]), "w")
            page.model.select(page.model.indexOf(second))
            verify(Languages.italian(true))
            compare(parent.Accessible.name, "Apri con")
            compare(item.Accessible.name, "Scegli un'altra app")
            compare(menu.accessKey(menu.visibleEntries[index]), "c")
            compare(submenu.accessKey(submenu.visibleEntries[0]), "s")
            keyClick(Qt.Key_C)
            verify(stack.isOpen)
            keyClick(Qt.Key_S)
            tryCompare(asked, "count", 1)
            compare(asked.signalArguments[0][0], "choose")
            compare(asked.signalArguments[0][1], [first])
        }

        function test_undo_never_pops_a_newer_operation_data() {
            return [{ tag: "unchanged" }, { tag: "inMenu" }, { tag: "queued" }]
        }

        function test_undo_never_pops_a_newer_operation(data) {
            Ops.undoToken = "first"
            stack.open(page.backgroundEntries(), 10, 10, { keyboard: true })
            const menu = stack.panels[0]
            const index = menu.visibleEntries.findIndex(e => e.key === "folder.undo")
            verify(index >= 0)
            if (data.tag === "inMenu")
                Ops.undoToken = "second"
            menu.trigger(index, false)
            if (data.tag === "queued")
                Ops.undoToken = "second"
            wait(20)
            compare(asked.count, data.tag === "unchanged" ? 1 : 0)
            if (asked.count)
                compare(asked.signalArguments[0][1], ["first"])
            stack.closeAll(false)
            page.focusView()
            Ops.undoToken = "latest"
            keyClick(Qt.Key_Z, Qt.ControlModifier)
            compare(asked.signalArguments[asked.count - 1][1], ["latest"])
        }

        function test_touch_hold_keeps_the_whole_selection_data() {
            return [{ tag: "top", row: 0 }, { tag: "scrolled", row: 120 }]
        }

        function test_touch_hold_keeps_the_whole_selection(data) {
            // The first row found by name can be cached outside the viewport.
            // Press the middle of a visible row and release at the same point.
            const view = findChild(page, "folderContent").item
            const list = view.viewport
            const row = data.row
            tryCompare(page.model, "loading", false)
            page.model.selectRows([row, row + 1, row + 2], false)
            const selected = page.model.selectedPaths()
            compare(selected.length, 3)
            list.positionViewAtIndex(row, ListView.Beginning)
            waitForPolish(list)
            const y = view.rowHeight / 2
            tryVerify(() => list.indexAt(list.contentX + 64, list.contentY + y) === row)
            const f = touchEvent(list)
            f.press(0, list, 64, y).commit()
            wait(600)
            compare(menu.entries.length, 0)
            f.release(0, list, 64, y).commit()
            compare(page.model.selectedPaths(), selected)
            const open = menu.entries.find(e => e.key === "file.open")
            verify(open, "A long press on the selection should offer Open")
            open.action()
            compare(asked.count, 1)
            compare(asked.signalArguments[0][0], "open")
            compare(asked.signalArguments[0][1], selected)
        }

        function test_favorites_use_one_request_for_the_original_selection() {
            page.model.selectRows(Array.from({ length: 100 }, (_, i) => i), false)
            const selected = page.model.selectedPaths()
            compare(selected.length, 100)
            const favorite = page.itemEntries(selected).find(e => e.key === "file.favorite")
            verify(favorite)
            favorites.clear()
            page.model.select(110)
            favorite.action()
            compare(favorites.count, 1)
            compare(favorites.signalArguments[0][0], selected)
            compare(favorites.signalArguments[0][1], true)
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

        function test_empty_trash_confirms_before_dispatch() {
            page.askEmptyTrash()
            tryVerify(() => !!win.confirmed)
            compare(asked.count, 0)
            win.confirmed()
            compare(asked.count, 1)
            compare(asked.signalArguments[0][0], "delete")
            compare(asked.signalArguments[0][1].length, 1)
            verify(asked.signalArguments[0][1][0].endsWith("/Trash/files/sample"))
        }

        function test_replaced_before_confirmation_data() {
            return [{ tag: "menu" }, { tag: "confirmation" }]
        }

        function test_replaced_before_confirmation(data) {
            Places.trash = TestFolder
            const path = TestFolder + "/file-007.txt"
            page.model.reload()
            tryVerify(() => !page.model.loading)
            page.model.select(page.model.indexOf(path))
            const item = entry("&Delete permanently")
            if (data.tag === "menu") {
                verify(Ops.replaceFixture())
                page.model.reload()
                tryVerify(() => !page.model.loading)
                compare(page.model.selectionCount, 0)
            }
            item.action()
            if (data.tag === "confirmation")
                verify(Ops.replaceFixture())
            verify(win.confirmed)
            win.confirmed()
            compare(asked.count, 0)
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
