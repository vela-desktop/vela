// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import "../qml" as Files

// Each action starts on a new tab in a real window. The other tab
// lets us check that a pending dialog blocks window shortcuts.
TestCase {
    Component { id: windowComponent; Files.Main {} }
    readonly property SignalSpy asked: SignalSpy { target: Ops; signalName: "asked" }
    readonly property SignalSpy answers: SignalSpy { target: Ops; signalName: "resolved" }
    when: windowShown
    property var win

    function init() {
        win = createTemporaryObject(windowComponent, null)
        verify(win)
        win.show()
        win.requestActivate()
        tryVerify(() => win.active)
        win.newTab(TestFolder, "")
        win.current.navigate(TestFolder + "/..")
        win.current.focusView()
        verify(!findChild(win, "fileConflict"))
        asked.clear()
        answers.clear()
    }
}
