// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// Places provides quick-access folders, recent and favorite files, and
// drives. Each page supplies its actions and the details beside the icon.
Fill {
    id: tile
    required property var modelData
    property alias iconSize: icon.size
    property alias iconX: icon.x
    property alias acceptedButtons: area.acceptedButtons
    property string touchKey: modelData.path
    signal activated()
    signal middleClicked()
    signal contextRequested(point position)

    width: 220
    color: area.containsMouse ? Theme.hoverLayer : Theme.restLayer
    Accessible.role: Accessible.ListItem
    Accessible.name: tile.modelData.name

    Icon {
        id: icon
        x: 10
        anchors.verticalCenter: parent.verticalCenter
        size: 40
        source: Theme.fileIcons + encodeURIComponent(tile.modelData.icon)
    }
    OpenArea {
        id: area
        anchors.fill: parent
        itemKey: tile.touchKey
        touch: finger
        TouchPress { id: finger; inFlickable: true }
        onActivated: tile.activated()
        onMiddleClicked: tile.middleClicked()
        onContextRequested: p => tile.contextRequested(p)
    }
}
