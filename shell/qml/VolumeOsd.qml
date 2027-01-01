// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// The volume indicator, like Windows 11's: at the bottom in the middle, above
// the taskbar, for a moment after a volume key, the knob or the wheel on the
// taskbar's volume icon. The wheel on an app's taskbar button shows that app's
// volume instead, with its icon. It can be used too: dragged, the wheel, a
// click on the icon mutes. It stays while the mouse is on it. The microphone
// mute key shows whether the microphone is on, once the system confirms it.
//
// Expressive: a full pill on surface container without outline, the bar
// with the thick slider's geometry (Slider.thick: a 10 track across the
// whole width, filled to the middle of a 40 × 25 knob) in M3's slider roles
// (secondary container and primary), the speaker's hover a state layer.
Window {
    id: root
    readonly property bool expressive: Theme.expressive
    visible: false
    // The pill with room for its shadow around it, cut where the window
    // meets the taskbar (docs/visual-coherence.md §6.9): the pill rests 12
    // units above it.
    readonly property real room: shadow.reach
    // Below a top taskbar; above a bottom one, or at the bottom beside a
    // vertical one (main.cpp anchors it, docs/taskbar.md §11.3).
    readonly property bool fromTop: Styles.taskbar.position === "top"
    width: room + 232 + room
    height: room + 52 + 12
    color: "transparent"

    // What it shows: "" the system volume, "microphone", or an app's key
    // (Audio.apps).
    property string target: ""
    // Display keys share the non-focusable layer and the volume bar. Their
    // monitor comes from the press, independent of subsequent focus changes.
    property string brightnessOutput: ""
    property real brightnessLevel: -1
    property bool brightnessPending: false
    readonly property bool brightness: brightnessOutput !== ""
    readonly property bool unavailable: brightness && brightnessLevel < 0
    readonly property bool microphone: target === "microphone"
    readonly property var app: target !== "" && !microphone ? Audio.apps.find(a => a.key === target) || null : null
    readonly property real volume: brightness ? brightnessLevel : app ? app.volume : Audio.volume
    readonly property bool muted: brightness ? false : microphone ? Audio.inputMuted : app ? app.muted : Audio.muted

    Connections {
        target: Sound
        function onOsdRequested(what) {
            // Quick settings already shows the system volume.
            if (what === "" && Menus.quickSettingsOpen && (!Styles.taskbar.orbit || Menus.volumeSliderShown)) {
                if (Styles.taskbar.orbit) Menus.orbitVolume(null)
                return
            }
            root.brightnessOutput = ""
            root.target = what
            const screen = Menus.targetScreen()
            if (screen && screen.name === Menus.orbitOutput && Menus.orbitNotificationLimit > 0
                    && !Menus.orbitNotificationWidth && !Menus.orbitSharingOpen && !Tasks.fullscreenActive()) {
                if (motion.opened) motion.close()
                Menus.orbitVolume(root)
                return
            }
            if (Styles.taskbar.orbit) Menus.orbitVolume(null)
            root.show(screen)
        }
    }
    Connections {
        target: Brightness
        function onOsdRequested(name, value, pending, reveal) {
            if (name === "") {
                if (root.brightness && motion.opened) motion.close()
                return
            }
            if (!reveal && (root.brightnessOutput !== name || !motion.opened)) return
            // Its slider already shows that display's level.
            if (reveal && value >= 0 && Menus.quickSettingsOpen && Menus.brightnessSliderOutput === name) {
                if (root.brightness && motion.opened) motion.close()
                return
            }
            // placeOnScreen has a fallback for menus. A removed monitor's
            // brightness change should never appear on that fallback.
            const screen = Application.screens.find(s => s.name === name)
            if (!screen) return
            if (Styles.taskbar.orbit) Menus.orbitVolume(null)
            root.target = ""
            root.brightnessOutput = name
            root.brightnessLevel = value
            root.brightnessPending = pending
            if (reveal) root.show(screen)
            else hideTimer.restart()
        }
    }
    // The Caps Lock display (CapsLockOsd.qml) takes the place.
    Connections {
        target: Shell
        function onCapsLockChanged() {
            if (motion.opened) {
                motion.close()
            }
        }
    }
    function setVolume(value) {
        if (app) {
            if (app.muted) Audio.setAppMuted(app.key, false)
            Audio.setAppVolume(app.key, value)
        } else if (!microphone) {
            if (Audio.muted) Audio.setMuted("output", Audio.defaultOutput, false)
            Audio.setVolume("output", Audio.defaultOutput, value)
        }
    }
    function step(direction) {
        if (app) {
            Audio.stepAppVolume(app.key, direction)
        } else if (!microphone) {
            Audio.stepVolume("output", Audio.defaultOutput, direction)
        }
    }
    function toggleMute() {
        if (app) {
            Audio.setAppMuted(app.key, !app.muted)
        } else if (microphone) {
            Sound.press("mic-mute")
        } else {
            Audio.setMuted("output", Audio.defaultOutput, !Audio.muted)
        }
    }

    // Shown again while leaving, it turns back from where it is.
    function show(output) {
        // Resolve each request, even during the hold/exit animation: the
        // user may already have moved focus to a different monitor.
        const screen = output || Menus.targetScreen()
        const moves = screen && (!root.screen || root.screen.name !== screen.name)
        if (screen && (moves || (!motion.opened && !motion.closing))) {
            Shell.placeOnScreen(root, screen.name)
        }
        if (!motion.opened || moves) {
            visible = true
            if (!motion.opened) motion.open()
            Effects.setBlur(root, [motion.visibleArea])
        }
        hideTimer.restart()
    }

    Timer {
        id: hideTimer
        objectName: "osdHideTimer"
        interval: 2000
        onTriggered: {
            if (root.brightness ? root.brightnessPending : hover.hovered || barMouse.pressed) {
                restart()
            } else {
                motion.close()
            }
        }
    }

    // The wheel: a step every notch (120), touchpads add up their small ones.
    property real wheelRest: 0
    function wheel(delta) {
        wheelRest += delta
        while (Math.abs(wheelRest) >= 120) {
            step(wheelRest > 0 ? 1 : -1)
            wheelRest -= wheelRest > 0 ? 120 : -120
        }
        hideTimer.restart()
    }

    ShadowRoom {
        panels: [pill]
        onOutside: motion.close()
    }

    // It rises 12 units, and leaves the same way.
    PanelMotion {
        id: motion
        x: root.room
        y: root.fromTop ? 12 : root.room
        width: 232
        height: 52
        offset: Qt.point(0, root.fromTop ? -12 : 12)
        onClosed: {
            hideTimer.stop()
            root.brightnessPending = false
            root.visible = false
        }
        onVisibleAreaChanged: Effects.setBlur(root, [visibleArea]) // the travel while it moves, the pill at rest

        Shadow {
            id: shadow
            target: pill
            radius: pill.radius
        }

        Rectangle {
            id: pill
            objectName: "volumePill"
            anchors.fill: parent
            radius: root.expressive ? height / 2 : Theme.radiusOverlay
            color: Theme.surface
            border.width: root.expressive ? 0 : 1
            border.color: Theme.stroke

            HoverHandler { id: hover }
            MouseArea {
                anchors.fill: parent
                enabled: !root.brightness
                onWheel: wheel => root.wheel(wheel.angleDelta.y)
            }

            // The speaker (or the app's icon): a click mutes, like the one in
            // quick settings.
            Item {
                id: speaker
                x: 8
                anchors.verticalCenter: parent.verticalCenter
                width: 36
                height: 36
                Fill {
                    anchors.fill: parent
                    radius: root.expressive ? width / 2 : Theme.radius
                    color: root.expressive
                        ? Qt.rgba(Theme.surfaceText.r, Theme.surfaceText.g, Theme.surfaceText.b, speakerMouse.containsMouse ? Theme.stateHover : 0)
                        : speakerMouse.containsMouse ? Theme.subtleHover : Theme.subtleRest
                }
                Icon {
                    anchors.centerIn: parent
                    size: 18
                    opacity: root.app && root.app.muted ? 0.45 : 1
                    name: root.brightness ? "brightness-high" : root.app ? root.app.icon
                        : root.microphone ? (Audio.inputMuted ? "microphone-sensitivity-muted" : "audio-input-microphone")
                        : Audio.iconName
                }
                Icon {
                    visible: !!root.app && root.app.muted
                    anchors { right: parent.right; bottom: parent.bottom; margins: 5 }
                    name: "audio-volume-muted"
                    size: 12
                }
                MouseArea {
                    id: speakerMouse
                    enabled: !root.brightness
                    anchors.fill: parent
                    hoverEnabled: true
                    onClicked: {
                        root.toggleMute()
                        hideTimer.restart()
                    }
                }
            }

            // The microphone: on or off, no slider.
            Text {
                visible: root.microphone || root.unavailable
                anchors { left: speaker.right; leftMargin: 10; right: parent.right; rightMargin: 16; verticalCenter: parent.verticalCenter }
                text: root.unavailable ? qsTr("Brightness unavailable") : Audio.inputMuted ? qsTr("Microphone off") : qsTr("Microphone on")
                color: Theme.text
                font.pixelSize: Theme.fontBody
                elide: Text.ElideRight
            }

            Item {
                id: bar
                objectName: "volumeBar"
                visible: !root.microphone && !root.unavailable
                readonly property real shown: Math.max(0, Math.min(1, root.volume))
                // Where the knob's middle travels: the whole width, or
                // expressive between half a knob from each end.
                readonly property real inset: root.expressive ? knob.width / 2 : 0
                readonly property real knobCenter: inset + (width - 2 * inset) * shown
                anchors { left: speaker.right; leftMargin: 10; right: number.left; rightMargin: 12; verticalCenter: parent.verticalCenter }
                height: 20
                Rectangle {
                    anchors.verticalCenter: parent.verticalCenter
                    width: parent.width
                    height: root.expressive ? 10 : 4
                    radius: height / 2
                    color: root.expressive ? Theme.secondaryContainer : Theme.stroke
                }
                Rectangle {
                    anchors.verticalCenter: parent.verticalCenter
                    width: bar.knobCenter
                    height: root.expressive ? 10 : 4
                    radius: height / 2
                    color: root.muted ? (root.expressive ? Theme.outline : Theme.textSecondary)
                         : root.expressive ? Theme.primary : Theme.accent
                }
                Rectangle {
                    id: knob
                    x: bar.knobCenter - width / 2
                    anchors.verticalCenter: parent.verticalCenter
                    width: root.expressive ? 40 : 18
                    height: root.expressive ? 25 : 18
                    radius: root.expressive ? 12 : 9
                    // Expressive: the fill's rounded end, in its color
                    // (as Slider's thick knob).
                    color: root.expressive ? (root.muted ? Theme.outline : Theme.primary) : Theme.popup
                    border.width: root.expressive ? 0 : 1
                    border.color: Theme.stroke
                    Rectangle {
                        visible: !root.expressive
                        anchors.centerIn: parent
                        width: barMouse.pressed ? 8 : 10
                        height: width
                        radius: width / 2
                        color: root.muted ? Theme.textSecondary : Theme.accent
                    }
                }
                MouseArea {
                    id: barMouse
                    enabled: !root.brightness
                    anchors { fill: parent; margins: -8 }
                    function update(x) {
                        root.setVolume(Math.max(0, Math.min(1, (x - 8 - bar.inset) / (bar.width - 2 * bar.inset))))
                        hideTimer.restart()
                    }
                    onPressed: mouse => update(mouse.x)
                    onPositionChanged: mouse => { if (pressed) update(mouse.x) }
                    onWheel: wheel => root.wheel(wheel.angleDelta.y)
                }
            }

            Text {
                id: number
                visible: !root.microphone && !root.unavailable
                anchors { right: parent.right; rightMargin: 16; verticalCenter: parent.verticalCenter }
                width: 28 // "100" without the bar moving
                horizontalAlignment: Text.AlignRight
                text: Math.round(root.volume * 100)
                color: root.muted ? Theme.textSecondary : Theme.text
                font.pixelSize: Theme.fontBody
                font.features: { "tnum": 1 }
            }
        }
    }
}
