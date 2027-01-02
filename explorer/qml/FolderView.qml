// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// Details and Icons select whole rows or grid cells in a shared viewport.
Item {
    id: files
    property var tab
    property bool chooser: false
    readonly property var hostWindow: Window.window
    property var operations: null
    property var model: tab.model
    property Item renameTarget
    required property var viewport
    required property TouchScroll scroll
    required property ScrollBar bar
    required property int itemHeight
    property int itemWidth: 0 // Details selects whole rows
    property int itemsPerRow: 1

    function ensureVisible(row) {
        if (row < 0) return
        position.pending = false
        viewport.positionViewAtIndex(row, itemWidth ? GridView.Contain : ListView.Contain)
    }

    ViewPosition { id: position; fileView: files }

    SelectionBand {
        scroll: files.scroll
        viewport: files.viewport
        folder: files.model
        tab: files.tab
        scroller: files.bar
        scrollStep: files.itemWidth ? 24 : 18
        acceptedButtons: files.chooser ? Qt.LeftButton : Qt.LeftButton | Qt.RightButton
        rowsIn: (left, top, right, bottom) => {
            const first = Math.max(0, Math.floor(top / files.itemHeight))
            const last = Math.floor(bottom / files.itemHeight)
            const columns = files.itemsPerRow
            const cellWidth = files.itemWidth
            const c0 = cellWidth ? Math.max(0, Math.floor((left - viewport.leftMargin) / cellWidth)) : 0
            const c1 = cellWidth ? Math.min(columns - 1, Math.floor((right - viewport.leftMargin) / cellWidth)) : 0
            const rows = []
            const count = files.model.count
            for (let r = first; r <= last && r * columns < count; ++r) {
                for (let c = c0; c <= c1 && r * columns + c < count; ++c)
                    rows.push(r * columns + c)
            }
            return rows
        }
    }

    // Ctrl + wheel, over the header too.
    WheelHandler {
        target: null
        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad
        acceptedModifiers: Qt.ControlModifier
        onWheel: event => files.tab.zoom(event.angleDelta.y > 0 ? 1 : -1)
    }

    // Files dropped in the folder's space.
    DropArea {
        enabled: !files.chooser && !!files.operations
        anchors.fill: files.viewport
        z: -2
        onEntered: drag => { if (!drag.hasUrls || !files.tab.writable) drag.accepted = false }
        onDropped: drop => {
            const act = files.operations.dropActionFromModifiers()
            files.tab.dropHere(drop.urls.map(u => u.toString()), act)
            drop.accept(act === 1 ? Qt.CopyAction : Qt.MoveAction)
        }
    }
}
