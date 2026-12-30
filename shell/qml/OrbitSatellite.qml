// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// The item beside the clock stays put across app and workspace switches.
// A click reopens Orbit, dragging hands the copy to the receiving client.
Rectangle {
    id: satellite
    objectName: "orbitSatellite"
    required property var relay
    signal resume()
    signal menuRequested()
    readonly property bool pointing: hover.hovered && !press.pressed

    width: 40
    height: 40
    radius: width / 2
    border.width: 2
    border.color: Theme.accent
    color: Theme.taskbar
    visible: relay.holding

    Accessible.role: Accessible.Button
    Accessible.name: relay.fileCount > 1 ? qsTr("%n file(s)", "", relay.fileCount)
        : relay.fileCount ? relay.fileName : qsTr("Text")
    Accessible.description: qsTr("Drag to another app or click to resume")
    Accessible.onPressAction: resume()

    Fill {
        anchors.fill: parent
        anchors.margins: 4
        radius: width / 2
        color: hover.hovered || press.pressed ? Theme.subtleHover : "transparent"
    }
    OrbitGlyph {
        anchors.centerIn: parent
        width: 22
        name: satellite.relay.fileCount ? "file" : "text"
    }
    HoverHandler { id: hover }
    TapHandler {
        id: press
        acceptedButtons: Qt.LeftButton | Qt.RightButton
        onTapped: (eventPoint, button) => {
            if (button === Qt.RightButton) satellite.menuRequested()
            else satellite.resume()
        }
        onLongPressed: satellite.menuRequested()
    }

    OrbitDrag { anchors.fill: parent; relay: satellite.relay }
}
