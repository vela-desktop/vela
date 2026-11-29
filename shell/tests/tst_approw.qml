// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls
import "../qml"

// A row of Start's "All apps" (AppRow.qml, docs/start-menu.md §5.3): the
// letter only on the first row of its group, the second line and "New" only
// when there is one, a click and the menu, and its accessible name.
Item {
    width: 480
    height: 240

    AppRow {
        id: row
        x: 20
        y: 20
        width: 400
        index: 0
        appId: "org.kde.kate.desktop"
        name: "Kate"
        iconName: "application-x-executable"
        letter: "K"
        firstOfLetter: true
        secondLine: ""
        isNew: false
    }
    SignalSpy { id: clicked; target: row; signalName: "clicked" }
    SignalSpy { id: context; target: row; signalName: "contextRequested" }

    TestCase {
        name: "AppRow"
        when: windowShown

        function init() {
            clicked.clear()
            context.clear()
            row.firstOfLetter = true
            row.secondLine = ""
            row.isNew = false
        }

        function test_the_letter_on_the_first_row_of_its_group_only() {
            const letter = findChild(row, "appRowLetter")
            compare(letter.text, "K")
            row.firstOfLetter = false
            compare(letter.text, "")
        }

        function test_second_line_and_new_only_when_there_is_one() {
            const second = findChild(row, "appRowSecondLine")
            const label = findChild(row, "appRowNew")
            verify(!second.visible)
            verify(!label.visible)
            compare(row.height, 48)
            row.secondLine = "Flatpak"
            row.isNew = true
            verify(second.visible)
            verify(label.visible)
            compare(row.height, 56)
            compare(row.Accessible.name, "Kate, new")
            compare(row.Accessible.description, "Flatpak")
        }

        function test_click_and_menu() {
            mouseClick(row, 150, row.height / 2, Qt.LeftButton)
            compare(clicked.count, 1)
            mouseClick(row, 150, 10, Qt.RightButton)
            compare(context.count, 1)
            compare(clicked.count, 1)
        }
    }
}
