// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

// Accessibility > Touch. Keep the saved hold time editable when right
// clicks are off: two-finger taps still use it on the emulated pointer.
TouchOptions {
    id: page
    readonly property var limits: prefs.touchLimits

    CardGroup {
        visible: page.available
        SwitchCard {
            icon: "input-mouse"
            title: qsTr("Press and hold for a right-click")
            description: qsTr("Lift your finger to open the menu.")
            checked: page.prefs.touchHold
            onToggled: page.prefs.touchHold = checked
        }
        IntegerCard {
            id: hold
            icon: "chronometer"
            title: qsTr("Press and hold time")
            description: qsTr("%1 ms").arg(hold.reading)
            sliderWidth: 200
            from: page.limits.touchHoldTimeMin
            to: page.limits.touchHoldTimeMax
            stepSize: 50
            value: page.prefs.touchHoldTime
            onReleased: value => page.prefs.touchHoldTime = value
        }
        IntegerCard {
            id: doubleTap
            icon: "chronometer"
            title: qsTr("Double tap time")
            description: qsTr("%1 ms").arg(doubleTap.reading)
            sliderWidth: 200
            from: page.limits.touchDoubleTapTimeMin
            to: page.limits.touchDoubleTapTimeMax
            stepSize: 50
            value: page.prefs.touchDoubleTapTime
            onReleased: value => page.prefs.touchDoubleTapTime = value
        }
        IntegerCard {
            id: distance
            icon: "transform-move"
            title: qsTr("Touch tolerance")
            description: qsTr("Move up to %1 px while tapping or holding.").arg(distance.reading)
            sliderWidth: 200
            from: page.limits.touchToleranceMin
            to: page.limits.touchToleranceMax
            value: page.prefs.touchTolerance
            onReleased: value => page.prefs.touchTolerance = value
        }
        SwitchCard {
            icon: "draw-ellipse"
            title: qsTr("Show where I touch the screen")
            description: qsTr("A circle follows each finger while the screen is unlocked.")
            checked: page.prefs.touchIndicator
            onToggled: page.prefs.touchIndicator = checked
        }
    }
    CardGroup {
        visible: page.available
        title: qsTr("Related settings")
        TouchLink {}
    }
}
