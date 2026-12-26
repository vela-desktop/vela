// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// The right-click menu window (docs/renderer.md §14): it covers the output
// and is transparent; the menus are a MenuStack inside it. Opened with
// Menus.open().
Window {
    id: root
    visible: false
    color: "transparent"

    Connections {
        target: Menus
        function onOpenRequested(entries, x, y, options) {
            stack.open(entries, x, y, options)
        }
        function onCloseRequested() {
            stack.closeAll(true)
        }
    }

    // The window menu asked for by the compositor: right click on the title
    // bar, Alt+Space, apps that ask for it (show_window_menu).
    Connections {
        target: Shell
        function onWindowMenuRequested(window, output, x, y, maximized, resizable, keyboard) {
            Menus.open(Menus.windowEntries(maximized, false, resizable, action => Shell.windowAction(window, action), window),
                x, y, { screen: output, keyboard: keyboard })
        }
    }

    MenuStack {
        id: stack
        hiddenEntries: Style.hiddenMenuEntries
        fill: Theme.panel(root, Theme.popup)
        anchors.fill: parent
        onOpening: options => {
            // The requested output, or the main one (the output stays the last
            // one until changed).
            const name = options.screen || Shell.primaryScreen
            const screen = Qt.application.screens.find(s => s.name === name)
            if (screen && screen !== root.screen) {
                root.visible = false // on another output: a new surface
                Shell.placeOnScreen(root, screen.name)
            }
            Menus.isOpen = true
            root.visible = true
        }
        onClosed: {
            root.visible = false
            Menus.isOpen = false
        }
        // The blurred background under the open menus (the window covers the
        // output): each one's travel while it slides in, the menu at rest.
        // Expressive: rounded like the menus, as their Shadow also shades the
        // corners inside their box (Shadow.qml), and the compositor blurs
        // wherever the window isn't transparent: a lighter fringe showed past
        // the bottom corners in light mode.
        onAreasChanged: Effects.setBlur(root, areas, Theme.expressive ? Theme.radiusOverlay : 0)
    }

    onActiveChanged: {
        if (!active && visible) {
            stack.closeAll(true)
        }
    }
}
