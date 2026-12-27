// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtQuick.Templates as T

// Stable destination, independent selected and focused states. Use text
// and icon.name for the label and file icon. The trailing slot does not
// take space when empty. Callers own any context actions or drop target.
T.ItemDelegate {
    id: row
    required property string destination
    property NavigationPane pane
    property bool selected: false
    property bool dropHighlight: false
    property alias trailing: tail.data
    property color restColor: Theme.subtleRest
    property color hoverColor: Theme.subtleHover
    property color selectedColor: Theme.subtleHover
    property color pressedColor: Theme.subtlePressed
    readonly property bool expressive: Theme.expressive
    readonly property real amount: down ? Theme.statePressed : hovered ? Theme.stateHover : 0
    readonly property alias radius: surface.radius
    readonly property alias color: surface.color
    property string pressedDestination
    property string spaceDestination
    property bool hasMenu: false
    property TouchPress touch
    signal holdMenu(point position)
    signal activated()
    signal keyboardMenu()

    implicitHeight: 36
    implicitWidth: leftPadding + 16 + spacing + label.implicitWidth + tail.implicitWidth + rightPadding
    width: pane ? pane.rowWidth : implicitWidth
    leftPadding: Theme.inset
    rightPadding: Theme.gap
    topPadding: 0
    bottomPadding: 0
    spacing: 16
    focusPolicy: Qt.TabFocus
    // A synthesized mouse move during a touch can leave ItemDelegate
    // hovered after release, even with the pointer outside this pane.
    hoverEnabled: !touch?.touching

    Accessible.role: Accessible.ListItem
    Accessible.name: text
    Accessible.selectable: true
    Accessible.selected: selected
    Accessible.onPressAction: if (visible && enabled) activated()
    onActiveFocusChanged: {
        if (!activeFocus) spaceDestination = ""
        else if (pane) pane.remember(row)
    }
    onDestinationChanged: if (activeFocus && pane) Qt.callLater(pane.restore)
    onPressed: pressedDestination = destination
    onCanceled: pressedDestination = ""
    onClicked: {
        const current = !pressedDestination || pressedDestination === destination
        pressedDestination = ""
        if (!current || !enabled) return
        // Only the click can belong to a pending touch. Keyboard and
        // accessibility actions can arrive while a finger is still down.
        if (touch && touch.touching) {
            if (touch.moved) return
            if (touch.held()) {
                if (hasMenu) holdMenu(touch.position)
                return
            }
        }
        activated()
    }
    Keys.onPressed: event => {
        if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
            if (!event.isAutoRepeat && enabled) activated()
        } else if (event.key === Qt.Key_Space && touch?.touching) {
            // ItemDelegate would fold Space into the held pointer's click.
            if (!event.isAutoRepeat) spaceDestination = destination
        } else if (hasMenu && (event.key === Qt.Key_Menu
                    || (event.key === Qt.Key_F10 && event.modifiers === Qt.ShiftModifier))) {
            if (!event.isAutoRepeat) keyboardMenu()
        } else if (pane && [Qt.Key_Up, Qt.Key_Down, Qt.Key_Home, Qt.Key_End].includes(event.key)) {
            pane.step(row, event.key)
        } else {
            return
        }
        event.accepted = true
    }

    Keys.onReleased: event => {
        if (event.key !== Qt.Key_Space || !spaceDestination) return
        event.accepted = true
        if (event.isAutoRepeat) return
        const current = spaceDestination === destination
        spaceDestination = ""
        if (current && enabled) activated()
    }

    background: Fill {
        id: surface
        radius: row.expressive ? height / 2 : Theme.radius
        color: row.dropHighlight ? Theme.selectionHover
            : row.expressive
            ? (row.selected ? Theme.mix(Theme.secondaryContainer, Theme.secondaryContainerText, row.amount)
                            : Qt.rgba(Theme.surfaceText.r, Theme.surfaceText.g, Theme.surfaceText.b, row.amount))
            : row.down ? row.pressedColor : row.selected ? row.selectedColor
            : row.hovered ? row.hoverColor : row.restColor
        Rectangle {
            objectName: "selectionBar"
            visible: row.selected && !row.expressive
            anchors.verticalCenter: parent.verticalCenter
            width: 3
            height: row.down ? 10 : 16
            radius: 1.5
            color: Theme.accentFill
        }
        FocusRing { visible: row.visualFocus }
    }
    contentItem: Item {
        Icon {
            id: symbol
            anchors.verticalCenter: parent.verticalCenter
            size: 16
            source: row.icon.name === "" ? "" : Theme.fileIcons + encodeURIComponent(row.icon.name)
        }
        Text {
            id: label
            objectName: "label"
            x: symbol.width + row.spacing
            width: Math.max(0, tail.x - x)
            anchors.verticalCenter: parent.verticalCenter
            text: row.text
            textFormat: Text.PlainText
            color: row.expressive && row.selected ? Theme.legibleOn(surface.color, Theme.secondaryContainerText) : Theme.text
            font.pixelSize: Theme.fontBody
            font.weight: row.expressive && row.selected ? Theme.weightLabel : Font.Normal
            elide: Text.ElideRight
        }
        Row {
            id: tail
            anchors { right: parent.right; verticalCenter: parent.verticalCenter }
        }
    }
}
