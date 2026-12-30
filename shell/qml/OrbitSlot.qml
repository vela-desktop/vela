// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

Item {
    id: slot

    required property var entry
    required property int diameter
    required property bool current
    required property bool shiftHeld
    required property string keyLabel
    signal chosen()
    signal contextRequested(real x, real y)

    readonly property bool hot: current || mouse.containsMouse
    readonly property bool launcher: !!entry.id
    height: diameter + 5 + label.height
    Accessible.role: Accessible.Button
    Accessible.name: label.text
    Accessible.description: [entry.secondLine, qsTr("Shift+%1").arg(keyLabel)].filter(Boolean).join(", ")
    Accessible.selected: current
    Accessible.onPressAction: chosen()

    Fill {
        id: button
        anchors.horizontalCenter: parent.horizontalCenter
        width: slot.diameter
        height: width
        radius: slot.launcher ? width * 0.26 : width / 2
        scale: mouse.pressed ? 1 - 0.06 * Theme.motion : slot.hot ? 1 + 0.065 * Theme.motion : 1
        Behavior on scale { Eased { duration: Theme.fast } }
        color: slot.launcher ? Theme.taskbar : slot.hot ? Theme.subtlePressed : Theme.subtleHover
        border.color: slot.hot ? Theme.accent : slot.launcher ? Theme.stroke : Theme.textSecondary
        border.width: 1

        Rectangle {
            visible: slot.current
            anchors.fill: parent
            anchors.margins: -5
            color: "transparent"
            radius: slot.launcher ? width / 3 : width / 2
            border.width: 2
            border.color: Theme.accent
        }
        Icon {
            visible: slot.launcher
            anchors.centerIn: parent
            size: Math.round(slot.diameter * 0.78)
            name: visible ? slot.entry.iconName || "application-x-executable" : ""
            mipmap: true
        }
        OrbitGlyph {
            visible: !slot.launcher
            anchors.centerIn: parent
            width: Math.round(slot.diameter * 0.48)
            name: slot.entry.glyph || ""
        }
        Fill {
            id: keycap
            anchors { right: parent.right; top: parent.top; rightMargin: -10; topMargin: -6 }
            width: Math.max(22, Math.round(slot.diameter * 0.3))
            height: width
            radius: 5
            color: slot.shiftHeld ? Theme.accent : Theme.taskbar
            border.color: slot.shiftHeld ? "transparent" : Theme.stroke
            Text {
                anchors.centerIn: parent
                text: slot.keyLabel
                font.pixelSize: Math.max(Theme.fontCaption, Math.round(keycap.width * 0.56))
                font.weight: Font.Bold
                color: slot.shiftHeld ? Theme.readableOn(Theme.accent, "black") : Theme.textSecondary
            }
        }
    }

    Text {
        id: label
        anchors { top: button.bottom; topMargin: 5; horizontalCenter: parent.horizontalCenter }
        width: parent.width
        text: slot.entry.name
        textFormat: Text.PlainText
        elide: Text.ElideRight
        horizontalAlignment: Text.AlignHCenter
        color: slot.hot ? Theme.accent : Theme.text
        font.pixelSize: Math.max(Theme.fontBody, Math.round(slot.diameter * 0.17))
    }
    MouseArea {
        id: mouse
        anchors.fill: parent
        acceptedButtons: Qt.LeftButton | Qt.RightButton
        hoverEnabled: true
        cursorShape: Qt.PointingHandCursor
        onPressAndHold: event => { if (slot.launcher) slot.contextRequested(event.x, event.y) }
        onClicked: event => {
            if (event.button === Qt.LeftButton) slot.chosen()
            else slot.contextRequested(event.x, event.y)
        }
    }
}
