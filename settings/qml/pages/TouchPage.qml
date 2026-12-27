// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// Accessibility > Touch. Keep the saved hold time editable when right
// clicks are off: two-finger taps still use it on the emulated pointer.
TouchOptions {
    id: page
    readonly property var limits: prefs.touchLimits

    function reading(slider) {
        return Math.round(slider.pressed ? slider.valueAt(slider.position) : slider.value)
    }

    CardGroup {
        visible: page.available
        Card {
            icon: "input-mouse"
            title: qsTr("Press and hold for a right-click")
            description: qsTr("Lift your finger to open the menu.")
            trailing: Switch {
                checked: page.prefs.touchHold
                onToggled: page.prefs.touchHold = checked
            }
        }
        Card {
            icon: "chronometer"
            title: qsTr("Press and hold time")
            description: qsTr("%1 ms").arg(page.reading(hold))
            trailing: Slider {
                id: hold
                width: 200
                from: page.limits.touchHoldTimeMin
                to: page.limits.touchHoldTimeMax
                stepSize: 50
                live: false
                value: page.prefs.touchHoldTime
                onReleased: value => page.prefs.touchHoldTime = Math.round(value)
            }
        }
        Card {
            icon: "chronometer"
            title: qsTr("Double tap time")
            description: qsTr("%1 ms").arg(page.reading(doubleTap))
            trailing: Slider {
                id: doubleTap
                width: 200
                from: page.limits.touchDoubleTapTimeMin
                to: page.limits.touchDoubleTapTimeMax
                stepSize: 50
                live: false
                value: page.prefs.touchDoubleTapTime
                onReleased: value => page.prefs.touchDoubleTapTime = Math.round(value)
            }
        }
        Card {
            icon: "transform-move"
            title: qsTr("Touch tolerance")
            description: qsTr("Move up to %1 px while tapping or holding.").arg(page.reading(distance))
            trailing: Slider {
                id: distance
                width: 200
                from: page.limits.touchToleranceMin
                to: page.limits.touchToleranceMax
                stepSize: 1
                live: false
                value: page.prefs.touchTolerance
                onReleased: value => page.prefs.touchTolerance = Math.round(value)
            }
        }
        Card {
            icon: "draw-ellipse"
            title: qsTr("Show where I touch the screen")
            description: qsTr("A circle follows each finger while the screen is unlocked.")
            trailing: Switch {
                checked: page.prefs.touchIndicator
                onToggled: page.prefs.touchIndicator = checked
            }
        }
    }
    CardGroup {
        visible: page.available
        title: qsTr("Related settings")
        TouchLink {}
    }
}
