// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

// Bluetooth & devices > Mouse, like Windows 11: primary button, pointer speed,
// "Enhance pointer precision", lines per wheel notch. The compositor applies
// them (vela.conf).
Page {
    id: page
    readonly property var prefs: Prefs

    CardGroup {
        ChoiceRow {
            icon: "input-mouse"
            title: qsTr("Primary mouse button")
            model: [qsTr("Left"), qsTr("Right")]
            currentIndex: page.prefs.mouseLeftHanded ? 1 : 0
            onChosen: index => page.prefs.mouseLeftHanded = index === 1
        }
        IntegerCard {
            icon: "transform-move"
            title: qsTr("Mouse pointer speed")
            value: page.prefs.mouseSpeed
            onReleased: value => page.prefs.mouseSpeed = value
        }
        SwitchRow {
            icon: "edit-select"
            title: qsTr("Enhance pointer precision")
            description: qsTr("The pointer goes further when you move the mouse faster (acceleration)")
            checked: page.prefs.mousePrecision
            onRequested: value => page.prefs.mousePrecision = value
        }
    }

    CardGroup {
        title: qsTr("Scrolling")
        IntegerCard {
            icon: "input-mouse"
            title: qsTr("Lines to scroll at a time")
            description: qsTr("For each notch of the wheel")
            value: page.prefs.wheelLines
            onReleased: value => page.prefs.wheelLines = value
        }
    }

    CardGroup {
        title: qsTr("Related settings")
        PageLink {
            visible: page.prefs.hasTouchpad
            destination: "touchpad"
            description: qsTr("Taps, gestures, scrolling")
        }
        TouchLink {}
        PageLink {
            destination: "accessibility"
            description: qsTr("Magnifier, color filters, sticky keys")
        }
    }
}
