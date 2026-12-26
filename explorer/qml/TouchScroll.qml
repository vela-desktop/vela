// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// The file views reserve mouse drags for files and the selection band.
// Observe the finger above the delegates, including the gaps between them.
// Take the grab only once the finger scrolls.
Item {
    id: scroll
    required property Flickable view
    property alias touch: finger
    property bool stopping: false
    signal sideways(real distance)
    anchors.fill: view

    TouchPress {
        id: finger
        onTouchingChanged: {
            if (touching) {
                scroll.stopping = scroll.view.flicking
                if (scroll.stopping)
                    scroll.view.cancelFlick()
            }
        }
    }

    DragHandler {
        target: null
        acceptedDevices: PointerDevice.TouchScreen
        dragThreshold: Style.touchTolerance
        property bool scrolling: false
        property point last
        function scrollTo(position) {
            const v = scroll.view
            const top = v.originY - v.topMargin
            const bottom = v.originY + v.contentHeight + v.bottomMargin - v.height
            v.contentY = Math.max(top, Math.min(bottom, v.contentY + last.y - position.y))
            if (position.x !== last.x)
                scroll.sideways(last.x - position.x)
            last = position
        }
        onTranslationChanged: if (scrolling) scrollTo(centroid.scenePosition)
        onGrabChanged: (transition, point) => {
            if (transition === PointerDevice.GrabExclusive) {
                scrolling = true
                last = point.scenePressPosition
                scrollTo(point.scenePosition)
            }
            if (!scrolling || (transition !== PointerDevice.UngrabExclusive
                                && transition !== PointerDevice.CancelGrabExclusive))
                return
            scrolling = false
            if (transition === PointerDevice.UngrabExclusive) {
                scrollTo(point.scenePosition)
                if (Math.abs(point.velocity.y) > 100)
                    scroll.view.flick(0, point.velocity.y)
            }
        }
    }
}
