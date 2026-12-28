// SPDX-FileCopyrightText: 2026 Vela contributors
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest

Item {
    TestCase {
        name: "DesktopProperties"
        when: windowShown

        function test_rename_after_permission_refusal_data() {
            return [{ tag: "read-only" }, { tag: "permissions", mode: 0o750 },
                    { tag: "updated-target", link: true },
                    { tag: "replaced-name", replacement: "name" },
                    { tag: "replaced-target", link: true, replacement: "target" }]
        }

        function propertiesDialog() {
            // Exercise the same form as a standalone window and in the
            // toolkit shell, where DialogWindow supplies its required host.
            const form = Qt.resolvedUrl("../qml/PropertiesDialog.qml")
            const host = Qt.createComponent("../qml/DialogWindow.qml")
            if (host.status === Component.Ready)
                return createTemporaryObject(host, this, { form }).dialog()
            return createTemporaryObject(Qt.createComponent(form), this)
        }

        function test_concurrent_write_refreshes_the_form() {
            const dialog = propertiesDialog()
            verify(dialog)
            Properties.attempts = []
            Properties.mode = 0o700
            Properties.replacement = "write"
            Properties.target = ""
            dialog.load(["/old"])
            const first = dialog.info.token
            dialog.newName = "new"
            dialog.readOnly = true
            verify(!dialog.apply())
            const fresh = dialog.info.token
            verify(fresh !== first)
            compare(dialog.newName, "old")
            verify(dialog.readOnly)
            compare(dialog.permissions, 0o500)
            verify(!dialog.changed)
            verify(dialog.error !== "")
            dialog.readOnly = false
            verify(dialog.apply())
            compare(Properties.attempts[1], { id: fresh, readOnly: 0, permissions: -1 })
            compare(Properties.mode, 0o700)
        }

        function test_rename_after_permission_refusal(row) {
            const dialog = propertiesDialog()
            verify(dialog)
            Properties.attempts = []
            Properties.mode = 0o700
            Properties.replacement = row.replacement || ""
            Properties.target = row.link ? "initial" : ""
            dialog.load(["/old"])
            const first = dialog.info.token
            // A previous permission change can have updated a symlink's
            // target key since the dialog was first loaded.
            if (row.link) Properties.target = "target"
            dialog.newName = "new"
            if (row.mode) dialog.permissions = row.mode
            else dialog.readOnly = true
            verify(!dialog.apply())
            compare(dialog.paths, ["/new"])
            compare(dialog.newName, "new")
            verify(dialog.error !== "")
            const retry = dialog.info.token
            verify(retry !== first)
            compare(dialog.changed, !row.replacement)
            verify(dialog.apply())
            compare(Properties.attempts.length, row.replacement ? 1 : 2)
            if (!row.replacement) {
                compare(Properties.attempts[1], { id: retry, readOnly: row.mode ? -1 : 1, permissions: row.mode || -1 })
                compare(Properties.mode, row.mode || 0o500)
            }
            verify(!dialog.changed)
            compare(dialog.error, "")
        }
    }
}
