// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound
import QtQuick
import Vela.Controls
import "menufilter.js" as MenuFilter

// A right-click menu and its submenus (docs/renderer.md §14), one MenuPanel
// per level, over the item it fills: a click outside closes them. The shell
// hosts it in a window of its own (ContextMenu.qml), Files inside its window
// (Main.qml). open(entries, x, y, options) takes what Menus.open() does, with
// x and y in this item.
Item {
    id: root
    visible: false

    // The panels' background (MenuPanel.fill).
    property color fill: Theme.popup
    property var panels: [] // from the menu to its submenus
    property var options: ({})
    // A submenu to open (or close) when the mouse rests.
    property var pending: null
    // Where the pointer lay on the menu bar when the keyboard opened the menu:
    // it counts once it moves.
    property var barRest: null
    readonly property bool isOpen: visible
    // Each panel's box, with its travel while it slides in: what a host blurs.
    property var areas: []

    // There is something to show: the host makes room before the panels.
    signal opening(var options)
    // Opened from a menu bar (options.bar): the pointer is on another of its
    // entries, or the arrows leave the menu for the entry beside it.
    signal barEntryRequested(int id)
    signal barStepRequested(int direction)
    // The menu is gone, before its onClosed. Not when another replaces it.
    signal closed()

    Component {
        id: panelComponent
        MenuPanel { fill: root.fill }
    }

    function open(entries, x, y, opts) {
        const request = opts || {}
        closeAll(false, true)
        // Every entry hidden in Settings: no menu, and nothing taking the
        // next click.
        if (MenuFilter.visible(entries, Style.hiddenMenuEntries).length === 0) {
            closeAll(false)
            if (request.onClosed) {
                request.onClosed()
            }
            return
        }
        options = request
        barRest = null
        opening(request)
        visible = true
        openLevel(0, entries, {
            anchorX: x, anchorY: y,
            above: !!request.above, centered: !!request.centered, before: !!request.before,
            flipY: request.flipY !== undefined ? request.flipY : NaN,
            minWidth: request.minWidth || 0,
            keyboardMode: !!request.keyboard
        }, !!request.keyboard)
    }

    function openLevel(level, entries, properties, selectFirst) {
        closeFrom(level)
        const panel = panelComponent.createObject(root,
            Object.assign({ entries: entries, level: level, inBar: !!options.bar }, properties))
        panel.barStepRequested.connect(direction => root.barStepRequested(direction))
        panel.activated.connect(entry => {
            root.closeAll(true)
            if (entry.action) {
                Qt.callLater(entry.action) // with the menu closed: the action may open windows
            }
        })
        panel.hovered.connect((index, rowY) => root.onHovered(panel, index, rowY))
        panel.submenuRequested.connect((index, rowY, keyboard) => root.openSubmenu(panel, index, rowY, keyboard))
        panel.contextRequested.connect((entry, px, py) => {
            if (MenuFilter.visible(entry.context, Style.hiddenMenuEntries).length === 0) {
                return
            }
            root.openLevel(panel.level + 1, entry.context, {
                anchorX: px, anchorY: py, keyboardMode: panel.keyboardMode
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
                panels[panel.level - 1].forceActiveFocus()
            }
            return
        }
        if (pending && pending.panel === panel) {
            pending = null
        }
        if (panels.length > panel.level + 1) {
            closeFrom(panel.level + 1)
            panel.forceActiveFocus()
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
        const panel = openLevel(parentPanel.level + 1, parentPanel.visibleEntries[index].children, {
            anchorX: parentPanel.x + parentPanel.width - 4,
            altX: parentPanel.x + 4,
            anchorY: parentPanel.y + rowY - 4,
            keyboardMode: parentPanel.keyboardMode
        }, keyboard)
        panel.parentIndex = index
        parentPanel.currentIndex = index
    }

    // Submenus open (and close) after a short mouse pause, so crossing other
    // entries diagonally to reach them doesn't close them.
    function onHovered(panel, index, rowY) {
        const entry = panel.visibleEntries[index]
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

    function barPointed(id, point) {
        if (options.keyboard && (!barRest || (barRest.x === point.x && barRest.y === point.y))) {
            barRest = point
            return
        }
        barEntryRequested(id)
    }

    function closeFrom(level) {
        while (panels.length > level) {
            panels.pop().destroy()
        }
        updateAreas()
    }

    function closeAll(notify, reopening) {
        const wasOpen = visible
        pending = null
        closeFrom(0)
        if (reopening) {
            return // another menu takes this one's place at once
        }
        visible = false
        closed()
        if (wasOpen && notify && options.onClosed) {
            options.onClosed()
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

    // The menu bar's entries, under the menus: like in a window, passing over one
    // opens its menu and pressing closes it.
    Repeater {
        model: root.visible && root.options.bar ? root.options.bar.entries : []
        MouseArea {
            required property var modelData
            objectName: "barEntry" + modelData.id
            x: modelData.x
            y: root.options.bar ? root.options.bar.y : 0
            width: modelData.width
            height: root.options.bar ? root.options.bar.height : 0
            hoverEnabled: true
            onEntered: root.barPointed(modelData.id, mapToItem(root, mouseX, mouseY))
            onPositionChanged: mouse => root.barPointed(modelData.id, mapToItem(root, mouse.x, mouse.y))
            onPressed: root.closeAll(true)
        }
    }
}
