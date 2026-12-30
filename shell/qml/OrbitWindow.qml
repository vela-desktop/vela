// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

Item {
    id: tile

    required property var entry
    required property int number
    required property bool current
    required property bool highlighted
    required property bool hit
    required property int captionHeight
    required property string query
    required property bool carrying
    property string relayAction: ""
    signal chosen()
    readonly property string identifier: entry ? entry.id : ""
    readonly property string title: entry ? entry.title || entry.appId : ""
    readonly property bool hot: current || pointer.containsMouse || hoverTarget.containsDrag
    required property int revision

    objectName: "orbitWindow-" + number
    Accessible.role: Accessible.Button
    Accessible.name: title
    Accessible.description: qsTr("Shift+%1").arg(number)
    Accessible.selected: current
    Accessible.onPressAction: chosen()
    opacity: !query || hit || hot ? 1 : 0.2
    Behavior on opacity { Eased { duration: Theme.fast } }

    Rectangle {
        id: frame
        width: parent.width
        height: parent.height - tile.captionHeight
        color: Theme.taskbar
        radius: 6
        border.color: Theme.stroke

        WindowIcon {
            visible: picture.status !== Image.Ready
            anchors.centerIn: parent
            identifier: tile.identifier
            size: Math.min(42, parent.height * 0.55)
        }
        RoundClip {
            anchors.centerIn: parent
            width: picture.paintedWidth
            height: picture.paintedHeight
            radius: frame.radius
            Image {
                id: picture
                anchors.centerIn: parent
                width: frame.width
                height: frame.height
                source: tile.revision ? "image://thumbnail/" + tile.identifier + "/" + tile.revision : ""
                cache: false
                fillMode: Image.PreserveAspectFit
            }
        }
        Rectangle {
            visible: tile.hot || tile.carrying || tile.hit
            anchors.fill: parent
            anchors.margins: tile.hit ? -6 : -3
            color: "transparent"
            border.width: tile.hit ? 4 : 2
            border.color: Theme.accent
            opacity: tile.hot || tile.hit ? 1 : 0.6
            radius: frame.radius + 3
        }
    }

    Fill {
        id: numberKey
        anchors { left: parent.left; bottom: parent.bottom }
        width: Math.round(tile.captionHeight * 0.7)
        height: width
        radius: 5
        color: tile.highlighted || tile.hot || tile.carrying ? Theme.accent : Theme.text
        Text {
            anchors.centerIn: parent
            text: tile.number
            font.pixelSize: Math.max(Theme.fontCaption, Math.round(numberKey.height * 0.56))
            font.weight: Font.Bold
            color: Theme.readableOn(numberKey.color, Theme.light ? "#ffffff" : "#000000")
        }
    }
    Text {
        anchors { left: numberKey.right; leftMargin: 7; right: action.left; rightMargin: 5; verticalCenter: numberKey.verticalCenter }
        text: tile.title
        textFormat: Text.PlainText
        elide: Text.ElideRight
        color: Theme.text
        font.pixelSize: Math.max(Theme.fontBody, Math.round(numberKey.height * 0.58))
    }
    Text {
        id: action
        anchors { right: parent.right; verticalCenter: numberKey.verticalCenter }
        text: tile.carrying || hoverTarget.containsDrag ? tile.relayAction || qsTr("Open") : ""
        width: Math.min(implicitWidth, tile.width * 0.4)
        elide: Text.ElideRight
        font.pixelSize: Theme.fontCaption
        font.weight: Font.DemiBold
        color: Theme.accent
    }
    OrbitDrop {
        id: hoverTarget
        anchors.fill: parent
        spring: true
        onOpenRequested: tile.chosen()
    }
    MouseArea {
        id: pointer
        anchors.fill: parent
        hoverEnabled: true
        cursorShape: Qt.PointingHandCursor
        onClicked: tile.chosen()
    }
}
