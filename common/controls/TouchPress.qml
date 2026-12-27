// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

// A passive observer on a Button or MouseArea. Let the control take its
// usual press and cancellation (including a Flickable stealing the grab).
// Its click handler can open the same menu as a right click on release.
// No timer or action during the hold, so the finger cannot hit a menu item.
// A handler directly on a MouseArea makes Qt deliver every mouse
// button to it, even those excluded by acceptedButtons.
Item {
    id: press
    anchors.fill: parent

    readonly property alias active: finger.active
    property bool touching: false
    property int contactId: -1
    property bool inFlickable: false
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
    // Vela numbers contacts across the seat. A tap on the taskbar can
    // leave Files focused but still creates a gap. Qt's synthetic input
    // reuses ids, and other compositors need not assign them in order.
    function follows(id) {
        return contactId === id || contactId === ((id + 1) & 0x7fffffff) || !Effects.hasVelaSurfaceDiscovery()
    }
    // Files and desktop icons open on the second release. A mouse double
    // click would open on the second press, before it could become a hold.
    // The desktop also tracks app activations while it lacks focus.
    function doubleTap(key, context) {
        const last = previousTap
        previousTap = null
        if (!touching || moved || held())
            return false
        // A press anywhere else, even in the gap between icons, breaks a pair.
        if (last && last.key === key && last.context === context && ((sequence - last.sequence) >>> 0) === 1
                && follows(last.contactId)
                && ((began - last.time) >>> 0) <= Style.touchDoubleTapTime
                && Math.hypot(origin.x - last.x, origin.y - last.y) <= 2 * tolerance)
            return true
        previousTap = { key: key, context: context, sequence: sequence, contactId: contactId,
                        time: began, x: origin.x, y: origin.y }
        return false
    }
    function clear() {
        if (!finger.active) {
            contactId = -1
            touching = false
        }
    }
    PointHandler {
        id: finger
        acceptedDevices: PointerDevice.TouchScreen
        target: null
        onActiveChanged: {
            if (active) {
                press.delay = Style.touchHoldTime
                press.tolerance = Style.touchTolerance
                press.origin = point.scenePressPosition
                press.position = point.pressPosition
                press.moved = false
                press.touching = true
            } else {
                // The control may receive its click after the passive ungrab
                // in the same event. Keep the device until dispatch ends.
                Qt.callLater(press.clear)
            }
        }
        onPointChanged: {
            if (active && !press.moved && Math.hypot(point.scenePosition.x - press.origin.x,
                                                     point.scenePosition.y - press.origin.y) > press.tolerance) {
                press.moved = true
                press.previousTap = null
            }
        }
        onGrabChanged: (transition, contact) => {
            if (transition === PointerDevice.GrabPassive) {
                press.contactId = contact.id
                press.sequence = TouchEvents.observe(press, contact.id, press.inFlickable ? Style.touchTolerance : 0)
                press.began = contact.timestamp
            }
        }
        onCanceled: press.previousTap = null
    }
}
