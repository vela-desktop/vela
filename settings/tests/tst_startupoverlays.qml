// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls
import "../qml"

Item {
    id: root
    Component { id: window; Main {} }

    TestCase {
        name: "SettingsStartupOverlays"
        when: windowShown

        function open(page, needed) {
            Prefs.secretBackendChoiceNeeded = needed
            Router.initialPage = page
            const app = createTemporaryObject(window, root)
            verify(app !== null)
            app.show()
            tryVerify(() => app.visible)
            return app
        }
        function cleanup() {
            Prefs.secretBackendChoiceNeeded = false
            Prefs.secretBackend = ""
            Router.initialPage = "home"
        }
        function test_login_and_forwarded_requests() {
            const app = open("credential-setup", true)
            const dialog = findChild(app.contentItem, "credentialSetupDialog")
            verify(dialog && dialog.current)
            dialog.accept()
            verify(dialog.current)
            compare(Prefs.secretBackend, "")
            dialog.close("cancel")
            tryVerify(() => !dialog.visible)
            compare(Prefs.secretBackend, "")

            Router.pageRequested("credential-setup")
            tryVerify(() => dialog.current)
            compare(findChild(app.contentItem, "credentialSetupDialog"), dialog)
            const button = findChild(dialog, "button:kwallet")
            tryVerify(() => button.visible && button.enabled)
            mouseClick(button)
            tryCompare(Prefs, "secretBackend", "kwallet")
            tryVerify(() => !dialog.visible)
            Prefs.secretBackendChoiceNeeded = false
            Router.pageRequested("credential-setup")
            verify(!dialog.visible)
        }
        function test_first_request_after_opening() {
            const app = open("home", false)
            compare(findChild(app.contentItem, "credentialSetupDialog"), null)
            Router.pageRequested("credential-setup")
            compare(findChild(app.contentItem, "credentialSetupDialog"), null)
            Prefs.secretBackendChoiceNeeded = true
            Router.pageRequested("credential-setup")
            const dialog = findChild(app.contentItem, "credentialSetupDialog")
            verify(dialog && dialog.current)
            compare(Prefs.secretBackend, "")
            // A reload can remove the need for a choice while the dialog is open.
            Prefs.secretBackendChoiceNeeded = false
            tryVerify(() => !dialog.visible)
            compare(Prefs.secretBackend, "")
        }
        function test_modal_navigation() {
            const app = open("home", false)
            const home = findChild(app.contentItem, "navigation:home")
            verify(home && home.visible && home.enabled)
            app.offerUndo("Pending", () => fail("Unexpected undo"))
            const undo = findChild(app.contentItem, "undoButton")
            tryVerify(() => undo && undo.visible && undo.enabled)
            home.forceActiveFocus(Qt.TabFocusReason)
            tryVerify(() => home.activeFocus)
            Prefs.secretBackendChoiceNeeded = true
            Router.pageRequested("credential-setup")
            const dialog = findChild(app.contentItem, "credentialSetupDialog")
            verify(dialog && dialog.current)
            compare(app.current, "system")
            verify(!undo.enabled)
            home.Accessible.pressAction()
            compare(app.current, "system")
            const panel = findChild(dialog, "dialogPanel")
            tryVerify(() => panel.activeFocus)
            waitForRendering(panel, 500)
            keyClick(Qt.Key_Escape)
            tryVerify(() => !dialog.visible)
            tryVerify(() => home.enabled && home.activeFocus && undo.enabled)
            home.Accessible.pressAction()
            compare(app.current, "home")
            compare(Prefs.secretBackend, "")
        }
        function test_first_undo_and_replacement() {
            const app = open("home", false)
            compare(findChild(app.contentItem, "undoButton"), null)
            const calls = []
            app.offerUndo("First", () => calls.push(1))
            const undo = findChild(app.contentItem, "undoButton")
            tryVerify(() => undo && undo.visible && undo.width > 0)
            app.navigate("system")
            app.offerUndo("Second", () => calls.push(2))
            compare(findChild(app.contentItem, "undoButton"), undo)
            undo.forceActiveFocus(Qt.TabFocusReason)
            tryVerify(() => undo.activeFocus)
            mouseClick(undo)
            tryCompare(calls, "length", 1)
            compare(calls, [2])
        }
    }
}
