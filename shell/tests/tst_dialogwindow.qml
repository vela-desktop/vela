// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import "../qml"

TestCase {
    name: "DialogWindow"
    when: windowShown

    Component {
        id: fixture
        DialogWindow {
            // Like the shell panels, these are independent top levels.
            transientParent: null
            form: Qt.resolvedUrl("FakeDialogForm.qml")
        }
    }

    function test_first_request_and_reopen() {
        const window = createTemporaryObject(fixture, this)
        verify(window)
        verify(!window.visible)
        compare(window.width, 0)
        compare(window.height, 0)
        const form = window.dialog()
        verify(form)
        compare(form.host, window)
        // The size for layer placement is known even before mapping.
        compare(window.width, 424)
        compare(window.height, 236)
        verify(!window.visible)
        window.width = 530
        window.height = 300
        window.reveal()
        compare(window.width, 424)
        compare(window.height, 236)
        tryCompare(window, "active", true)
        form.height = 270
        compare(window.height, 270)
        const other = createTemporaryObject(fixture, this)
        other.dialog()
        other.show()
        other.requestActivate()
        tryCompare(other, "active", true)
        tryCompare(window, "active", false)
        tryCompare(form, "deactivations", 1)
        window.hide()
        compare(window.dialog(), form)
    }
}
