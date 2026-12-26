// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

// A toplevel starts hidden, so the caller can install the renderer and
// register its native role before the first frame. Activation belongs to
// this window even when several share the same engine and appearance.
Window {
    id: window

    readonly property var inputRoute: Navigation.forWindow(window)
    readonly property bool inputBlocked: inputRoute.overlay !== null
    property bool allowGlass: false
    readonly property color material: active ? Theme.background : Theme.backgroundInactive
    readonly property bool wantsBlur: allowGlass && material.a < 1
    readonly property real outputScale: Screen.devicePixelRatio
    readonly property var glass: wantsBlur ? [Qt.rect(0, 0, width, height)] : []
    visible: false
    color: wantsBlur ? Theme.panel(window, material) : Theme.opaque(material)

    // Request from the material, never from the opaque fallback color.
    onGlassChanged: {
        if (allowGlass || hadGlass) {
            Effects.setBlur(window, glass)
            hadGlass = wantsBlur
        }
    }
    property bool hadGlass: false
}
