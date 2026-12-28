// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import "../qml" as Files

// Each row starts with a new Files window. Two tabs show the same
// 300 files so the tests can distinguish a tab from its location.
TestCase {
    Component { id: windowComponent; Files.Main {} }
    readonly property SignalSpy asked: SignalSpy { target: Ops; signalName: "asked" }
    when: windowShown
    property var win
    property var a
    property var b
    property var c
    readonly property string directory: TestFolder + "/.."

    function init() {
        win = createTemporaryObject(windowComponent, null)
        verify(win)
        win.show()
        win.requestActivate()
        tryVerify(() => win.active)
        a = win.current
        win.newTab(directory, "")
        b = win.current
        win.newTab(TestFolder, "")
        c = win.current
        asked.clear()
        Ops.launchOK = true
        waitForPolish(win.contentItem)
    }

    function cleanup() { Ops.jobs = [] }
}
