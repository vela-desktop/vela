// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound

import QtQuick
import Vela.Controls

// Icon views: large icons (with thumbnails), medium and small (icon and name
// on one line), sharing selection, dragging and inline renaming with Details.
FolderView {
    id: icons
    viewport: grid
    scroll: touchScroll
    bar: scrollBar
    itemHeight: cellHeight
    itemWidth: cellWidth
    itemsPerRow: columns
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
    function ensureVisible(row) { grid.positionViewAtIndex(row, GridView.Contain) }

    GridView {
        id: grid
        anchors.fill: parent
        anchors.topMargin: 8
        leftMargin: 12
        rightMargin: 8
        bottomMargin: 24
        model: icons.model
        cellWidth: icons.cellWidth
        cellHeight: icons.cellHeight
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        interactive: false // TouchScroll handles fingers, mouse drags select
        WheelScroll {
            area: icons
            zooms: true
        }
        reuseItems: true
        cacheBuffer: 400
        currentIndex: icons.model.currentIndex
        highlightFollowsCurrentItem: false

        delegate: FileDelegate {
            id: cell
            folder: icons
            width: icons.cellWidth
            readonly property bool small: icons.mode === "small"
            // A recycled cell takes its new file's state at once.
            GridView.onPooled: animated = false
            GridView.onReused: animated = true

            icon.x: small ? 10 : (width - icon.width) / 2
            icon.y: small ? (height - icon.height) / 2 : 8
            icon.size: icons.iconSize
            centered: !small
            editor.x: small ? 30 : 4
            editor.y: small ? 2 : icon.y + icon.height + 2
            editor.width: small ? width - 34 : width - 8
            editor.z: 2
            Text {
                visible: icons.tab.renamingPath !== cell.path
                x: cell.small ? 34 : 6
                y: cell.small ? (parent.height - height) / 2 : cell.icon.y + cell.icon.height + 6
                width: cell.small ? parent.width - 40 : parent.width - 12
                text: cell.name
                color: Theme.text
                opacity: cell.isCut ? 0.6 : 1
                font.pixelSize: cell.small ? Theme.fontBody : Theme.fontCaption + 1
                horizontalAlignment: cell.small ? Text.AlignLeft : Text.AlignHCenter
                wrapMode: cell.small ? Text.NoWrap : Text.Wrap
                maximumLineCount: cell.small ? 1 : 2
                elide: cell.small ? Text.ElideRight : Text.ElideMiddle
            }
        }

        BodyText {
            visible: icons.model.count === 0 && !icons.model.loading
            anchors.horizontalCenter: parent.horizontalCenter
            y: 24
            text: icons.model.search !== "" ? qsTr("No items match your search.") : icons.model.exists ? qsTr("This folder is empty.") : qsTr("Can't find this folder.")
            color: Theme.textSecondary
        }
    }

    TouchScroll {
        id: touchScroll
        view: grid
        enabled: !icons.tab.quickPeekVisible
        bars: [scrollBar]
    }
    ScrollBar {
        id: scrollBar
        flickable: grid
        anchors { right: grid.right; top: grid.top; bottom: grid.bottom; margins: 2 }
    }
}
