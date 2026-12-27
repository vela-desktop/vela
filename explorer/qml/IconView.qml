// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound

import QtQuick
import Vela.Controls

// Icon views: large icons (with thumbnails), medium and small (icon and name
// on one line), sharing selection, dragging and inline renaming with Details.
Item {
    id: view
    property var tab
    property bool chooser: false
    property var operations: null
    readonly property var hostWindow: Window.window
    property var model: tab.model
    property string mode: "large" // large, medium, small

    readonly property int iconSize: mode === "large" ? 96 : mode === "medium" ? 48 : 16
    readonly property int cellWidth: mode === "large" ? 128 : mode === "medium" ? 100 : 260
    readonly property int cellHeight: mode === "large" ? 150 : mode === "medium" ? 104 : 30
    readonly property int columns: Math.max(1, Math.floor((grid.width - grid.leftMargin) / cellWidth))

    function step(key) {
        const c = model.currentIndex
        const n = model.count
        const rows = Math.max(1, Math.floor(grid.height / cellHeight) - 1)
        if (key === Qt.Key_Left) return Math.max(0, c - 1)
        if (key === Qt.Key_Right) return Math.min(n - 1, c + 1)
        if (key === Qt.Key_Up) return c - columns >= 0 ? c - columns : c
        if (key === Qt.Key_Down) return Math.min(n - 1, c + columns)
        if (key === Qt.Key_PageUp) return Math.max(0, c - columns * rows)
        if (key === Qt.Key_PageDown) return Math.min(n - 1, c + columns * rows)
        return c
    }
    property Item renameTarget
    readonly property alias viewport: grid
    function renameRect() {
        const item = renameTarget
        if (!item) return Qt.rect(0, 0, 0, 0)
        const compact = mode === "small"
        return Qt.rect(item.x - grid.contentX + (compact ? 30 : 4),
                       item.y - grid.contentY + (compact ? 2 : iconSize + 10),
                       item.width - (compact ? 34 : 8), 0)
    }
    function ensureVisible(row) {
        if (row < 0) return
        position.pending = false
        grid.positionViewAtIndex(row, GridView.Contain)
    }

    GridView {
        id: grid
        anchors.fill: parent
        anchors.topMargin: 8
        leftMargin: 12
        rightMargin: 8
        bottomMargin: 24
        model: view.model
        cellWidth: view.cellWidth
        cellHeight: view.cellHeight
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        interactive: false // TouchScroll handles fingers, mouse drags select
        WheelScroll {
            area: view
            zooms: true
        }
        reuseItems: true
        cacheBuffer: 400
        currentIndex: view.model.currentIndex
        highlightFollowsCurrentItem: false

        ViewPosition { id: position; fileView: view }

        SelectionBand {
            scroll: touchScroll
            viewport: grid
            folder: view.model
            tab: view.tab
            scroller: scrollBar
            scrollStep: 24
            acceptedButtons: view.chooser ? Qt.LeftButton : Qt.LeftButton | Qt.RightButton
            rowsIn: (left, top, right, bottom) => {
                const r0 = Math.max(0, Math.floor(top / view.cellHeight))
                const r1 = Math.floor(bottom / view.cellHeight)
                const c0 = Math.max(0, Math.floor((left - grid.leftMargin) / view.cellWidth))
                const c1 = Math.min(view.columns - 1, Math.floor((right - grid.leftMargin) / view.cellWidth))
                const rows = []
                for (let r = r0; r <= r1; ++r) {
                    for (let c = c0; c <= c1; ++c) {
                        const i = r * view.columns + c
                        if (i < view.model.count) rows.push(i)
                    }
                }
                return rows
            }
        }

        delegate: Item {
            id: cell
            required property int index
            required property string name
            required property string path
            required property string url
            required property bool isDir
            required property bool selected
            required property bool isCut
            required property bool isLink
            required property string iconName
            required property bool hasThumbnail
            required property var modified
            required property string modifiedText
            required property string type
            required property string sizeText
            required property string location
            width: view.cellWidth
            height: view.cellHeight
            Accessible.role: Accessible.ListItem
            Accessible.name: cell.name
            property bool pooled: false
            Accessible.ignored: pooled
            Accessible.description: [type, sizeText, modifiedText, view.model.search ? location : ""].filter(Boolean).join(", ")
            Accessible.selectable: true
            Accessible.selected: selected
            Accessible.focusable: true
            Accessible.focused: !pooled && !!view.tab.viewFocused && view.model.currentIndex === index
            Accessible.onPressAction: {
                if (!pooled && enabled && visible && index >= 0 && view.model.pathAt(index) === path
                        && !view.hostWindow?.inputBlocked) view.tab.activate(index)
            }
            readonly property bool editing: !view.chooser && view.tab.renamingPath === cell.path
            onEditingChanged: {
                if (editing) view.renameTarget = cell
                else if (view.renameTarget === cell) view.renameTarget = null
            }
            readonly property bool small: view.mode === "small"
            // Some GridViews (including Qt 6.7 and 6.8) reassign an index
            // on a jump beyond the cache without emitting pooled or reused.
            // Suppress the old cell's fade until the new roles have arrived.
            GridView.onPooled: { pooled = true; fill.animated = false }
            GridView.onReused: { pooled = false; fill.animated = true }
            function resumeFade() { if (!pooled) fill.animated = true }
            onIndexChanged: {
                if (fill?.animated) {
                    fill.animated = false
                    Qt.callLater(resumeFade)
                }
            }

            Fill {
                id: fill
                animated: false
                Component.onCompleted: animated = true
                objectName: "cellFill"
                anchors { fill: parent; margins: 2 }
                radius: Theme.radius
                color: cellDrop.containsDrag ? Theme.selectionHover
                    : cell.selected ? (cellMouse.containsMouse ? Theme.selectionHover : Theme.selection)
                    : cellMouse.containsMouse ? Theme.hoverLayer : Theme.restLayer
                border.width: view.model.currentIndex === cell.index && view.tab.viewFocused ? 1 : 0
                border.color: Theme.focusRing
            }

            FileIcon {
                id: icon
                x: cell.small ? 10 : (parent.width - width) / 2
                y: cell.small ? (parent.height - height) / 2 : 8
                size: view.iconSize
                path: cell.path
                iconName: cell.iconName
                thumbnail: cell.hasThumbnail
                modified: cell.modified
                cut: cell.isCut
                link: cell.isLink
            }
            RoleText {
                role: cell.small ? RoleText.Body : RoleText.Detail
                visible: !cell.editing
                x: cell.small ? 34 : 6
                y: cell.small ? (parent.height - height) / 2 : icon.y + icon.height + 6
                width: cell.small ? parent.width - 40 : parent.width - 12
                text: cell.name
                color: Theme.text
                opacity: cell.isCut ? 0.6 : 1
                horizontalAlignment: cell.small ? Text.AlignLeft : Text.AlignHCenter
                wrapMode: cell.small ? Text.NoWrap : Text.Wrap
                maximumLineCount: cell.small ? 1 : 2
                elide: cell.small ? Text.ElideRight : Text.ElideMiddle
            }
            FileItemArea {
                id: cellMouse
                anchors { fill: parent; margins: 2 }
                tab: view.tab
                entry: cell
                scroll: touchScroll
                chooser: view.chooser
                dragIconSize: 48
            }
            DropArea {
                id: cellDrop
                anchors.fill: parent
                enabled: !view.chooser && !!view.operations && cell.isDir
                onEntered: drag => {
                    if (!drag.hasUrls || drag.urls.map(u => u.toString()).indexOf(cell.url) >= 0) drag.accepted = false
                }
                onDropped: drop => {
                    const urls = drop.urls.map(u => u.toString())
                    if (urls.indexOf(cell.url) >= 0) return
                    const act = view.operations.dropActionFromModifiers()
                    view.operations.drop(urls, cell.path, act)
                    drop.accept(act === 1 ? Qt.CopyAction : Qt.MoveAction)
                }
            }
        }
    }

    FolderStatus {
        folder: view.model
        tab: view.tab
        anchors { left: grid.left; right: grid.right; top: grid.top; margins: Theme.pageInset }
    }

    TouchScroll {
        id: touchScroll
        viewport: grid
        enabled: view.chooser || !view.tab.quickPeekVisible
        bars: [scrollBar]
    }
    ScrollBar {
        id: scrollBar
        flickable: grid
        anchors { right: grid.right; top: grid.top; bottom: grid.bottom; margins: 2 }
    }
    // Ctrl + wheel.
    WheelHandler {
        target: null
        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
        acceptedModifiers: Qt.ControlModifier
        onWheel: event => view.tab.zoom(event.angleDelta.y > 0 ? 1 : -1)
    }

    DropArea {
        enabled: !view.chooser && !!view.operations
        anchors.fill: grid
        z: -2
        onEntered: drag => { if (!drag.hasUrls || !view.tab.writable) drag.accepted = false }
        onDropped: drop => {
            const act = view.operations.dropActionFromModifiers()
            view.tab.dropHere(drop.urls.map(u => u.toString()), act)
            drop.accept(act === 1 ? Qt.CopyAction : Qt.MoveAction)
        }
    }
}
