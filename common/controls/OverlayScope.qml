// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

// Modal input lasts through the exit animation. Reversing that animation
// retains the original opener. Never steal focus from a later overlay.
QtObject {
    id: scope
    required property Item owner
    property Item fallback: null
    property var returnPath: []
    property real layer: 1000
    readonly property var host: owner?.Window.window ?? null
    readonly property var route: host ? Navigation.forWindow(host) : null
    readonly property bool current: !!route && route.overlay === owner

    function enter() {
        if (!route)
            return
        if (!current) {
            // The previous dialog may disappear during our entrance.
            // Keep its route back to the original opener as well.
            const previous = route.overlay
            const path = previous?.overlayReturnPath ?? []
            const next = [host.activeFocusItem, ...path]
            returnPath = next.filter((item, index) => item && next.indexOf(item) === index && !contains(item, owner))
            layer = Math.max(1000, (previous?.z ?? 0) + 1)
            route.enter(owner)
        } else {
            route.invalidate()
        }
    }

    function contains(item, ancestor) {
        for (let cursor = item; cursor; cursor = cursor.parent) {
            if (cursor === ancestor)
                return true
        }
        return false
    }

    function usable(item) {
        return item && item.visible && item.enabled && item.Window.window === host
            && (!route.overlay || contains(item, route.overlay))
    }

    function leave() {
        if (!route)
            return
        const restore = current
        route.leave(owner)
        if (restore) {
            const item = returnPath.find(candidate => usable(candidate)) || (usable(fallback) ? fallback : null)
            if (item)
                item.forceActiveFocus(Qt.OtherFocusReason)
        }
        returnPath = []
    }
}
