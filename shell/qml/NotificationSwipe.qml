// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// Claim a drag in either direction, including one starting on an action.
// Only a completed swipe to the right dismisses the popup.
DragHandler {
    id: swipe
    required property Translate offset
    signal started()
    signal dismissed()
    target: null
    acceptedDevices: PointerDevice.TouchScreen
    dragThreshold: Style.touchTolerance
    readonly property Eased restore: Eased { target: swipe.offset; property: "x"; to: 0 }
    onActiveChanged: {
        if (active) {
            restore.stop()
            started()
        }
    }
    onTranslationChanged: {
        if (active)
            offset.x = Math.max(0, activeTranslation.x)
    }
    // Qt can report UngrabExclusive after CancelGrabExclusive too.
    // The last update may still be queued when the finger lifts.
    property bool swiping: false
    onGrabChanged: (transition, point) => {
        if (transition === PointerDevice.GrabExclusive)
            swiping = true
        if (!swiping || !enabled || (transition !== PointerDevice.UngrabExclusive
                                    && transition !== PointerDevice.CancelGrabExclusive))
            return
        swiping = false
        const dx = point.scenePosition.x - point.scenePressPosition.x
        const dy = point.scenePosition.y - point.scenePressPosition.y
        if (transition === PointerDevice.UngrabExclusive && dx >= parent.width * 0.3 && dx > Math.abs(dy))
            dismissed()
        else
            restore.restart()
    }
}
