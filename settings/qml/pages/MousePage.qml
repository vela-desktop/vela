// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// Bluetooth & devices > Mouse, like Windows 11: primary button, pointer speed,
// "Enhance pointer precision", lines per wheel notch. The compositor applies
// them (vela.conf).
Page {
    id: page
    readonly property var prefs: Prefs

    CardGroup {
        Card {
            icon: "input-mouse"
            title: qsTr("Primary mouse button")
            trailing: Choice {
                model: [qsTr("Left"), qsTr("Right")]
                currentIndex: page.prefs.mouseLeftHanded ? 1 : 0
                onChosen: index => page.prefs.mouseLeftHanded = index === 1
            }
        }
        Card {
            icon: "transform-move"
            title: qsTr("Mouse pointer speed")
            trailing: Slider {
                width: 220
                from: 1
                to: 20
                stepSize: 1
                live: false
                value: page.prefs.mouseSpeed
                onReleased: value => page.prefs.mouseSpeed = Math.round(value)
            }
        }
        Card {
            icon: "edit-select"
            title: qsTr("Enhance pointer precision")
            description: qsTr("The pointer goes further when you move the mouse faster (acceleration)")
            trailing: Switch {
                checked: page.prefs.mousePrecision
                onToggled: page.prefs.mousePrecision = checked
            }
        }
    }

    CardGroup {
        title: qsTr("Scrolling")
        Card {
            icon: "input-mouse"
            title: qsTr("Lines to scroll at a time")
            description: qsTr("For each notch of the wheel")
            trailing: Slider {
                width: 220
                from: 1
                to: 20
                stepSize: 1
                live: false
                value: page.prefs.wheelLines
                onReleased: value => page.prefs.wheelLines = Math.round(value)
            }
        }
    }

    CardGroup {
        title: qsTr("Related settings")
        LinkCard {
            visible: page.prefs.hasTouchpad
            icon: "input-touchpad"
            title: qsTr("Touchpad")
            description: qsTr("Taps, gestures, scrolling")
            onClicked: root.navigate("touchpad")
        }
        TouchLink {}
        LinkCard {
            icon: "preferences-desktop-accessibility"
            title: qsTr("Accessibility")
            description: qsTr("Magnifier, color filters, sticky keys")
            onClicked: root.navigate("accessibility")
        }
    }
}
