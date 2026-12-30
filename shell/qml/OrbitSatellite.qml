// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// The item beside the clock stays put across app and workspace switches.
// A click reopens Orbit, dragging hands the copy to the receiving client.
Rectangle {
    id: satellite
    objectName: "orbitSatellite"
    signal resume()
    signal menuRequested()
    readonly property bool pointing: hover.hovered && !press.pressed

    width: 40
    height: 40
    radius: width / 2
    border.width: 2
    border.color: Theme.accent
    color: Theme.taskbar
    visible: Relay.holding

    Accessible.role: Accessible.Button
    Accessible.name: Relay.fileCount > 1 ? qsTr("%n file(s)", "", Relay.fileCount)
        : Relay.fileCount ? Relay.fileName : qsTr("Text")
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
        name: Relay.fileCount ? "file" : "text"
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

    OrbitDrag { anchors.fill: parent }
}
