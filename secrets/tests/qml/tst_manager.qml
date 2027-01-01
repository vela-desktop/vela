// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls
import "../../qml" as Secrets

Item {
    QtObject {
        id: fake
        property string state: "ready"
        property bool busy: false
        property bool pending: false
        property string message
        property bool error: false
        property var entries: []
        property var sources: []
        property var calls: []
        signal itemInvalidated(string path)
        function refresh() { calls.push("refresh") }
        function lock() { calls.push("lock") }
        function unlock() { calls.push("unlock") }
        function add(label, account, password) { calls.push(["add", label, account, password === " sample "]) }
        function update(id, password) { calls.push(["update", id, password === "sample"]) }
        function remove(id) { calls.push(["remove", id]) }
        function importFrom(id, password) { calls.push(["import", id, password === "sample"]) }
        function cancel() { calls.push("cancel") }
        function clearMessage() { message = "" }
    }

    Secrets.Main { id: manager; vault: fake }

    Component {
        id: largerHeading
        Binding { property: "font.pixelSize"; value: 32 }
    }

    TestCase {
        name: "SecretsManager"
        when: windowShown

        function ui(name) {
            const item = findChild(manager.contentItem, name)
            verify(!!item, name)
            return item
        }
        function click(name) {
            const item = ui(name)
            verify(item.visible && item.enabled, name)
            mouseClick(item)
        }
        function init() {
            fake.state = "ready"
            fake.busy = false
            fake.pending = false
            fake.error = false
            fake.message = ""
            fake.calls = []
            fake.entries = [
                { id: "1", path: "/one", label: "Browser", account: "alice", service: "local", editable: false },
                { id: "2", path: "/two", label: "<b>Server</b>", account: "bob", service: "example.test", editable: true }
            ]
            fake.sources = [
                { id: "a", name: "Personal", kind: "kwallet" },
                { id: "b", name: "Login", kind: "gnome" }
            ]
            manager.show()
            manager.requestActivate()
            tryCompare(manager, "active", true)
            tryCompare(ui("entries"), "count", 2)
            waitForItemPolished(ui("entries"))
        }
        function cleanup() {
            manager.hide()
            tryCompare(ui("credentialDialog"), "closing", false)
            manager.width = 820
            manager.height = 610
        }

        function test_search_and_display() {
            const search = ui("search")
            verify(!ui("update").visible)
            for (const query of [" server ", "BOB", "Example.test"]) {
                search.text = query
                compare(ui("entries").count, 1)
                compare(manager.entry.id, "2")
                verify(ui("update").visible)
                compare(ui("entryName").text, "<b>Server</b>")
                compare(ui("entryName").textFormat, Text.PlainText)
            }
            search.text = "missing"
            verify(ui("emptyState").visible)
            verify(!ui("remove").visible)
            search.forceActiveFocus()
            keyClick(Qt.Key_Escape)
            compare(ui("entries").count, 2)
            fake.entries = []
            verify(ui("emptyState").visible)
            verify(ui("add").enabled)
        }

        function test_service_state_and_busy() {
            click("lock")
            fake.state = "locked"
            compare(ui("entries").count, 0)
            verify(!ui("search").visible)
            verify(!ui("add").visible)
            waitForItemPolished(ui("emptyState"))
            click("unlock")
            fake.state = "unavailable"
            verify(!ui("unlock").visible)
            waitForItemPolished(ui("refresh").parent)
            click("refresh")
            fake.state = "ready"
            fake.busy = true
            verify(!ui("add").enabled)
            verify(!ui("refresh").enabled)
            verify(!ui("update").enabled)
            click("statusAction")
            compare(fake.calls, ["lock", "unlock", "refresh", "cancel"])
            fake.busy = false
            fake.error = true
            fake.message = "<b>Example</b>"
            compare(ui("message").text, fake.message)
            compare(ui("message").textFormat, Text.PlainText)
            click("statusAction")
            compare(fake.message, "")
        }

        function test_add_form_and_limits() {
            click("add")
            const field = ui("password")
            compare(field.echoMode, TextInput.Password)
            compare(field.passwordMaskDelay, 0)
            verify(field.inputMethodHints & Qt.ImhSensitiveData)
            field.text = " sample "
            ui("name").text = "   "
            verify(!ui("button:apply").enabled)
            ui("name").text = " mailbox "
            ui("account").text = "a".repeat(257)
            verify(!ui("button:apply").enabled)
            ui("account").text = " alice "
            field.text = "a".repeat(4097)
            verify(!ui("button:apply").enabled)
            field.text = " sample "
            verify(ui("button:apply").enabled)
            field.forceActiveFocus()
            keyClick(Qt.Key_Return)
            keyClick(Qt.Key_Return)
            compare(fake.calls, [["add", "mailbox", "alice", true]])
            compare(field.text, "")
            compare(ui("account").text, "")
            compare(ui("name").text, "")
            verify(!field.canUndo)
        }

        function test_change_manual_password() {
            const list = ui("entries")
            list.forceActiveFocus(Qt.TabFocusReason)
            keyClick(Qt.Key_Down)
            compare(manager.entry.id, "2")
            waitForItemPolished(ui("update").parent)
            click("update")
            verify(!ui("button:apply").enabled)
            ui("password").text = "sample"
            keyClick(Qt.Key_Return)
            compare(fake.calls, [["update", "2", true]])
            compare(ui("password").text, "")
        }

        function test_cancel_and_reopen() {
            keyClick(Qt.Key_N, Qt.ControlModifier)
            const field = ui("password")
            verify(ui("name").activeFocus)
            keyClick(Qt.Key_A)
            keyClick(Qt.Key_Return)
            verify(ui("account").activeFocus)
            keyClick(Qt.Key_Return)
            verify(field.activeFocus)
            keyClick(Qt.Key_X)
            compare(field.length, 1)
            compare(field.displayText, field.passwordCharacter)
            keyClick(Qt.Key_Escape)
            compare(field.length, 0)
            tryCompare(ui("credentialDialog"), "visible", false)
            click("add")
            field.forceActiveFocus()
            compare(field.length, 0)
            keyClick(Qt.Key_Z, Qt.ControlModifier)
            compare(field.length, 0)
            verify(!ui("button:apply").enabled)
            compare(fake.calls.length, 0)
        }

        function test_delete_requires_explicit_confirmation() {
            click("remove")
            keyClick(Qt.Key_Return)
            compare(fake.calls.length, 0)
            tryCompare(ui("credentialDialog"), "visible", false)
            click("remove")
            wait(Theme.normal * 2)
            click("button:apply")
            compare(fake.calls, [["remove", "1"]])
        }

        function test_import_requires_source_and_wallet_password() {
            click("import")
            const archives = ui("archives")
            const field = ui("password")
            verify(!field.enabled)
            verify(!ui("button:apply").enabled)
            wait(Theme.normal * 2)
            mouseClick(archives.itemAtIndex(0))
            verify(field.enabled)
            verify(!ui("button:apply").enabled)
            field.text = "discard"
            mouseClick(archives.itemAtIndex(1))
            compare(field.text, "")
            verify(ui("button:apply").enabled)
            field.text = "sample"
            keyClick(Qt.Key_Return)
            compare(fake.calls, [["import", "b", true]])
            compare(field.text, "")
        }

        function test_unprotected_gnome_keyring() {
            click("import")
            wait(Theme.normal * 2)
            mouseClick(ui("archives").itemAtIndex(1))
            verify(ui("button:apply").enabled)
            // The longer keyring hint can move the footer to another row.
            waitForItemPolished(ui("button:apply").parent)
            click("button:apply")
            compare(fake.calls, [["import", "b", false]])
        }

        function test_missing_archive() {
            fake.sources = []
            click("import")
            verify(!ui("password").visible)
            verify(!findChild(manager.contentItem, "button:apply"))
            keyClick(Qt.Key_Return)
            compare(fake.calls.length, 0)
        }

        function test_interruption_data() {
            return ["lock", "unavailable", "hide", "escape", "archive"].map(tag => ({ tag }))
        }
        function test_interruption(data) {
            click(data.tag === "archive" ? "import" : "add")
            if (data.tag === "archive")
                keyClick(Qt.Key_Return)
            const field = ui("password")
            verify(field.enabled)
            field.forceActiveFocus()
            field.text = "sample"
            switch (data.tag) {
            case "lock": fake.state = "locked"; break
            case "unavailable": fake.state = "unavailable"; break
            case "hide": manager.hide(); break
            case "escape": keyClick(Qt.Key_Escape); break
            case "archive": fake.sources = []; break
            }
            compare(field.text, "")
            verify(!field.canUndo)
            compare(fake.calls.length, 0)
            tryCompare(ui("credentialDialog"), "visible", false)
        }

        function test_unrelated_refresh_data() {
            return ["add", "update", "import"].map(tag => ({ tag }))
        }
        function test_unrelated_refresh(data) {
            if (data.tag === "update") {
                ui("entries").currentIndex = 1
                waitForItemPolished(ui("update").parent)
            }
            click(data.tag)
            if (data.tag === "import")
                keyClick(Qt.Key_Return)
            if (data.tag === "add")
                ui("name").text = "mailbox"
            const field = ui("password")
            field.forceActiveFocus()
            field.text = "sample"
            verify(ui("button:apply").enabled)
            fake.itemInvalidated("/one")
            fake.pending = true
            verify(!ui("button:apply").enabled)
            fake.busy = true
            fake.pending = false
            verify(!ui("button:apply").enabled)
            keyClick(Qt.Key_Return)
            fake.entries = [fake.entries[1]]
            fake.sources = fake.sources.slice()
            fake.busy = false
            verify(field.activeFocus)
            compare(field.text, "sample")
            compare(fake.calls.length, 0)
            keyClick(Qt.Key_Return)
            compare(fake.calls.length, 1)
            compare(fake.calls[0][0], data.tag)
            compare(field.text, "")
        }

        function test_invalidate_before_refresh_data() {
            return ["update", "remove"].map(tag => ({ tag }))
        }
        function test_invalidate_before_refresh(data) {
            ui("entries").currentIndex = 1
            waitForItemPolished(ui("update").parent)
            click(data.tag)
            if (data.tag === "update")
                ui("password").text = "sample"
            verify(ui("button:apply").enabled)
            fake.pending = true
            verify(!ui("button:apply").enabled)
            fake.itemInvalidated("/two")
            compare(ui("password").text, "")
            verify(!ui("credentialDialog").target)
            tryCompare(ui("credentialDialog"), "visible", false)
            verify(!ui("remove").enabled)
            verify(!ui("update").enabled)
            compare(fake.calls.length, 0)
        }

        function checkFocus(name, viewport) {
            const item = ui(name)
            tryCompare(item, "activeFocus", true)
            tryVerify(() => {
                const y = item.mapToItem(viewport, 0, 0).y
                return y >= 0 && y + item.height <= viewport.height
            }, 2000, name + " outside viewport")
        }

        function test_focus_in_small_window() {
            manager.width = manager.minimumWidth
            manager.height = manager.minimumHeight
            fake.entries = [
                { id: "1", label: "W".repeat(256), account: "A".repeat(256), service: "W".repeat(256), editable: true }
            ]
            const view = ui("detailsView")
            tryVerify(() => view.contentHeight > view.height)
            ui("entries").forceActiveFocus(Qt.TabFocusReason)
            keyClick(Qt.Key_Tab)
            checkFocus("update", view)
            const previousHeight = view.contentHeight
            createTemporaryObject(largerHeading, manager, { target: ui("entryName") })
            tryVerify(() => view.contentHeight > previousHeight)
            checkFocus("update", view)
            keyClick(Qt.Key_Tab)
            checkFocus("remove", view)
            view.contentY = 0
            keyClick(Qt.Key_Backtab, Qt.ShiftModifier)
            checkFocus("update", view)
            keyClick(Qt.Key_Space)
            const body = ui("dialogBody")
            tryVerify(() => body.contentHeight > body.height)
            checkFocus("password", body)
            const previousBodyHeight = body.contentHeight
            createTemporaryObject(largerHeading, manager, { target: findChild(ui("credentialDialog"), "entryName") })
            tryVerify(() => body.contentHeight > previousBodyHeight)
            checkFocus("password", body)
            keyClick(Qt.Key_Tab)
            checkFocus("button:cancel", manager.contentItem)
            body.contentY = 0
            keyClick(Qt.Key_Backtab, Qt.ShiftModifier)
            checkFocus("password", body)
        }

        function test_replaced_entry_cancels_delete() {
            click("remove")
            fake.entries = [fake.entries[1]]
            verify(!ui("credentialDialog").target)
            tryCompare(ui("credentialDialog"), "visible", false)
            compare(fake.calls.length, 0)
        }
    }
}
