// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

// Bluetooth & devices > Touchpad, like Windows 11: on or off (also only when
// there's a mouse), speed, taps, scroll direction and three- and four-finger
// gestures. The compositor applies them.
Page {
    id: page
    readonly property var actions: ["app", "desktop", "no"]
    readonly property var actionNames: [qsTr("Switch apps and show the desktop"), qsTr("Switch desktops and show the desktop"), qsTr("Nothing")]

    Card {
        visible: !Prefs.hasTouchpad
        icon: "input-touchpad"
        title: qsTr("No touchpad")
        description: qsTr("These settings apply when there's a touchpad, for example on a laptop.")
    }

    CardGroup {
        SwitchCard {
            icon: "input-touchpad"
            title: qsTranslate("SettingsCatalog", "Touchpad")
            checked: Prefs.touchpad
            onToggled: Prefs.touchpad = checked
        }
        SwitchCard {
            icon: "input-mouse"
            title: qsTr("Leave the touchpad on when a mouse is connected")
            checked: Prefs.touchpadWithMouse
            onToggled: Prefs.touchpadWithMouse = checked
        }
        IntegerCard {
            icon: "transform-move"
            title: qsTr("Cursor speed")
            value: Prefs.touchpadSpeed
            onReleased: value => Prefs.touchpadSpeed = value
        }
    }

    CardGroup {
        title: qsTr("Taps and scrolling")
        SwitchCard {
            icon: "input-touchpad"
            title: qsTr("Tap with a single finger to single-click")
            description: qsTr("Two fingers for a right-click, tap and drag to move things")
            checked: Prefs.touchpadTap
            onToggled: Prefs.touchpadTap = checked
        }
        ChoiceCard {
            icon: "transform-move-vertical"
            title: qsTr("Scrolling direction")
            description: qsTr("With two fingers: moving them down")
            model: [qsTr("Content goes up"), qsTr("Content goes down")]
            currentIndex: Prefs.touchpadNatural ? 0 : 1
            onChosen: index => Prefs.touchpadNatural = index === 0
        }
    }

    CardGroup {
        title: qsTr("Gestures")
        ChoiceCard {
            icon: "gesture"
            title: qsTr("Three-finger gestures")
            description: qsTr("Up: Task view; down: the desktop; sideways:")
            model: page.actionNames
            currentIndex: Math.max(0, page.actions.indexOf(Prefs.threeFingers))
            onChosen: index => Prefs.threeFingers = page.actions[index]
        }
        ChoiceCard {
            icon: "gesture"
            title: qsTr("Four-finger gestures")
            description: qsTr("Up: Task view; down: the desktop; sideways:")
            model: page.actionNames
            currentIndex: Math.max(0, page.actions.indexOf(Prefs.fourFingers))
            onChosen: index => Prefs.fourFingers = page.actions[index]
        }
    }
}
