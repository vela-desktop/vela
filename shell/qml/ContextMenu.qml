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
    readonly property var appMenus: AppMenus
    readonly property var shell: Shell

    function screenNamed(name) {
        return Qt.application.screens.find(s => s.name === name)
    }

    Connections {
        target: Menus
        function onOpenRequested(entries, x, y, options) {
            if (!options || !options.bar) {
                root.appMenus.closed() // this one takes the place of an app's menu
            }
            stack.open(entries, x, y, options)
        }
        function onCloseRequested() {
            stack.closeAll(true)
        }
    }

    // The window menu asked for by the compositor: right click on the title
    // bar, Alt+Space, apps that ask for it (show_window_menu).
    Connections {
        target: root.shell
        function onWindowMenuRequested(window, output, x, y, maximized, resizable, keyboard) {
            Menus.open(Menus.windowEntries(maximized, false, resizable, action => root.shell.windowAction(window, action), window),
                x, y, { screen: output, keyboard: keyboard })
        }
    }

    // A menu of the app's menu bar, in the title bar (docs/renderer.md §9.7):
    // under its entry, or over the bar without room below.
    Connections {
        target: root.appMenus
        function onMenuReady(menu, entries) {
            if (!root.screenNamed(menu.screen)) {
                root.appMenus.closed() // unplugged while the app was answering
                return
            }
            const convert = list => list.map(e => e.separator ? { separator: true } : {
                text: e.text,
                icon: e.icon,
                shortcut: e.shortcut,
                enabled: e.enabled && (!e.submenu || e.children.length > 0),
                checked: e.checkable ? e.checked : undefined,
                radio: e.radio,
                children: e.submenu ? convert(e.children) : undefined,
                action: () => root.appMenus.choose(menu, e.id)
            })
            // An empty one opens all the same, to go on along the bar from it.
            const list = entries.length > 0 ? convert(entries) : [{ text: qsTr("Empty"), enabled: false }]
            Menus.open(list, menu.x, menu.bottom, {
                screen: menu.screen, keyboard: menu.keyboard, flipY: menu.top,
                bar: { id: menu.id, y: menu.top, height: menu.bottom - menu.top, entries: menu.bar },
                onClosed: () => root.appMenus.closed()
            })
        }
        function onDismissed() {
            stack.closeAll(false)
        }
    }

    MenuStack {
        id: stack
        anchors.fill: parent
        onOpening: options => {
            // The requested output, or the main one (the output stays the last
            // one until changed).
            const screen = root.screenNamed(options.screen || root.shell.primaryScreen)
            // By name: every look at the list gives other objects.
            if (screen && (!root.screen || screen.name !== root.screen.name)) {
                root.visible = false // on another output: a new surface
                root.shell.placeOnScreen(root, screen.name)
            }
            Menus.isOpen = true
            root.visible = true
        }
        onBarEntryRequested: id => root.appMenus.select(id)
        onBarStepRequested: direction => root.appMenus.step(direction)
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
