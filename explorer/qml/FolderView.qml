// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// Details and Icons share a viewport for input. Its background takes
// mouse presses behind the delegates. The band itself follows the files
// in the scrolling content, above that background.
Item {
    id: folder
    property var tab
    property var model: tab.model
    required property var viewport
    required property TouchScroll scroll
    required property ScrollBar bar
    required property int itemHeight
    property int itemWidth: 0 // Details selects whole rows
    property int itemsPerRow: 1

    // Keep vertical scroll steady across bulk batch merges in the same folder/search.
    property real savedContentY: 0
    property string savedPath: ""
    property string savedSearch: ""
    Connections {
        target: folder.model
        function onModelAboutToBeReset() {
            folder.savedContentY = folder.viewport.contentY
            folder.savedPath = folder.model.path
            folder.savedSearch = folder.model.search
        }
        function onModelReset() {
            if (folder.model.path === folder.savedPath && folder.model.search === folder.savedSearch) {
                const target = folder.savedContentY
                Qt.callLater(() => {
                    if (!folder.model || folder.model.path !== folder.savedPath || folder.model.search !== folder.savedSearch) return
                    folder.viewport.forceLayout()
                    const rows = Math.ceil(folder.model.count / Math.max(1, folder.itemsPerRow))
                    const max = Math.max(0, rows * folder.itemHeight - folder.viewport.height + folder.viewport.bottomMargin)
                    folder.viewport.contentY = Math.max(0, Math.min(max, target))
                })
            }
        }
    }

    // With Ctrl: the previous selection plus the rubber band's.
    function base(rows, extra) {
        const all = rows.slice()
        for (const r of extra) if (all.indexOf(r) < 0 && r >= 0) all.push(r)
        return all
    }

    MouseArea {
        id: background
        parent: folder.viewport
        anchors.fill: parent
        z: -1
        acceptedButtons: Qt.LeftButton | Qt.RightButton
        property point start
        property bool banding: false
        property real lastX: 0
        property real lastY: 0
        property var base: []
        function updateBand(mx, my) {
            const y = my + folder.viewport.contentY
            band.x = Math.min(start.x, mx)
            band.y = Math.min(start.y, y) - folder.viewport.contentY
            band.width = Math.abs(mx - start.x)
            band.height = Math.abs(y - start.y)
            const first = Math.max(0, Math.floor(Math.min(start.y, y) / folder.itemHeight))
            const last = Math.floor(Math.max(start.y, y) / folder.itemHeight)
            const columns = folder.itemsPerRow
            const cellWidth = folder.itemWidth
            const left = Math.min(start.x, mx) - folder.viewport.leftMargin
            const right = Math.max(start.x, mx) - folder.viewport.leftMargin
            const c0 = cellWidth ? Math.max(0, Math.floor(left / cellWidth)) : 0
            const c1 = cellWidth ? Math.min(columns - 1, Math.floor(right / cellWidth)) : 0
            const rows = []
            const count = folder.model.count
            for (let r = first; r <= last && r * columns < count; ++r) {
                for (let c = c0; c <= c1 && r * columns + c < count; ++c)
                    rows.push(r * columns + c)
            }
            folder.model.selectRows(folder.base(rows, base), false)
        }
        Timer {
            interval: 30
            repeat: true
            running: background.banding
            onTriggered: {
                const edge = 28
                const step = folder.itemWidth ? 24 : 18
                const before = folder.viewport.contentY
                if (background.lastY < edge) {
                    folder.bar.scrollBy(-step)
                } else if (background.lastY > folder.viewport.height - edge) {
                    folder.bar.scrollBy(step)
                }
                if (folder.viewport.contentY !== before)
                    background.updateBand(background.lastX, background.lastY)
            }
        }
        onPressed: mouse => {
            if (folder.scroll.touch.touching)
                return
            folder.tab.focusView()
            start = Qt.point(mouse.x, mouse.y + folder.viewport.contentY)
            lastX = mouse.x
            lastY = mouse.y
            banding = false
            base = (mouse.modifiers & Qt.ControlModifier) ? folder.model.selectedRows() : []
            if (mouse.button === Qt.LeftButton && !(mouse.modifiers & (Qt.ControlModifier | Qt.ShiftModifier))) {
                folder.model.clearSelection()
            }
        }
        onPositionChanged: mouse => {
            if (folder.scroll.touch.touching || !(mouse.buttons & Qt.LeftButton)) return
            lastX = mouse.x
            lastY = mouse.y
            const y = mouse.y + folder.viewport.contentY
            if (!banding && Math.abs(y - start.y) + Math.abs(mouse.x - start.x) < 6) return
            banding = true
            updateBand(mouse.x, mouse.y)
        }
        onReleased: { banding = false; band.width = 0 }
        onCanceled: { banding = false; band.width = 0 }
        onClicked: mouse => {
            folder.scroll.touch.previousTap = null
            if (folder.scroll.touch.touching) {
                if (folder.scroll.stopping || folder.scroll.touch.moved)
                    return
                folder.tab.focusView()
                if (!folder.scroll.touch.held())
                    folder.model.clearSelection()
            }
            if (mouse.button === Qt.RightButton || folder.scroll.touch.held()) {
                const p = mapToItem(null, mouse.x, mouse.y)
                folder.tab.backgroundMenu(p.x, p.y)
            }
        }
    }

    Rectangle {
        id: band
        parent: folder.viewport.contentItem
        width: 0
        visible: width > 0
        color: Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.18)
        border.width: 1
        border.color: Theme.accent
    }

    // Ctrl + wheel, over the header too.
    WheelHandler {
        target: null
        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
        acceptedModifiers: Qt.ControlModifier
        onWheel: event => folder.tab.zoom(event.angleDelta.y > 0 ? 1 : -1)
    }

    // Files dropped in the folder's space.
    FileDrop {
        anchors.fill: folder.viewport
        z: -2
        destination: folder.tab.location
        writable: folder.tab.writable
    }
}
