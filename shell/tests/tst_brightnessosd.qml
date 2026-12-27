// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import "../qml"

Item {
    width: 400
    height: 300

    VolumeOsd { id: osd }

    TestCase {
        name: "BrightnessOsd"
        when: windowShown

        function test_close_while_pending_data() {
            return [{tag: "Caps Lock"}, {tag: "disconnect"}]
        }

        function test_close_while_pending(row) {
            // Qt's offscreen screen has no connector name.
            osd.brightnessOutput = "test-output"
            osd.brightnessPending = true
            osd.show(Application.screens[0])
            const timer = findChild(osd, "osdHideTimer")
            verify(timer.running)
            if (row.tag === "Caps Lock") Shell.capsLockChanged(true)
            else Brightness.osdRequested("", -1, false, false)
            tryCompare(osd, "visible", false)
            Brightness.osdRequested("test-output", 0.5, false, false)
            verify(!timer.running)
            verify(!osd.brightnessPending)
        }
    }
}
