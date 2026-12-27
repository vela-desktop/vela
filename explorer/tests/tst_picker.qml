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
                property int cancellations: 0
                property int volumes: 0
                property var answers: []
                function openVolume(volume) { ++volumes }
                function answer(index, option) { answers = answers.concat([[index, option]]) }
                signal entered(string path)
                signal confirmReplace(string path)
                signal subfolders(string base, var names)
                function go(path) { visiting = true }
                function cancelVisit() { visiting = false }
                function writable(value) { editable = value }
                function cancel() { ++cancellations }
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

        function test_new_folder_keeps_its_destination() {
            const place = findChild(page, "place:/home/ada/Documents")
            verify(place && place.enabled)
            const volume = findChild(page, "place:")
            verify(volume && volume.enabled)
            win.newFolder()
            tryVerify(() => page.blocked)
            volume.Accessible.pressAction()
            compare(picker.volumes, 0)
            place.Accessible.pressAction()
            verify(!picker.visiting)
            page.navigate("/home/ada/Documents")
            verify(!picker.visiting)
            keyClick(Qt.Key_Escape)
            tryVerify(() => !page.blocked)
            volume.Accessible.pressAction()
            compare(picker.volumes, 1)
            place.Accessible.pressAction()
            verify(picker.visiting)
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

        function test_modal_grant_and_choices() {
            picker.options = ({ method: "OpenFile", names: [], app: "", accept: "", title: "",
                choices: [{ label: "Preview", toggle: true, initial: 0, items: [] },
                          { label: "Encoding", toggle: false, initial: 0, items: ["Auto", "Unicode"] }],
                filters: [{name: "All"}, {name: "Documents"}] })
            picker.filter = 0
            picker.finish()
            const grant = findChild(win.contentItem, "allowEditing")
            const cancel = findChild(win.contentItem, "cancelFile")
            win.newFolder()
            tryVerify(() => page.blocked)
            grant.Accessible.toggleAction()
            verify(!picker.editable && !grant.checked)
            verify(!cancel.enabled)
            compare(picker.cancellations, 0)
            keyClick(Qt.Key_Escape)
            tryVerify(() => !page.blocked)
            const filter = findChild(win.contentItem, "pickerFilter")
            filter.popup.open()
            tryVerify(() => filter.popup.visible && page.blocked)
            verify(filter.enabled)
            grant.Accessible.toggleAction()
            verify(!picker.editable && !grant.checked)
            filter.popup.close()
            tryVerify(() => !page.blocked)

            const more = findChild(win.contentItem, "pickerOptions")
            mouseClick(more)
            tryVerify(() => page.blocked)
            grant.Accessible.toggleAction()
            verify(!picker.editable && !grant.checked)
            verify(!more.enabled && !filter.enabled && !cancel.enabled)
            const toggle = findChild(win.contentItem, "toggleOption:0")
            const choice = findChild(win.contentItem, "choiceOption:1")
            tryVerify(() => choice.visible && choice.enabled && toggle.enabled)
            choice.popup.open()
            tryVerify(() => choice.popup.visible)
            verify(choice.enabled)
            toggle.Accessible.toggleAction()
            compare(picker.answers, [])
            choice.popup.close()
            tryVerify(() => toggle.enabled)
            toggle.Accessible.toggleAction()
            compare(picker.answers, [[0, 1]])
            keyClick(Qt.Key_Escape)
            toggle.Accessible.toggleAction()
            compare(picker.answers, [[0, 1]])
            tryVerify(() => !page.blocked)
            grant.Accessible.toggleAction()
            verify(picker.editable && grant.checked)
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
