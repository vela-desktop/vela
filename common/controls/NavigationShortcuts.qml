// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

// Back and Forward navigation for a window: keyboard shortcuts
// (Alt+Left/Right, keyboard Back/Forward keys) and the mouse's side buttons
// (common/src/navigationbuttons.cpp), whatever has the focus.
Item {
    id: nav

    property QtObject targetWindow: Window.window
    property bool backEnabled: true
    property bool forwardEnabled: true

    signal back()
    signal forward()

    visible: false
    width: 0
    height: 0

    Shortcut {
        sequences: [StandardKey.Back]
        enabled: nav.backEnabled
        onActivated: nav.back()
    }

    Shortcut {
        sequences: [StandardKey.Forward]
        enabled: nav.forwardEnabled
        onActivated: nav.forward()
    }

    Connections {
        target: Navigation
        function onBackRequested(window) {
            if (nav.backEnabled && window && window === nav.targetWindow)
                nav.back()
        }
        function onForwardRequested(window) {
            if (nav.forwardEnabled && window && window === nav.targetWindow)
                nav.forward()
        }
    }
}
