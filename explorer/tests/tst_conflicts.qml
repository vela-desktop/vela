// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls
import "../qml" as Files

// Exercise the real window's shortcuts and the synchronous second question
// from FileOps.resolveConflict. The test service never copies a file.
Item {
    id: root
    width: 800
    height: 600

    Component { id: windowComponent; Files.Main {} }
    SignalSpy { id: answers; target: Ops; signalName: "resolved" }

    TestCase {
        name: "FilesConflicts"
        when: windowShown
        property var win
        property var prompt

        function init() {
            win = createTemporaryObject(windowComponent, null)
            verify(win)
            win.show()
            win.requestActivate()
            tryVerify(() => win.active)
            win.newTab(TestFolder, "")
            win.current.navigate(TestFolder + "/..")
            win.current.focusView()
            prompt = findChild(win, "fileConflict")
            verify(prompt)
            answers.clear()
        }

        function blocked() {
            const page = win.current
            const location = page.location
            Navigation.backRequested(win)
            keyClick(Qt.Key_Left, Qt.AltModifier)
            keyClick(Qt.Key_Tab, Qt.ControlModifier)
            keyClick(Qt.Key_W, Qt.ControlModifier)
            compare(win.current, page)
            compare(win.tabs.length, 2)
            compare(page.location, location)
            verify(win.inputBlocked)
        }

        function test_next_question_data() {
            return [{ tag: "keyboard", accessible: false }, { tag: "assistive", accessible: true }]
        }

        function test_next_question(data) {
            Ops.conflict(1, "first.txt", TestFolder)
            verify(prompt.current && prompt.text.includes("first.txt"))
            blocked()
            if (data.accessible)
                verify(Ops.press(findChild(prompt, "button:replace")))
            else
                keyPress(Qt.Key_Return)
            tryCompare(answers, "count", 1)
            compare(answers.signalArguments[0][0], "replace")
            verify(prompt.visible && !prompt.closing && prompt.text.includes("second.txt"))
            Ops.repeatEnter(win)
            keyRelease(Qt.Key_Return)
            compare(answers.count, 1)
            blocked()
            keyClick(Qt.Key_Escape)
            compare(answers.count, 2)
            compare(answers.signalArguments[1][0], "cancel")
            verify(prompt.closing)
            blocked()
            tryCompare(prompt, "visible", false, 3000)
            verify(!win.inputBlocked)
            tryVerify(() => win.current.viewFocused)
            keyClick(Qt.Key_Tab, Qt.ControlModifier)
            compare(win.currentIndex, 0)
        }
    }
}
