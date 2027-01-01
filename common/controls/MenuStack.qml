// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound
import QtQuick
import "menufilter.js" as MenuFilter

// A right-click menu and its submenus (docs/renderer.md §14), one MenuPanel
// per level, over the item it fills: a click outside closes them. The shell
// hosts it in a window of its own (ContextMenu.qml), Files inside its window
// (Main.qml). open(entries, x, y, options) takes what Menus.open() does, with
// x and y in this item.
Item {
    id: root
    visible: false
    property alias fallbackFocus: inputScope.fallback
    readonly property var overlayReturnPath: inputScope.returnPath
    OverlayScope {
        id: inputScope
        owner: root
        onCurrentChanged: {
            if (!current && root.visible) {
                hoverTimer.stop()
                root.pending = null
            }
        }
    }
    enabled: inputScope.current
    z: inputScope.layer

    // In a window there is no compositor blur between a menu and the
    // text under it. The shell sets the material for its own surface.
    property color fill: Theme.flyout
    property var hiddenEntries: []
    Connections {
        target: inputScope.route
        enabled: inputScope.current
        function onTabRequested(forward) {
            if (root.panels.length)
                root.panels[root.panels.length - 1].tab(forward)
        }
    }
    property var panels: [] // from the menu to its submenus
    property var options: ({})
    // A submenu to open (or close) when the mouse rests.
    property var pending: null
    readonly property bool isOpen: visible
    // Each panel's box, with its travel while it slides in: what a host blurs.
    property var areas: []

    // There is something to show: the host makes room before the panels.
    signal opening(var options)
    // The menu is gone, before its onClosed. Not when another replaces it.
    signal closed()

    Component {
        id: panelComponent
        MenuPanel { fill: root.fill; hiddenEntries: root.hiddenEntries }
    }

    function open(entries, x, y, opts) {
        const request = opts || {}
        closeAll(false, true)
        // Every entry hidden in Settings: no menu, and nothing taking the
        // next click.
        if (MenuFilter.visible(entries, root.hiddenEntries).length === 0) {
            closeAll(false)
            if (request.onClosed) {
                request.onClosed()
            }
            return
        }
        options = request
        // The shell can move the menu to another window while opening it.
        // Only a replacement on the same window keeps its original opener.
        const previousRoute = inputScope.route
        opening(request)
        if (previousRoute && previousRoute !== inputScope.route)
            previousRoute.leave(root)
        inputScope.enter()
        visible = true
        openLevel(0, entries, {
            anchorX: x, anchorY: y,
            above: !!request.above, centered: !!request.centered, before: !!request.before,
            minWidth: request.minWidth || 0,
            keyboardMode: !!request.keyboard
        }, !!request.keyboard)
    }

    function openLevel(level, entries, properties, selectFirst) {
        closeFrom(level)
        // Passing the array in the creation map converts it to a
        // QVariantList, freezing JS getters before the first binding.
        const panel = panelComponent.createObject(root, Object.assign({
            level: level, initialEntries: () => entries
        }, properties))
        panel.keyboardInput.connect(() => {
            pending = null
            hoverTimer.stop()
        })
        panel.activated.connect((index, button) => {
            const row = panel.visibleEntries[index]
            const entry = button < 0 ? row : row?.iconRow?.[button]
            if (!inputScope.current || !root.visible || root.panels[level] !== panel || !entry || entry.enabled === false)
                return
            root.closeAll(true)
            if (entry.action) {
                // A separate closure per acceptance. Qt.callLater would
                // otherwise coalesce two invocations of the same function.
                Qt.callLater(() => {
                    if (entry.enabled !== false)
                        entry.action()
                })
            }
        })
        panel.hovered.connect((index, rowY) => root.onHovered(panel, index, rowY))
        panel.submenuRequested.connect((index, rowY, keyboard) => root.openSubmenu(panel, index, rowY, keyboard))
        panel.contextRequested.connect((index, px, py) => {
            const entry = panel.visibleEntries[index]
            if (!entry || !panel.selectable(entry) || MenuFilter.visible(entry.context, root.hiddenEntries).length === 0) {
                return
            }
            root.openLevel(panel.level + 1, entry.context, {
                anchorX: px, anchorY: py, keyboardMode: panel.keyboardMode,
                parentIndex: index, parentCommand: MenuFilter.identity(entry), contextLevel: true
            }, false)
        })
        panel.backRequested.connect(() => {
            if (panel.level > 0) {
                root.closeFrom(panel.level)
                root.panels[panel.level - 1].forceActiveFocus()
            } else {
                root.closeAll(true)
            }
        })
        panel.closeAllRequested.connect(() => root.closeAll(true))
        panel.layoutChanged.connect(() => root.rowsChanged(panel))
        panel.pinToggled.connect(() => {
            if (root.options.rebuild && root.panels.length > 0) {
                root.closeFrom(1)
                root.panels[0].entries = root.options.rebuild()
            }
        })
        if (selectFirst) {
            const requested = level === 0 && options.initialCommand
                ? MenuFilter.uniqueIndex(panel.visibleEntries, options.initialCommand) : -1
            if (requested >= 0 && panel.selectable(panel.visibleEntries[requested]))
                panel.currentIndex = requested
            else
                panel.move(1)
        }
        panels.push(panel)
        panel.areaChanged.connect(updateAreas)
        updateAreas()
        panel.forceActiveFocus()
        return panel
    }

    // A panel's rows changed while open (an entry hidden or shown again, a
    // file unpinned): a submenu or a pending hover may point at a row that
    // moved, and the menu may have nothing left to show.
    function rowsChanged(panel) {
        if (panels[panel.level] !== panel) {
            return // closed already, not deleted yet
        }
        if (panel.visibleEntries.length === 0) {
            if (panel.level === 0) {
                closeAll(true)
            } else {
                closeFrom(panel.level)
                if (inputScope.current) panels[panel.level - 1].forceActiveFocus()
            }
            return
        }
        if (pending && pending.panel.level >= panel.level) {
            hoverTimer.stop()
            pending = null
        }
        const child = panels[panel.level + 1]
        if (child) {
            const index = MenuFilter.uniqueIndex(panel.visibleEntries, child.parentCommand)
            const parentEntry = panel.visibleEntries[index]
            const entries = child.contextLevel ? parentEntry?.context : parentEntry?.children
            if (entries && panel.selectable(parentEntry)) {
                panel.currentIndex = index
                panel.expandedIndex = index
                child.parentIndex = index
                child.entries = entries
            } else {
                closeFrom(panel.level + 1)
                if (inputScope.current) panel.forceActiveFocus()
            }
        }
    }

    function updateAreas() {
        areas = panels.map(p => p.area)
    }

    function openSubmenu(parentPanel, index, rowY, keyboard) {
        pending = null
        const child = panels[parentPanel.level + 1]
        if (child && child.parentIndex === index) {
            return // already open
        }
        const entry = parentPanel.visibleEntries[index]
        if (panels[parentPanel.level] !== parentPanel || !parentPanel.selectable(entry) || !entry.children)
            return
        const panel = openLevel(parentPanel.level + 1, entry.children, {
            parentIndex: index, keyboardMode: parentPanel.keyboardMode,
            anchorX: Qt.binding(() => parentPanel.x + parentPanel.width - 4),
            altX: Qt.binding(() => parentPanel.x + 4),
            anchorY: parentPanel.y + rowY - 4
        }, keyboard)
        panel.anchorY = Qt.binding(() => parentPanel.y + parentPanel.visibleRowY(panel.parentIndex) - 4)
        panel.parentCommand = MenuFilter.identity(parentPanel.visibleEntries[index])
        parentPanel.expandedIndex = index
        parentPanel.currentIndex = index
    }

    // Submenus open (and close) after a short mouse pause, so crossing other
    // entries diagonally to reach them doesn't close them.
    function onHovered(panel, index, rowY) {
        const entry = panel.visibleEntries[index]
        if (!entry || panels[panel.level] !== panel)
            return
        const child = panels[panel.level + 1]
        if (child && child.parentIndex === index) {
            pending = null
            return
        }
        if (entry.children && entry.enabled !== false) {
            pending = { panel: panel, index: index, rowY: rowY }
        } else if (child) {
            pending = { panel: panel, index: -1 }
        } else {
            pending = null
        }
        // Entering a submenu cancels what the parent had pending.
        if (panel.level > 0) {
            panels[panel.level - 1].currentIndex = panel.parentIndex
        }
        if (pending) {
            hoverTimer.restart()
        }
    }

    Timer {
        id: hoverTimer
        interval: 400
        onTriggered: {
            const p = root.pending
            root.pending = null
            if (!p || root.panels.indexOf(p.panel) < 0) {
                return
            }
            if (p.index >= 0) {
                root.openSubmenu(p.panel, p.index, p.rowY, false)
            } else {
                root.closeFrom(p.panel.level + 1)
                p.panel.forceActiveFocus()
            }
        }
    }

    function closeFrom(level) {
        while (panels.length > level) {
            const removed = panels.pop()
            removed.visible = false
            removed.destroy()
        }
        if (level && panels.length === level)
            panels[level - 1].expandedIndex = -1
        updateAreas()
    }

    function closeAll(notify, reopening) {
        const wasOpen = visible
        hoverTimer.stop()
        pending = null
        closeFrom(0)
        if (reopening) {
            return // another menu takes this one's place at once
        }
        const completed = options
        options = {}
        visible = false
        inputScope.leave()
        closed()
        if (wasOpen && notify && completed.onClosed) {
            completed.onClosed()
        }
    }

    // A click outside the menus closes them; the wheel doesn't reach what is
    // below.
    MouseArea {
        anchors.fill: parent
        acceptedButtons: Qt.AllButtons
        onPressed: root.closeAll(true)
        onWheel: {}
    }
}
