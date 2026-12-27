// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound

import QtQuick
import Vela.Controls

// The file views reserve mouse drags for files and the selection band.
// Observe the finger above the delegates, including the gaps between them.
// Keep a position per contact. Adding or removing a finger changes
// the center of the gesture, but must never scroll the folder.
Item {
    id: scroll
    required property Flickable viewport
    required property list<Item> bars
    property alias touch: finger
    property bool stopping: false
    signal sideways(real distance)
    anchors.fill: viewport

    // Let each bar handle its own contacts, even if a different
    // finger is already resting on a file.
    containmentMask: QtObject {
        function contains(position: point): bool {
            if (position.x < 0 || position.x >= scroll.width || position.y < 0 || position.y >= scroll.height)
                return false
            for (const bar of scroll.bars) {
                if (bar.visible && bar.contains(bar.mapFromItem(scroll, position)))
                    return false
            }
            return true
        }
    }

    TouchPress {
        id: finger
        onActiveChanged: {
            if (active) {
                scroll.stopping = scroll.viewport.flicking
                if (scroll.stopping)
                    scroll.viewport.cancelFlick()
            }
        }
    }

    // Sibling PointHandlers follow distinct contacts. The delegate can
    // still receive a release after a passive grab, so a scroll with
    // either finger must also cancel the pending tap.
    property bool scrolling: false
    property bool multiple: false

    component ScrollPoint: PointHandler {
        required property PointHandler other
        target: null
        acceptedDevices: PointerDevice.TouchScreen
        property point last

        function moveTo(position: point) {
            const dx = last.x - position.x
            const dy = last.y - position.y
            if (!dx && !dy)
                return
            if (!scroll.scrolling) {
                if (Math.hypot(dx, dy) <= Style.touchTolerance)
                    return
                scroll.scrolling = true
            }
            // A finger can lift and press a file again while the other
            // keeps scrolling. That new press must not select it either.
            finger.moved = true
            finger.previousTap = null
            last = position
            const count = other.active ? 2 : 1
            const v = scroll.viewport
            const top = v.originY - v.topMargin
            const bottom = v.originY + v.contentHeight + v.bottomMargin - v.height
            v.contentY = Math.max(top, Math.min(bottom, v.contentY + dy / count))
            if (dx)
                scroll.sideways(dx / count)
        }
        onActiveChanged: {
            if (active) {
                last = point.scenePressPosition
                scroll.multiple = other.active
                if (!other.active)
                    scroll.scrolling = false
            }
        }
        onPointChanged: if (active) moveTo(point.scenePosition)
        onGrabChanged: (transition, contact) => {
            // A single finger's release velocity cannot represent a pair.
            if (transition === PointerDevice.UngrabPassive && contact.state === EventPoint.Released
                    && scroll.scrolling && !scroll.multiple) {
                moveTo(contact.scenePosition)
                if (Math.abs(contact.velocity.y) > 100)
                    scroll.viewport.flick(0, contact.velocity.y)
            }
        }
    }

    ScrollPoint { id: first; other: second }
    ScrollPoint { id: second; other: first }
}
