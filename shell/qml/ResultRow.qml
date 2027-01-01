// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// A row of Start's search results (docs/start-menu.md §4.3, §5.3): the icon
// (32) and the title in full, and a dimmed second line when there is one.
// A click activates it; the right button asks for its menu; an app's row
// can be dragged out as its launcher (onto the desktop or the taskbar),
// like a tile.
ListItem {
    id: row

    required property int index
    required property string kind
    required property string resultId
    required property string title
    required property string subtitle
    required property string iconName
    // The keyboard's row (Start's selection).
    property bool current: false
    property bool running: false
    property string keyHint
    readonly property string description: running ? [subtitle, qsTr("Open")].filter(Boolean).join(" · ") : subtitle
    property url launcherUrl
    readonly property bool dragging: launcherDrag.active
    signal activated()
    signal contextRequested(real x, real y) // in the row's coordinates
    signal launcherDropped()

    height: description !== "" ? 56 : 48
    checked: current
    padding: 0
    leftPadding: 12
    rightPadding: 12
    Accessible.role: Accessible.ListItem
    Accessible.name: title
    Accessible.description: description
    Accessible.selected: current

    Drag.active: launcherDrag.active
    Drag.dragType: Drag.Automatic
    Drag.supportedActions: Qt.CopyAction
    Drag.proposedAction: Qt.CopyAction
    Drag.mimeData: ({ "text/uri-list": launcherUrl.toString() })
    Drag.onDragFinished: action => { if (action === Qt.CopyAction) row.launcherDropped() }

    DragHandler {
        id: launcherDrag
        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad | PointerDevice.Stylus
        enabled: row.launcherUrl.toString() !== ""
        acceptedButtons: Qt.LeftButton
        target: null
    }

    TapHandler {
        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad | PointerDevice.Stylus
        acceptedButtons: Qt.RightButton
        onTapped: eventPoint => row.contextRequested(eventPoint.position.x, eventPoint.position.y)
    }

    TouchPress { id: touch; inFlickable: true }
    onClicked: touch.choose(row.activated, () => row.contextRequested(touch.position.x, touch.position.y))

    contentItem: Item {
        WindowIcon {
            id: icon
            objectName: "resultIcon"
            anchors.verticalCenter: parent.verticalCenter
            forWindow: row.kind === "window"
            identifier: row.resultId
            name: row.iconName
            size: 32
            smooth: true
            mipmap: true
        }
        Column {
            anchors {
                left: icon.right
                leftMargin: 12
                right: hint.left
                rightMargin: hint.visible ? 10 : 0
                verticalCenter: parent.verticalCenter
            }
            spacing: 2

            Text {
                objectName: "resultTitle"
                width: parent.width
                text: row.title
                color: row.expressive && row.selected ? Theme.secondaryContainerText : Theme.text
                font.pixelSize: Theme.fontBody
                font.weight: row.font.weight
                elide: Text.ElideRight
            }
            Text {
                objectName: "resultSubtitle"
                width: parent.width
                visible: text !== ""
                text: row.description
                color: Theme.textSecondary
                font.pixelSize: Theme.fontCaption
                elide: Text.ElideRight
            }
        }
        Fill {
            id: hint
            anchors { right: parent.right; verticalCenter: parent.verticalCenter }
            visible: row.keyHint !== ""
            width: visible ? keyLabel.implicitWidth + 16 : 0
            height: keyLabel.implicitHeight + 4
            color: Theme.subtlePressed
            radius: 5
            Text {
                id: keyLabel
                anchors.centerIn: parent
                text: row.keyHint
                font.pixelSize: Theme.fontCaption
                font.weight: Font.DemiBold
                color: Theme.text
            }
        }
    }
}
