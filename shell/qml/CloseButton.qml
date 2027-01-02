// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// Shared by preview cards and the file dialogs. A desktop thumbnail
// needs a dark backing even at rest so the cross reads over wallpaper.
Fill {
    id: button
    property alias pixelSize: glyph.font.pixelSize
    property alias ink: glyph.color
    property color rest: "#00c42b1c"
    readonly property alias hovered: mouse.containsMouse
    signal pressed()
    signal clicked()
    width: 28
    height: 24
    color: hovered ? "#c42b1c" : rest

    Text {
        id: glyph
        anchors.centerIn: parent
        text: "✕"
        color: button.hovered ? "white" : Theme.text
        font.pixelSize: 12
    }
    MouseArea {
        id: mouse
        anchors.fill: parent
        hoverEnabled: true
        onPressed: button.pressed()
        onClicked: button.clicked()
    }
}
