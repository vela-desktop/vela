// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// On Qt 6.11 MouseArea.containsMouse can stay false when the mouse
// returns to the exact spot where a finger lifted. HoverHandler sees
// the return, but also sees synthetic mouse events during the touch.
MouseArea {
    anchors.fill: parent
    hoverEnabled: true
    readonly property alias touch: finger
    // During a mouse grab the area follows the drag outside its bounds
    // while the hover handler keeps its last position until release.
    readonly property bool pointing: !finger.touching && (pressed ? containsMouse : pointer.hovered)

    TouchPress {
        id: finger
        HoverHandler {
            id: pointer
            acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad | PointerDevice.Stylus
        }
    }
}
