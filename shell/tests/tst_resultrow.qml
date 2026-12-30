// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls
import "../qml"

// A row of Start's search results (ResultRow.qml): a click activates it, the
// right button asks for its menu at the pointer, the second line shows only
// when there is one, and the keyboard's row is marked.
Item {
    width: 480
    height: 240

    ResultRow {
        id: row
        x: 20
        y: 20
        width: 400
        index: 0
        kind: "app"
        resultId: "org.kde.kate.desktop"
        title: "Kate"
        subtitle: ""
        iconName: "application-x-executable"
    }
    SignalSpy { id: clicked; target: row; signalName: "clicked" }
    SignalSpy { id: context; target: row; signalName: "contextRequested" }

    TestCase {
        name: "ResultRow"
        when: windowShown
        readonly property var subtitleText: findChild(row, "resultSubtitle")

        function init() {
            clicked.clear()
            context.clear()
            row.subtitle = ""
            row.current = false
            row.running = false
            row.keyHint = ""
        }

        function test_orbit_status_keeps_the_package_name() {
            row.subtitle = "Flatpak"
            row.running = true
            compare(subtitleText.text, "Flatpak · Open")
            compare(row.Accessible.description, subtitleText.text)
            row.running = false
            compare(subtitleText.text, "Flatpak")
        }

        function test_left_click_activates() {
            mouseClick(row, 100, row.height / 2, Qt.LeftButton)
            compare(clicked.count, 1)
            compare(context.count, 0)
        }

        function test_app_icon_needs_no_window_context() {
            const icon = findChild(row, "resultIcon")
            verify(icon !== null)
            verify(!icon.forWindow)
            compare(icon.windowIcons, null)
            verify(icon.source.toString().endsWith("/application-x-executable"))
        }

        function test_right_click_asks_for_the_menu_at_the_pointer() {
            mouseClick(row, 120, 10, Qt.RightButton)
            compare(context.count, 1)
            compare(context.signalArguments[0][0], 120)
            compare(context.signalArguments[0][1], 10)
            compare(clicked.count, 0)
        }

        function test_second_line_only_when_there_is_one() {
            verify(subtitleText !== null)
            verify(!subtitleText.visible)
            compare(row.height, 48)
            row.subtitle = "Flatpak"
            verify(subtitleText.visible)
            compare(row.height, 56)
        }

        function test_current_row_is_marked() {
            verify(!row.checked)
            row.current = true
            verify(row.checked)
        }

        function test_accessible_name() {
            compare(row.Accessible.name, "Kate")
            compare(row.Accessible.role, Accessible.ListItem)
        }
    }
}
