// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound

import QtQuick
import Vela.Controls

// Bluetooth & devices > Touchscreen. Native apps keep their own fingers
// inside the display. An enabled edge can still open a panel above them.
TouchOptions {
    id: page
    readonly property var edgeActions: [
        { code: "notifications", text: qsTr("Notification center") },
        { code: "quick-settings", text: qsTr("Quick settings") },
        { code: "task-view", text: qsTr("Task view") },
        { code: "start", text: qsTr("Start") },
        { code: "desktop", text: qsTr("Show the desktop") },
        { code: "no", text: qsTr("Nothing") }
    ]
    readonly property var swipeActions: [
        { code: "app", text: qsTr("Switch apps") },
        { code: "desktop", text: qsTr("Switch desktops") },
        { code: "no", text: qsTr("Nothing") }
    ]

    component Gesture: Card {
        id: gesture
        required property string key
        readonly property string current: page.prefs.touchGestures[key]
        property var options: current === "keyboard"
            ? page.edgeActions.concat([{ code: "keyboard", text: qsTr("On-screen keyboard (unavailable)") }])
            : page.edgeActions
        trailing: TouchChoice {
            width: Math.min(implicitWidth, gesture.width * 0.46)
            model: gesture.options
            saved: gesture.current
            onSelected: code => page.prefs.setTouchGesture(gesture.key, code)
        }
    }

    CardGroup {
        visible: page.available
        Card {
            icon: "input-touchscreen-symbolic"
            title: qsTr("Touchscreen and pen input")
            description: qsTr("If you turn this off, use a mouse or keyboard to turn it back on.")
            trailing: Switch {
                checked: page.prefs.touchscreen
                onToggled: page.prefs.touchscreen = checked
            }
        }
        Card {
            id: outputCard
            visible: output.relevant
            icon: "video-display"
            title: qsTr("Touch display")
            description: qsTr("Choose a display to use external touchscreens and pens when several displays are connected.")
            trailing: TouchOutputChoice {
                id: output
                width: Math.min(implicitWidth, outputCard.width * 0.42)
                outputs: Displays.outputs
                connector: page.prefs.touchscreenOutput
                onSelected: name => page.prefs.touchscreenOutput = name
            }
        }
    }
    CardGroup {
        visible: page.available
        title: qsTr("Swipe in from an edge")
        Gesture {
            title: qsTr("Right edge")
            icon: "go-previous"
            key: "touchscreen-edge-right"
        }
        Gesture {
            title: qsTr("Left edge")
            icon: "go-next"
            key: "touchscreen-edge-left"
        }
        Gesture {
            title: qsTr("Bottom edge")
            icon: "go-up"
            key: "touchscreen-edge-bottom"
        }
        Gesture {
            title: qsTr("Top edge")
            icon: "go-down"
            key: "touchscreen-edge-top"
        }
        Gesture {
            title: qsTr("In full screen")
            description: qsTr("With two swipes, the first shows a tab. Swipe from the tab to open the panel.")
            icon: "view-fullscreen"
            key: "touchscreen-edge-fullscreen"
            options: [
                { code: "tab", text: qsTr("Swipe twice") },
                { code: "yes", text: qsTr("Swipe once") },
                { code: "no", text: qsTr("Ignore edge swipes") }
            ]
        }
    }
    CardGroup {
        visible: page.available
        title: qsTr("Gestures")
        Gesture {
            title: qsTr("Three-finger gestures")
            description: qsTr("Swipe sideways to switch, up for Task view or down for the desktop.")
            icon: "preferences-desktop-gestures-touch"
            key: "touchscreen-three-fingers"
            options: page.swipeActions
        }
        Gesture {
            title: qsTr("Four-finger gestures")
            description: qsTr("Swipe sideways to switch, up for Task view or down for the desktop.")
            icon: "preferences-desktop-gestures-touch"
            key: "touchscreen-four-fingers"
            options: page.swipeActions
        }
    }
    CardGroup {
        visible: page.available
        title: qsTr("Related settings")
        TouchLink { accessibility: true }
    }
}
