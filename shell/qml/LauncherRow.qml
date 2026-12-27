// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

ListItem {
    id: row

    required property int index
    required property string iconName
    // The keyboard's row (Start's selection).
    property bool current: false
    property url launcherUrl
    readonly property bool dragging: launcherDrag.active
    signal activated()
    signal contextRequested(real x, real y) // in the row's coordinates
    signal launcherDropped()

    checked: current
    padding: 0
    leftPadding: 12
    rightPadding: 12
    Accessible.role: Accessible.ListItem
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
}
