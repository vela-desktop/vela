// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

// A passive observer on a Button or MouseArea. Let the control take its
// usual press and cancellation (including a Flickable stealing the grab).
// Its click handler can open the same menu as a right click on release.
// No timer or action during the hold, so the finger cannot hit a menu item.
PointHandler {
    id: press
    acceptedDevices: PointerDevice.TouchScreen
    target: null

    property bool touching: false
    property bool moved: false
    property point origin
    property point position
    property double began: 0
    property double sequence: 0
    property int delay: 0
    property real tolerance: 0
    property var previousTap: null

    function held() {
        return touching && !moved && delay > 0 && TouchEvents.elapsed(began) >= delay
    }
    function choose(click, menu) {
        if (touching && moved)
            return
        if (held())
            menu()
        else
            click()
    }
    // Files and desktop icons open on the second release. A mouse double
    // click would open on the second press, before it could become a hold.
    // The desktop also supplies a window activation count for seats
    // without keyboard focus events.
    function doubleTap(key, context) {
        const last = previousTap
        previousTap = null
        if (!touching || moved || held())
            return false
        // A press anywhere else, even in the gap between icons, breaks a pair.
        if (last && last.key === key && last.context === context && ((sequence - last.sequence) >>> 0) === 1
                && ((began - last.time) >>> 0) <= Style.touchDoubleTapTime
                && Math.hypot(origin.x - last.x, origin.y - last.y) <= 2 * tolerance)
            return true
        previousTap = { key: key, context: context, sequence: sequence, time: began, x: origin.x, y: origin.y }
        return false
    }
    function clear() {
        if (!active)
            touching = false
    }
    onActiveChanged: {
        if (active) {
            delay = Style.touchHoldTime
            tolerance = Style.touchTolerance
            origin = point.scenePressPosition
            position = point.pressPosition
            moved = false
            touching = true
        } else {
            // The control may receive its click after the passive ungrab
            // in the same event. Keep the device until dispatch ends.
            Qt.callLater(clear)
        }
    }
    onPointChanged: {
        if (active && !moved && Math.hypot(point.scenePosition.x - origin.x,
                                          point.scenePosition.y - origin.y) > tolerance) {
            moved = true
            previousTap = null
        }
    }
    onGrabChanged: (transition, contact) => {
        if (transition === PointerDevice.GrabPassive) {
            sequence = TouchEvents.observe(parent)
            began = contact.timestamp
        }
    }
    onCanceled: previousTap = null
}
