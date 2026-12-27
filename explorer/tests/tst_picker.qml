// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Files.Backend
import "../qml" as Files

// Deliver visits explicitly so input can land on either side of the
// worker reply. The window, the file model and the views are real.
Item {
    width: 900
    height: 600

    Component {
        id: windowComponent
        Files.PickerWindow {
            locations: Places
            picker: QtObject {
                property var options: ({ method: "SaveFile", choices: [], filters: [], names: [], app: "", accept: "", title: "" })
                readonly property FolderModel folder: FolderModel { path: TestFolder }
                property string name: ""
                property string error: ""
                property int filter: -1
                property bool visiting: false
                readonly property bool busy: visiting
                property bool editable: false
                signal entered(string path)
                signal confirmReplace(string path)
                signal subfolders(string base, var names)
                function go(path) { visiting = true }
                function cancelVisit() { visiting = false }
                function writable(value) { editable = value }
                function cancel() {}
                function finish() {
                    visiting = false
                    entered(folder.path)
                }
            }
        }
    }

    TestCase {
        name: "FilesPickerWindow"
        when: windowShown
        property var win
        property var page
        property var picker

        function init() {
            win = createTemporaryObject(windowComponent, null)
            verify(win)
            picker = win.picker
            win.show()
            win.requestActivate()
            tryVerify(() => win.active)
            page = findChild(win.contentItem, "pickerPage")
            verify(page)
            tryCompare(picker.folder, "count", 300)
            tryCompare(picker.folder, "loading", false)
            waitForPolish(win.contentItem)
        }

        function test_typing_during_navigation_data() {
            return [{ tag: "initial", initial: true }, { tag: "address", initial: false }]
        }
        function test_typing_during_navigation(data) {
            if (!data.initial) picker.finish()
            picker.go(TestFolder)
            const field = findChild(win.contentItem, "pickerName")
            field.forceActiveFocus()
            keyClick(Qt.Key_A)
            compare(picker.name, "a")
            picker.finish()
            keyClick(Qt.Key_B)
            compare(picker.name, "ab")
            verify(field.activeFocus)
        }

        function test_another_edit_data() {
            return [{ tag: "location", search: false }, { tag: "search", search: true }]
        }
        function test_another_edit(data) {
            picker.finish()
            picker.go(TestFolder)
            if (data.search) page.focusSearch()
            else page.focusAddress()
            keyClick(Qt.Key_A)
            if (picker.visiting) picker.finish()
            keyClick(Qt.Key_B)
            const field = findChild(win.contentItem, data.search ? "searchInput" : "addressEditor")
            compare(field.text, "ab")
            verify(field.activeFocus)
        }

        function test_in_flight_selection() {
            picker.finish()
            picker.go(TestFolder)
            const view = page.activeView.viewport
            mouseClick(view, 96, 16, Qt.LeftButton)
            compare(picker.folder.selectionCount, 0)
            verify(page.canNavigate)
            picker.finish()
            mouseClick(view, 96, 16, Qt.LeftButton)
            compare(picker.folder.selectionCount, 1)
        }

        function test_reveal_data() {
            return [{ tag: "details", mode: "details" }, { tag: "icons", mode: "medium" }]
        }
        function test_reveal(data) {
            picker.finish()
            page.viewMode = data.mode
            waitForPolish(win.contentItem)
            const view = page.activeView.viewport
            const last = picker.folder.count - 1
            picker.folder.selectPath(picker.folder.pathAt(last))
            tryVerify(() => {
                const row = view.itemAtIndex(last)
                return row && row.y >= view.contentY && row.y + row.height <= view.contentY + view.height + 1
            })
        }

        function test_write_grant() {
            picker.options = ({ method: "OpenFile", choices: [], filters: [], names: [], app: "", accept: "", title: "" })
            picker.finish()
            const grant = findChild(win.contentItem, "allowEditing")
            verify(grant.visible)
            verify(!grant.checked && !picker.editable)
            mouseClick(grant)
            verify(grant.checked && picker.editable)
            grant.forceActiveFocus()
            keyClick(Qt.Key_Space)
            verify(!grant.checked && !picker.editable)
        }
    }
}
