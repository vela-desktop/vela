// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound

import QtQuick
import Vela.Controls

// The selection rectangle uses coordinates and row numbers from the press.
// A model change retires that gesture, including edge scrolling. A later
// pointer move must not copy the old Ctrl selection onto different files.
MouseArea {
    id: area
    required property TouchScroll scroll
    required property Flickable viewport
    required property var folder
    required property var tab
    required property var scroller
    required property int scrollStep
    required property var rowsIn
    parent: viewport
    anchors.fill: parent
    z: -1
    property point start
    property point last
    property bool tracking: false
    property bool banding: false
    property var base: []

    function stopBand() {
        tracking = false
        banding = false
        base = []
    }
    function updateBand() {
        if (!tracking) return
        const y = last.y + viewport.contentY
        const left = Math.min(start.x, last.x)
        const top = Math.min(start.y, y)
        const right = Math.max(start.x, last.x)
        const bottom = Math.max(start.y, y)
        outline.x = left
        outline.y = top - viewport.contentY
        outline.width = right - left
        outline.height = bottom - top
        // Inserting before a scrolled ListView or GridView can move its
        // origin. The outline uses content coordinates, rows start at zero.
        const origin = viewport.originY
        const rows = rowsIn(left, top - origin, right, bottom - origin)
        // The model takes the union in a set. No scan per added row.
        for (const row of base) rows.push(row)
        folder.selectRows(rows, false)
    }

    Connections {
        target: area.tracking ? area.folder : null
        function onModelAboutToBeReset() { area.stopBand() }
        function onRowsAboutToBeInserted() { area.stopBand() }
        function onRowsAboutToBeRemoved() { area.stopBand() }
        function onRowsAboutToBeMoved() { area.stopBand() }
        function onLayoutAboutToBeChanged() { area.stopBand() }
    }
    Timer {
        interval: 30
        repeat: true
        running: area.banding
        onTriggered: {
            const edge = 28
            const before = area.viewport.contentY
            if (area.last.y < edge)
                area.scroller.scrollBy(-area.scrollStep)
            else if (area.last.y > area.viewport.height - edge)
                area.scroller.scrollBy(area.scrollStep)
            if (area.viewport.contentY !== before) area.updateBand()
        }
    }
    onPressed: mouse => {
        stopBand()
        // The finger can still scroll or hold. Only a completed tap clears.
        if (scroll.touch.touching) return
        tab.focusView()
        if (mouse.button !== Qt.LeftButton) return
        start = Qt.point(mouse.x, mouse.y + viewport.contentY)
        last = Qt.point(mouse.x, mouse.y)
        tracking = true
        if (mouse.modifiers & Qt.ControlModifier)
            base = folder.selectedRows()
        else if (!(mouse.modifiers & Qt.ShiftModifier))
            folder.clearSelection()
    }
    onPositionChanged: mouse => {
        if (!tracking || !(mouse.buttons & Qt.LeftButton)) return
        last = Qt.point(mouse.x, mouse.y)
        if (!banding && Math.abs(mouse.y + viewport.contentY - start.y) + Math.abs(mouse.x - start.x) < 6) return
        banding = true
        updateBand()
    }
    onReleased: stopBand()
    onCanceled: stopBand()
    onClicked: mouse => {
        scroll.touch.previousTap = null
        if (scroll.touch.touching) {
            if (scroll.stopping || scroll.touch.moved) return
            tab.focusView()
            if (!scroll.touch.held()) folder.clearSelection()
        }
        if ((acceptedButtons & Qt.RightButton) && (mouse.button === Qt.RightButton || scroll.touch.held())) {
            const p = mapToItem(null, mouse.x, mouse.y)
            tab.backgroundMenu(p.x, p.y)
        }
    }

    Rectangle {
        id: outline
        parent: area.viewport
        z: 2
        visible: area.banding && width > 0
        color: Qt.rgba(Theme.accent.r, Theme.accent.g, Theme.accent.b, 0.18)
        border.width: 1
        border.color: Theme.accent
    }
}
