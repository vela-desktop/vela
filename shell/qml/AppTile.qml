// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// A Start menu tile: icon and name.
Item {
    id: root

    required property int index
    required property string name
    required property string iconName
    required property string comment
    property bool current: false
    property url launcherUrl
    // A pinned tile: its desktop id, for reordering by dragging inside Start
    // (docs/start-menu.md §6); what tells it from a pin of the same name
    // (§5.5), under the name.
    property string pinId
    property string secondLine
    readonly property bool dragging: launcherDrag.active
    signal launcherDropped()

    Accessible.role: Accessible.Button
    Accessible.name: name
    Accessible.description: secondLine
    Accessible.selected: current

    Drag.active: launcherDrag.active
    Drag.dragType: Drag.Automatic
    Drag.supportedActions: Qt.CopyAction
    Drag.proposedAction: Qt.CopyAction
    Drag.mimeData: pinId !== "" ? { "text/uri-list": launcherUrl.toString(), "application/x-vela-start-pin": pinId }
                                : { "text/uri-list": launcherUrl.toString() }
    Drag.onDragFinished: action => { if (action === Qt.CopyAction) root.launcherDropped() }

    DragHandler {
        id: launcherDrag
        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad | PointerDevice.Stylus
        enabled: root.launcherUrl.toString() !== ""
        acceptedButtons: Qt.LeftButton
        target: null
    }

    signal activated()
    signal contextRequested(real x, real y) // right button, in the tile's coordinates

    // Expressive (startmenu-variant=expressive, which StartMenu passes):
    // Vela's large corners (Theme.shapeLarge), M3's state layers of on
    // surface, the keyboard's tile in secondary container with its own state
    // layers (M3's selected list item; the shape is Vela's choice).
    property bool expressive: false
    // The radius of the shape the tile sits in (the expressive pinned apps'
    // container), 0 for none: its fill, 3 inside, follows it.
    property real containerRadius: 0
    readonly property real stateLayer: mouse.pressed ? Theme.statePressed : mouse.containsMouse ? Theme.stateHover : 0
    readonly property color layerColor: current ? Theme.secondaryContainerText : Theme.surfaceText

    Fill {
        objectName: "appTileFill"
        anchors.fill: parent
        anchors.margins: 3
        radius: Theme.nested(root.containerRadius, 3, root.expressive ? Theme.shapeLarge : Theme.radius)
        color: root.expressive
            ? (root.current ? Theme.mix(Theme.secondaryContainer, Theme.secondaryContainerText, root.stateLayer)
                            : Qt.rgba(root.layerColor.r, root.layerColor.g, root.layerColor.b, root.stateLayer))
            : mouse.pressed ? Theme.subtlePressed : mouse.containsMouse || root.current ? Theme.subtleHover : Theme.subtleRest
        border.width: root.current && !root.expressive ? 1 : 0
        border.color: Theme.stroke
    }

    Column {
        objectName: "appTileContent"
        anchors.centerIn: parent
        width: parent.width - 12
        spacing: 8
        scale: mouse.pressed ? 1 - 0.08 * Theme.motion : 1

        Behavior on scale { Eased {} }

        Icon {
            anchors.horizontalCenter: parent.horizontalCenter
            name: root.iconName
            size: 36
            smooth: true
            mipmap: true
        }

        Text {
            objectName: "appTileLabel"
            width: parent.width
            text: root.name
            color: root.expressive && root.current ? Theme.secondaryContainerText : Theme.text
            Behavior on color { enabled: root.expressive; ColorFade {} }
            font.pixelSize: Theme.fontCaption
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            maximumLineCount: root.secondLine !== "" ? 1 : 2
            elide: Text.ElideRight
        }
        Text {
            objectName: "appTileSecondLine"
            width: parent.width
            visible: root.secondLine !== ""
            text: root.secondLine
            color: Theme.textSecondary
            font.pixelSize: Theme.fontCaption - 1
            horizontalAlignment: Text.AlignHCenter
            elide: Text.ElideRight
        }
    }

    MouseArea {
        id: mouse
        anchors.fill: parent
        hoverEnabled: true
        acceptedButtons: Qt.LeftButton | Qt.RightButton
        TouchPress { id: touch; inFlickable: true }
        onClicked: mouse => {
            if (mouse.button === Qt.RightButton)
                root.contextRequested(mouse.x, mouse.y)
            else
                touch.choose(root.activated, () => root.contextRequested(mouse.x, mouse.y))
        }
    }
}
