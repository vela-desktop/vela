// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

// Back and Forward navigation for a window: keyboard shortcuts
// (Alt+Left/Right, keyboard Back/Forward keys) and the mouse's side buttons
// (common/src/navigationbuttons.cpp), whatever has the focus.
Item {
    id: nav

    property QtObject targetWindow: Window.window
    // Set scope to the active tab or page. A press never crosses a
    // change of scope, even if it is waiting for window activation.
    property QtObject scope: targetWindow
    readonly property var route: targetWindow ? Navigation.forWindow(targetWindow) : null
    readonly property bool receiving: enabled && route !== null && route.handler === nav
        && !route.overlay && !!scope
    property var registered: null
    onRouteChanged: {
        if (registered)
            registered.unregisterHandler(nav)
        registered = route
        if (registered)
            registered.registerHandler(nav)
    }
    onScopeChanged: if (route) route.invalidate()
    onEnabledChanged: if (route) route.invalidate()
    onBackEnabledChanged: if (route) route.invalidate()
    onForwardEnabledChanged: if (route) route.invalidate()
    property bool backEnabled: true
    property bool forwardEnabled: true

    signal back()
    signal forward()

    visible: false
    width: 0
    height: 0

    Shortcut {
        sequences: [StandardKey.Back]
        enabled: nav.receiving && nav.backEnabled
        onActivated: nav.back()
    }

    Shortcut {
        sequences: [StandardKey.Forward]
        enabled: nav.receiving && nav.forwardEnabled
        onActivated: nav.forward()
    }

    Connections {
        target: Navigation
        function onBackRequested(window) {
            if (nav.receiving && nav.backEnabled && window && window === nav.targetWindow)
                nav.back()
        }
        function onForwardRequested(window) {
            if (nav.receiving && nav.forwardEnabled && window && window === nav.targetWindow)
                nav.forward()
        }
    }
}
