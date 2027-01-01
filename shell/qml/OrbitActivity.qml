// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Shapes
import Vela.Controls

// The center of one Orbit bar. A short-lived event can cover a long job
// without interrupting it. Only the currently visible controls are loaded.
Item {
    id: island
    required property var transfers
    required property var sharing
    required property var media
    objectName: "orbitActivity"
    required property bool primary
    required property bool receiving
    required property string urgent
    required property string urgentTitle
    required property string urgentIcon
    required property real progress
    required property string jobTitle
    required property real sideSpace
    required property real relaySpace
    required property bool covered
    signal showTransfer()
    signal showAttention()
    signal showSharing()

    property string feedback: ""
    property bool launching: false
    property var volume: null
    readonly property var ongoing: {
        const events = []
        if (urgent) events.push("attention")
        if (primary && island.sharing.active) events.push("sharing")
        if (primary && island.transfers.activeCount) events.push("transfer")
        if (primary && island.media.active) events.push("music")
        return events
    }
    readonly property string activity: receiving ? "relay" : covered ? ""
        : volume ? "volume" : feedback ? (launching ? "launch" : "done") : (ongoing[0] || "")
    readonly property var companions: ongoing.filter(k => k !== activity
        && !(k === "sharing" && Menus.orbitSharingOpen)).slice(0, 2)
    readonly property int requested: activity === "music" ? 296 : activity === "transfer" ? 326
        : activity === "attention" ? 338 : activity === "volume" ? 250 : activity === "sharing" ? 262
        : activity === "relay" ? 186 : activity ? Math.max(206, Math.min(360, textMetrics.advanceWidth + 72)) : 0
    readonly property bool canRight: sideSpace >= height + relaySpace + 8
    readonly property int rightSpace: canRight && companions.length ? height + 8 : 0

    TextMetrics { id: textMetrics; text: island.feedback; font.pixelSize: Theme.fontBody }
    function invoke(kind) {
        switch (kind) {
        case "transfer": showTransfer(); break
        case "attention": showAttention(); break
        case "sharing": showSharing(); break
        case "music": if (island.media.canPlayPause) island.media.playPause(); break
        }
    }
    function flash(message, opening) {
        feedback = message
        launching = opening
        finish.interval = opening ? 1500 : 2200
        finish.restart()
    }
    Connections {
        target: Menus
        enabled: island.primary
        function onOrbitFeedback(text, launching) { island.flash(text, launching) }
        function onOrbitVolume(indicator) {
            island.volume = indicator
            if (indicator) hideVolume.restart()
        }
    }
    Connections {
        target: Apps
        enabled: island.primary
        function onLaunchStarted(name) { island.flash(qsTr("Opening %1").arg(name), true) }
    }
    Timer { id: finish; onTriggered: island.feedback = "" }
    Timer {
        id: hideVolume
        interval: 2000
        onTriggered: {
            if (island.activity === "volume" && (hover.hovered || island.adjusting)) restart()
            else island.volume = null
        }
    }
    HoverHandler { id: hover }
    property bool adjusting: false
    component Label: Text {
        anchors.verticalCenter: parent.verticalCenter
        elide: Text.ElideRight
        textFormat: Text.PlainText
        font.pixelSize: Theme.fontBody
        color: Theme.text
    }
    component Cover: Rectangle {
        color: Theme.subtleHover
        radius: 5
        width: 26
        height: width
        OrbitGlyph {
            anchors.centerIn: parent
            width: parent.width * 0.7
            name: "media"
            visible: art.status !== Image.Ready
        }
        RoundClip {
            anchors.fill: parent
            radius: parent.radius
            Image {
                id: art
                anchors.fill: parent
                asynchronous: true
                source: island.media.artUrl
                sourceSize: Qt.size(80, 80)
                fillMode: Image.PreserveAspectCrop
            }
        }
    }
    component StatusIcon: Item {
        id: symbol
        required property string kind
        Loader {
            anchors.centerIn: parent
            active: parent.kind === "music"
            sourceComponent: Cover {}
        }
        Rectangle {
            visible: parent.kind === "sharing"
            anchors.centerIn: parent
            width: 12
            height: width
            radius: 6
            color: "#ff675a"
        }
        Icon {
            anchors.centerIn: parent
            visible: parent.kind === "attention"
            name: "notifications"
            size: 20
        }
        Shape {
            id: progressRing
            visible: parent.kind === "transfer" || parent.kind === "launch"
            anchors.centerIn: parent
            width: 26
            height: 26
            preferredRendererType: Shape.CurveRenderer
            ShapePath {
                strokeColor: Theme.stroke
                strokeWidth: 3
                fillColor: "transparent"
                PathAngleArc { centerX: 13; centerY: 13; radiusX: 11; radiusY: 11; startAngle: -90; sweepAngle: 360 }
            }
            ShapePath {
                strokeColor: Theme.accent
                strokeWidth: 3
                capStyle: ShapePath.RoundCap
                fillColor: "transparent"
                PathAngleArc {
                    centerX: 13; centerY: 13; radiusX: 11; radiusY: 11; startAngle: -90
                    sweepAngle: symbol.kind === "launch" || island.progress < 0 ? 90 : island.progress * 3.6
                }
            }
            RotationAnimator on rotation {
                running: progressRing.visible && Theme.motion > 0 && (symbol.kind === "launch" || island.progress < 0)
                duration: Math.round(1100 * Theme.duration)
                loops: Animation.Infinite
                from: 0
                to: 360
            }
        }
    }
    component Companion: Rectangle {
        required property string kind
        visible: !!kind
        width: island.height
        height: width
        radius: width / 2
        border.color: pointer.hovered ? Theme.accent : Theme.stroke
        Behavior on border.color { ColorFade {} }
        color: Theme.taskbar
        Accessible.role: Accessible.Button
        Accessible.name: kind === "music" ? island.media.title : kind === "attention" ? island.urgent
            : kind === "sharing" ? island.sharing.summary : island.jobTitle
        Accessible.onPressAction: island.invoke(kind)
        HoverHandler { id: pointer; cursorShape: Qt.PointingHandCursor }
        TapHandler { onTapped: island.invoke(parent.kind) }
        StatusIcon { anchors.fill: parent; kind: parent.kind }
    }
    Companion {
        objectName: "orbitRightActivity"
        x: parent.width + island.relaySpace + 8
        kind: island.canRight ? island.companions[0] || "" : ""
    }
    Companion {
        objectName: "orbitLeftActivity"
        x: -width - 8
        kind: island.sideSpace < width + 8 ? "" : island.companions[island.canRight ? 1 : 0] || ""
    }

    Loader {
        id: content
        anchors.fill: parent
        sourceComponent: !island.activity ? null : island.activity === "volume" ? level
            : island.activity === "music" ? track : info
        onSourceComponentChanged: if (Theme.motion > 0) enter.restart()
        NumberAnimation { id: enter; target: content; property: "opacity"; from: 0; to: 1; duration: Theme.fast }
    }
    Component {
        id: track
        Item {
            Accessible.role: Accessible.Button
            Accessible.name: island.media.title + " " + island.media.artist
            Accessible.onPressAction: island.invoke("music")
            Cover { x: 10; anchors.verticalCenter: parent.verticalCenter }
            Label {
                id: title
                x: 46
                width: Math.min(implicitWidth, Math.max(0, (meter.x - x - 6) * (island.media.artist ? 0.62 : 1)))
                text: island.media.title
                font.weight: Font.DemiBold
            }
            Label {
                x: title.x + title.width + 7
                width: Math.max(0, meter.x - x - 5)
                text: island.media.artist
                color: Theme.textSecondary
            }
            Item {
                id: meter
                anchors.verticalCenter: parent.verticalCenter
                x: play.x - width - 8
                width: 14
                height: 18
                Repeater {
                    model: 3
                    Rectangle {
                        id: bar
                        required property int index
                        x: 5 * index
                        anchors.verticalCenter: parent.verticalCenter
                        width: 3
                        radius: 1.5
                        height: island.media.playing ? [10, 16, 12][index] : 4
                        color: Theme.accent
                        SequentialAnimation on scale {
                            running: meter.visible && island.media.playing && Theme.motion > 0
                            loops: Animation.Infinite
                            NumberAnimation { to: 0.46; duration: Math.round((220 + bar.index * 65) * Theme.duration) }
                            NumberAnimation { to: 1; duration: Math.round((280 - bar.index * 40) * Theme.duration) }
                            onStopped: bar.scale = 1
                        }
                    }
                }
            }
            Icon {
                id: play
                objectName: "orbitPlayPause"
                visible: island.media.canPlayPause
                anchors { verticalCenter: parent.verticalCenter; right: parent.right; rightMargin: 13 }
                size: 20
                name: island.media.playing ? "media-playback-pause" : "media-playback-start"
            }
            HoverHandler { enabled: island.media.canPlayPause; cursorShape: Qt.PointingHandCursor }
            TapHandler { onTapped: island.invoke("music") }
        }
    }
    Component {
        id: info
        Item {
            id: message
            readonly property string kind: island.activity
            readonly property bool interactive: ["transfer", "attention", "sharing"].includes(kind)
            readonly property string summary: kind === "relay" ? qsTr("Keep in Relay")
                : kind === "attention" ? island.urgent : kind === "transfer" ? island.jobTitle
                : kind === "sharing" ? qsTr("Screen sharing") : island.feedback
            Accessible.role: interactive ? Accessible.Button : Accessible.StaticText
            Accessible.name: summary + " " + reason.text + " " + detail.text
            Accessible.onPressAction: island.invoke(kind)
            Rectangle {
                anchors.fill: parent
                visible: message.kind === "transfer" && island.progress >= 0
                radius: height / 2
                opacity: 0.18
                gradient: Gradient {
                    orientation: Gradient.Horizontal
                    GradientStop { position: 0; color: Theme.accent }
                    GradientStop { position: Math.max(0, island.progress / 100); color: Theme.accent }
                    GradientStop { position: Math.max(0, island.progress / 100); color: "transparent" }
                }
            }
            StatusIcon {
                x: 9
                visible: message.kind !== "attention" || !island.urgentIcon
                width: 32
                height: parent.height
                kind: message.kind
            }
            Icon {
                visible: message.kind === "attention" && !!island.urgentIcon
                x: 12
                anchors.verticalCenter: parent.verticalCenter
                name: visible ? island.urgentIcon : ""
                size: 26
            }
            Icon {
                x: 14
                anchors.verticalCenter: parent.verticalCenter
                visible: message.kind === "done" || message.kind === "relay"
                name: message.kind === "done" ? "emblem-ok" : "edit-paste"
                size: 20
            }
            Label {
                id: headline
                x: 47
                width: Math.min(implicitWidth, Math.max(0, (detail.x - x - 8) * (reason.text ? 0.48 : 1)))
                text: message.summary
                font.weight: Font.DemiBold
            }
            Label {
                id: reason
                x: headline.x + headline.width + 7
                width: Math.max(0, detail.x - x - 8)
                text: message.kind === "attention" && island.urgentTitle !== island.urgent ? island.urgentTitle : ""
                color: Theme.textSecondary
            }
            Label {
                id: detail
                anchors { right: parent.right; rightMargin: 16 }
                text: message.kind === "transfer" && island.progress >= 0 ? island.progress + "%"
                    : message.kind === "attention" ? qsTr("Go") : message.kind === "sharing" ? timer.elapsed : ""
                color: message.kind === "attention" ? Theme.accent : Theme.textSecondary
                font.features: { "tnum": 1 }
            }
            Timer {
                id: timer
                interval: 1000
                repeat: true
                triggeredOnStart: true
                running: message.kind === "sharing"
                property string elapsed: ""
                onTriggered: {
                    const seconds = island.sharing.elapsedSeconds()
                    elapsed = Math.floor(seconds / 60) + ":" + String(seconds % 60).padStart(2, "0")
                }
            }
            HoverHandler { enabled: message.interactive; cursorShape: Qt.PointingHandCursor }
            TapHandler { enabled: message.interactive; onTapped: island.invoke(message.kind) }
        }
    }
    Component {
        id: level
        Item {
            id: sound
            readonly property var osd: island.volume
            readonly property real value: osd ? Math.max(0, Math.min(1, osd.volume)) : 0
            Accessible.name: number.text
            Accessible.role: Accessible.Indicator
            Icon {
                x: 14
                anchors.verticalCenter: parent.verticalCenter
                size: 19
                name: !sound.osd ? "" : sound.osd.app ? sound.osd.app.icon : sound.osd.microphone
                    ? (sound.osd.muted ? "microphone-sensitivity-muted" : "audio-input-microphone") : Audio.iconName
            }
            Label {
                id: number
                anchors { right: parent.right; rightMargin: 16 }
                text: sound.osd && sound.osd.microphone ? (sound.osd.muted ? qsTr("Microphone off") : qsTr("Microphone on"))
                    : Math.round(sound.value * 100) + "%"
                font.features: { "tnum": 1 }
            }
            Rectangle {
                x: 47
                anchors.verticalCenter: parent.verticalCenter
                width: Math.max(0, number.x - x - 12)
                height: 6
                radius: 3
                visible: !!sound.osd && !sound.osd.microphone
                color: Theme.stroke
                Rectangle {
                    width: parent.width * sound.value
                    height: parent.height
                    radius: 3
                    color: sound.osd && sound.osd.muted ? Theme.textSecondary : Theme.accent
                }
            }
            MouseArea {
                anchors.fill: parent
                cursorShape: Qt.PointingHandCursor
                function adjust(x) {
                    if (sound.osd && !sound.osd.microphone)
                        sound.osd.setVolume(Math.max(0, Math.min(1, (x - 47) / Math.max(1, number.x - 59))))
                }
                onPressed: mouse => {
                    island.adjusting = mouse.x >= 40 && mouse.x < number.x && !!sound.osd && !sound.osd.microphone
                    if (island.adjusting) adjust(mouse.x)
                }
                onPositionChanged: mouse => { if (island.adjusting) adjust(mouse.x) }
                onClicked: mouse => { if (sound.osd && (mouse.x < 40 || sound.osd.microphone)) sound.osd.toggleMute() }
                onReleased: island.adjusting = false
                onCanceled: island.adjusting = false
                onWheel: wheel => { if (sound.osd && !sound.osd.microphone) sound.osd.wheel(wheel.angleDelta.y) }
            }
        }
    }
}
