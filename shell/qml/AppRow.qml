// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// A row of Start's "All apps" (docs/start-menu.md §5.3): the letter of its
// group in a narrow column on the left (on the first row of the letter
// only), the icon (32), the name in full a step above the body size, the
// line that tells it from an app of the same name (§5.5), and "New" (§5.6).
// A click launches it; the right button asks for its menu; it can be
// dragged out as its launcher, or onto the pinned apps (§6).
ListItem {
    id: row

    required property int index
    required property string appId
    required property string name
    required property string iconName
    required property string letter
    required property bool firstOfLetter
    required property string secondLine
    required property bool isNew
    // The keyboard's row (Start's selection).
    property bool current: false
    property url launcherUrl
    // While dragged: Start's pinned apps take it (application/x-vela-start-pin).
    readonly property bool dragging: launcherDrag.active
    signal contextRequested(real x, real y) // in the row's coordinates
    signal launcherDropped()

    height: secondLine !== "" ? 56 : 48
    checked: current
    padding: 0
    leftPadding: 4
    rightPadding: 12
    Accessible.role: Accessible.ListItem
    Accessible.name: isNew ? qsTr("%1, new").arg(name) : name
    Accessible.description: secondLine
    Accessible.selected: current

    Drag.active: launcherDrag.active
    Drag.dragType: Drag.Automatic
    Drag.supportedActions: Qt.CopyAction
    Drag.proposedAction: Qt.CopyAction
    Drag.keys: ["text/uri-list", "application/x-vela-start-pin"]
    Drag.mimeData: ({ "text/uri-list": launcherUrl.toString(), "application/x-vela-start-pin": appId })
    Drag.onDragFinished: action => { if (action === Qt.CopyAction) row.launcherDropped() }

    DragHandler {
        id: launcherDrag
        enabled: row.launcherUrl.toString() !== ""
        acceptedButtons: Qt.LeftButton
        target: null
    }

    TapHandler {
        acceptedButtons: Qt.RightButton
        onTapped: eventPoint => row.contextRequested(eventPoint.position.x, eventPoint.position.y)
    }

    contentItem: Item {
        Text {
            id: letterColumn
            objectName: "appRowLetter"
            width: 28
            anchors.verticalCenter: parent.verticalCenter
            horizontalAlignment: Text.AlignHCenter
            text: row.firstOfLetter ? row.letter : ""
            color: Theme.textSecondary
            font.pixelSize: Theme.fontBody
            font.weight: Font.DemiBold
        }
        Icon {
            id: icon
            anchors { left: letterColumn.right; leftMargin: 8; verticalCenter: parent.verticalCenter }
            name: row.iconName
            size: 32
            smooth: true
            mipmap: true
        }
        Column {
            anchors {
                left: icon.right
                leftMargin: 12
                right: newLabel.visible ? newLabel.left : parent.right
                rightMargin: newLabel.visible ? 8 : 0
                verticalCenter: parent.verticalCenter
            }
            spacing: 2

            Text {
                objectName: "appRowName"
                width: parent.width
                text: row.name
                color: row.expressive && row.selected ? Theme.secondaryContainerText : Theme.text
                font.pixelSize: Theme.fontBody + 1
                elide: Text.ElideRight
            }
            Text {
                objectName: "appRowSecondLine"
                width: parent.width
                visible: text !== ""
                text: row.secondLine
                color: Theme.textSecondary
                font.pixelSize: Theme.fontCaption
                elide: Text.ElideRight
            }
        }
        // "New", at the end of the row.
        Rectangle {
            id: newLabel
            objectName: "appRowNew"
            visible: row.isNew
            anchors { right: parent.right; verticalCenter: parent.verticalCenter }
            width: newText.implicitWidth + 12
            height: newText.implicitHeight + 4
            radius: height / 2
            color: row.expressive ? Theme.primaryContainer : Theme.accentFill
            Text {
                id: newText
                anchors.centerIn: parent
                text: qsTr("New")
                color: row.expressive ? Theme.primaryContainerText : Theme.accentText
                font.pixelSize: Theme.fontCaption
                font.weight: Font.DemiBold
            }
        }
    }
}
