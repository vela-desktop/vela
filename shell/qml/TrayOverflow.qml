// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound

import QtQuick
import Vela.Controls

Window {
    id: root
    visible: false
    color: "transparent"
    // The panel with room for its shadow, 12 from the taskbar on whichever
    // edge it is (docs/taskbar.md §11.3).
    readonly property QtObject bar: Styles.taskbar
    width: bar.pad("left", 0, 12, shadow.reach) + panel.width + bar.pad("right", 0, 12, shadow.reach)
    height: bar.pad("top", 0, 12, shadow.reach) + panel.height + bar.pad("bottom", 0, 12, shadow.reach)

    readonly property var info: Menus.trayOverflow
    readonly property var entries: info && info.bar ? info.bar.hiddenTrayIcons : []
    readonly property var drawerModel: Tray.createProjection(root)
    // Closing the drawer can remove the grabbed delegate before it reports
    // cancellation. Keep its original bar until the drag ends.
    property var dragOwner: null
    function cancelDrag() {
        if (dragOwner) dragOwner.trayDragCanceled()
        dragOwner = null
    }
    // A row can move when another item goes away or asks for attention.
    // The tray assigns a unique item number for the life of each icon.
    property int selectedItem: -1
    readonly property int selected: entries.findIndex(entry => entry.item === selectedItem)
    property int left: 0 // its start along the bar, on the output
    // The rows that fit on the screen beside the taskbar; the others scroll.
    readonly property int gridRoom: Math.max(36, Screen.height - (bar.vertical ? 0 : bar.thickness) - shadow.reach - 24)
    function revealSelection() {
        if (selected < 0 || !visible) return
        const top = Math.floor(selected / grid.columns) * 36
        if (top < viewport.contentY) viewport.contentY = top
        else if (top + 36 > viewport.contentY + viewport.height) viewport.contentY = top + 36 - viewport.height
    }
    onSelectedChanged: Qt.callLater(root.revealSelection)

    function closeEmpty() {
        if (info && entries.length === 0) Menus.trayOverflow = null
    }
    onEntriesChanged: {
        if (drawerModel) drawerModel.setEntries(entries.map(item => Tray.entryAt(item.row)))
        // Empty, it closes: later, not while `entries` itself is changing.
        if (entries.length === 0 && info) Qt.callLater(root.closeEmpty)
    }
    onInfoChanged: {
        if (dragOwner && dragOwner !== info?.bar) cancelDrag()
        if (!info) {
            motion.close()
            return
        }
        selectedItem = entries[0]?.item ?? -1
        Shell.placeOnScreen(root, info.screen)
        Qt.callLater(root.place)
    }
    // This window's top-left on the output, against the bar.
    function origin() {
        const thick = info && info.bar ? (bar.vertical ? info.bar.width : info.bar.height) : bar.thickness
        return bar.position === "top" ? Qt.point(left, thick)
            : bar.position === "left" ? Qt.point(thick, left)
            : bar.position === "right" ? Qt.point(Screen.width - thick - width, left)
            : Qt.point(left, Screen.height - thick - height)
    }
    // From this window's coordinates to the taskbar's.
    function toBar(p) {
        const o = origin()
        const b = info.bar.barOrigin()
        return Qt.point(p.x + o.x - b.x, p.y + o.y - b.y)
    }
    // An icon's middle along the bar, on the output: its menu opens there.
    function centerOnScreen(item) {
        const o = origin()
        const p = item.mapToItem(null, item.width / 2, item.height / 2)
        return bar.vertical ? o.y + p.y : o.x + p.x
    }
    function place() {
        if (!info) return
        if (entries.length === 0) {
            closeEmpty()
            return
        }
        if (selected < 0) selectedItem = entries[0].item
        left = Menus.placeBesideBar(root, info.center, root.screen)
        visible = true
        panel.forceActiveFocus()
        revealSelection()
        motion.open()
    }
    // More icons hidden while it is open: it grows along a vertical bar, and
    // moves up to stay on the screen.
    onHeightChanged: if (visible && info && bar.vertical) left = Menus.placeBesideBar(root, info.center, root.screen)
    onActiveChanged: if (!active && info && !Menus.isOpen) Menus.trayOverflow = null

    ShadowRoom {
        panels: [panel]
        onOutside: Menus.trayOverflow = null
    }
    PanelMotion {
        id: motion
        x: root.bar.pad("left", 0, 12, shadow.reach)
        y: root.bar.pad("top", 0, 12, shadow.reach)
        width: 172
        height: viewport.height + 12
        offset: root.bar.towards(8)
        duration: Theme.normal
        instantExit: true
        onClosed: root.visible = false
        onVisibleAreaChanged: Effects.setBlur(root, [visibleArea], Theme.expressive ? Theme.radiusOverlay : 0)

        Shadow { id: shadow; target: panel }
        Rectangle {
            id: panel
            anchors.fill: parent
            radius: Theme.radiusOverlay
            color: Theme.panel(root, Theme.surface)
            border.width: 1
            border.color: Theme.stroke

            Keys.onPressed: event => {
                let next = root.selected
                if (event.key === Qt.Key_Escape) {
                    Menus.trayOverflow = null
                } else if (event.key === Qt.Key_Enter || event.key === Qt.Key_Return) {
                    const icon = next >= 0 ? icons.itemAt(next) as TrayIcon : null
                    if (icon && !event.isAutoRepeat && icon.entry.item === root.selectedItem)
                        icon.invoked(Qt.LeftButton)
                } else {
                    if (event.key === Qt.Key_Home) next = 0
                    else if (event.key === Qt.Key_End) next = root.entries.length - 1
                    else if (event.key === Qt.Key_Left) next -= 1
                    else if (event.key === Qt.Key_Right) next += 1
                    else if (event.key === Qt.Key_Up) next -= grid.columns
                    else if (event.key === Qt.Key_Down) next += grid.columns
                    else return
                    const index = Math.max(0, Math.min(next, root.entries.length - 1))
                    root.selectedItem = root.entries[index]?.item ?? -1
                }
                event.accepted = true
            }

            Flickable {
                id: viewport
                x: 6
                y: 6
                width: grid.width
                height: Math.min(grid.height, root.gridRoom)
                contentHeight: grid.height
                interactive: contentHeight > height
                boundsBehavior: Flickable.StopAtBounds
                WheelScroll {}
                clip: true

                Grid {
                    id: grid
                    columns: 4
                    Repeater {
                        id: icons
                        model: root.drawerModel
                        delegate: TrayIcon {
                            id: icon
                            inFlickable: viewport.interactive
                            required property int index
                            objectName: "trayOverflowIcon-" + index
                            centerOnScreen: () => root.centerOnScreen(icon)
                            // Past the drawer: at the bar it would cover the
                            // icons nearest to it.
                            tooltipBeyond: 12 + (root.bar.vertical ? panel.width : panel.height)
                            width: 40
                            height: 36
                            highlighted: root.active && index === root.selected
                            // Out onto the taskbar (docs/taskbar.md §8.2).
                            draggable: entry.key !== ""
                            onDragMoved: p => {
                                if (!root.info?.bar) return
                                const q = root.toBar(p)
                                root.dragOwner = root.info.bar
                                root.dragOwner.trayDragMoved(entry.key, q.x, q.y, true)
                            }
                            onDropped: p => {
                                if (!root.dragOwner || root.dragOwner !== root.info?.bar) return
                                const q = root.toBar(p)
                                root.dragOwner = null
                                root.info.bar.trayDropped(entry.key, q.x, q.y, true)
                            }
                            onDragCanceled: root.cancelDrag()
                            onInvoked: button => {
                                if (!root.info?.bar || root.entries[index]?.item !== entry.item) return
                                root.selectedItem = entry.item
                                const anchor = root.centerOnScreen(icon)
                                if (button === Qt.RightButton) {
                                    Tray.requestMenu(entry.row, anchor, true)
                                } else {
                                    if (button === Qt.MiddleButton) Tray.secondaryActivate(entry.row)
                                    else Tray.activate(entry.row, anchor)
                                    Menus.trayOverflow = null
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
