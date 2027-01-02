// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound

import QtQuick
import Vela.Controls

// The Details view: Name, Date modified, Type, Size (and Location in search
// results); clicking a header sorts, dragging a column border resizes it, and
// columns wider than the viewport scroll horizontally.
FolderView {
    id: details
    viewport: list
    scroll: touchScroll
    bar: scrollBar
    itemHeight: rowHeight
    readonly property int rowHeight: 32
    readonly property bool searching: model.search !== ""

    // The columns: resizable widths (remembered when a window Settings host exists).
    // Fit the compact dialog without changing a Files window's saved
    // columns. Keep explicit resizes and the search location scrollable.
    property real nameWidth: chooser ? Math.max(172, Math.floor(width) - 32 - dateWidth - typeWidth - sizeWidth)
        : (tab && tab.win && tab.win.colNameWidth > 0) ? tab.win.colNameWidth : Math.max(220, width * 0.38)
    property real dateWidth: (tab && tab.win) ? tab.win.colDateWidth : 160
    property real typeWidth: chooser ? Math.max(112, Math.min(170, width - 494)) : (tab && tab.win) ? tab.win.colTypeWidth : 170
    property real sizeWidth: (tab && tab.win) ? tab.win.colSizeWidth : 100
    property real pathWidth: (tab && tab.win) ? tab.win.colPathWidth : 260
    // Which columns, without their widths: a new array here makes the
    // Repeaters below rebuild their delegates, and the header's would drop
    // the border being dragged at its first motion.
    readonly property var columns: {
        const c = [{ key: 0, title: qsTr("Name") }]
        if (searching) c.push({ key: -1, title: qsTr("Location") })
        if (tab.isTrash) c.push({ key: -1, title: qsTr("Original location") })
        c.push({ key: 1, title: qsTr("Date modified") })
        c.push({ key: 2, title: qsTr("Type") })
        c.push({ key: 3, title: qsTr("Size") })
        return c
    }
    function columnWidth(key) {
        return key === 0 ? nameWidth : key === 1 ? dateWidth : key === 2 ? typeWidth
            : key === 3 ? sizeWidth : pathWidth
    }
    readonly property real totalColumnsWidth: {
        let w = 32
        for (let i = 0; i < columns.length; ++i) w += columnWidth(columns[i].key)
        return w
    }
    readonly property real maxHorizontalOffset: Math.max(0, totalColumnsWidth - width)
    property real horizontalOffset: 0
    onMaxHorizontalOffsetChanged: if (horizontalOffset > maxHorizontalOffset) horizontalOffset = maxHorizontalOffset
    function scrollHorizontalBy(dx) {
        horizontalOffset = Math.max(0, Math.min(maxHorizontalOffset, horizontalOffset + dx))
    }
    function columnX(index) {
        let x = 16 - horizontalOffset
        for (let i = 0; i < index; ++i) x += columnWidth(columns[i].key)
        return x
    }
    function setColumnWidth(key, w) {
        w = Math.max(60, w)
        if (key === 0) { nameWidth = w; if (tab && tab.win) tab.win.colNameWidth = w }
        else if (key === 1) { dateWidth = w; if (tab && tab.win) tab.win.colDateWidth = w }
        else if (key === 2) { typeWidth = w; if (tab && tab.win) tab.win.colTypeWidth = w }
        else if (key === 3) { sizeWidth = w; if (tab && tab.win) tab.win.colSizeWidth = w }
        else { pathWidth = w; if (tab && tab.win) tab.win.colPathWidth = w }
    }

    // --- for the keyboard and rubber-band selection (TabPage) ---
    function step(key, page) {
        const c = model.currentIndex
        const visible = Math.max(1, Math.floor(list.height / rowHeight) - 1)
        if (key === Qt.Key_Up) return Math.max(0, c - 1)
        if (key === Qt.Key_Down) return Math.min(model.count - 1, c + 1)
        if (key === Qt.Key_PageUp) return Math.max(0, c - visible)
        if (key === Qt.Key_PageDown) return Math.min(model.count - 1, c + visible)
        return c
    }
    function renameRect() {
        const item = renameTarget
        if (!item) return Qt.rect(0, 0, 0, 0)
        return Qt.rect(columnX(0) + 26, item.y - list.contentY, nameWidth - 30, item.height)
    }

    // The header.
    Item {
        id: columnHeaders
        width: parent.width
        height: 32
        clip: true
        Repeater {
            model: details.columns
            delegate: Item {
                id: column
                objectName: "fileColumn:" + modelData.key
                required property var modelData
                required property int index
                x: details.columnX(index)
                width: details.columnWidth(modelData.key)
                height: columnHeaders.height
                activeFocusOnTab: modelData.key >= 0
                Accessible.role: modelData.key >= 0 ? Accessible.Button : Accessible.ColumnHeader
                Accessible.name: modelData.title
                Accessible.description: details.model.sortColumn !== modelData.key ? ""
                    : details.model.sortDescending ? qsTr("Sorted descending") : qsTr("Sorted ascending")
                Accessible.onPressAction: sort()
                function sort() {
                    if (modelData.key >= 0 && enabled && visible && !details.hostWindow?.inputBlocked)
                        details.model.sortBy(modelData.key, details.model.sortColumn === modelData.key && !details.model.sortDescending)
                }
                onActiveFocusChanged: {
                    if (!activeFocus) return
                    if (x < 4) details.scrollHorizontalBy(x - 4)
                    else if (x + width > details.width - 4) details.scrollHorizontalBy(x + width - details.width + 4)
                }
                Keys.onReturnPressed: event => { if (!event.isAutoRepeat) sort() }
                Keys.onEnterPressed: event => { if (!event.isAutoRepeat) sort() }
                Keys.onSpacePressed: event => { if (!event.isAutoRepeat) sort() }
                FocusRing { visible: column.activeFocus; anchors.margins: 1; z: 2 }
                // The border's handle reaches into the next column: above it.
                z: details.columns.length - index
                Fill {
                    anchors { fill: parent; topMargin: 2; bottomMargin: 2 }
                    radius: Theme.radius
                    color: headerMouse.containsMouse && column.modelData.key >= 0 ? Theme.hoverLayer : Theme.restLayer
                }
                RoleText {
                    role: RoleText.Caption
                    x: 8
                    width: parent.width - 28
                    anchors.verticalCenter: parent.verticalCenter
                    text: column.modelData.title
                    elide: Text.ElideRight
                }
                RoleText {
                    role: RoleText.Indicator
                    visible: details.model.sortColumn === column.modelData.key
                    anchors { right: parent.right; rightMargin: 10; verticalCenter: parent.verticalCenter }
                    text: details.model.sortDescending ? "⌄" : "⌃"
                    topPadding: details.model.sortDescending ? -4 : 4
                }
                MouseArea {
                    id: headerMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    enabled: column.modelData.key >= 0
                    onClicked: column.sort()
                }
                // The right border: drag to widen.
                Rectangle {
                    anchors { right: parent.right; top: parent.top; bottom: parent.bottom; topMargin: 8; bottomMargin: 8 }
                    width: 1
                    color: Theme.divider
                }
                MouseArea {
                    anchors { right: parent.right; rightMargin: -4; top: parent.top; bottom: parent.bottom }
                    width: 8
                    cursorShape: Qt.SplitHCursor
                    property real startX
                    property real startWidth
                    onPressed: mouse => { startX = mapToItem(details, mouse.x, 0).x; startWidth = column.width }
                    onPositionChanged: mouse => details.setColumnWidth(column.modelData.key, startWidth + mapToItem(details, mouse.x, 0).x - startX)
                }
            }
        }
    }

    ListView {
        id: list
        anchors { left: parent.left; right: parent.right; top: columnHeaders.bottom; bottom: parent.bottom }
        model: details.model
        clip: true
        boundsBehavior: Flickable.StopAtBounds
        reuseItems: true
        cacheBuffer: 320
        currentIndex: details.model.currentIndex
        highlightFollowsCurrentItem: false
        rightMargin: 8
        bottomMargin: 24
        interactive: false // TouchScroll handles fingers, mouse drags select
        WheelScroll {
            area: details
            zooms: true
            ownSideways: details.maxHorizontalOffset > 0
            onSideways: distance => details.scrollHorizontalBy(distance)
        }

        delegate: FileDelegate {
            id: row
            folder: details
            required property string originalLocation
            width: list.width - 8
            // A recycled row takes its new file's state at once.
            ListView.onPooled: { pooled = true; animated = false }
            ListView.onReused: { pooled = false; animated = true }

            icon.x: details.columnX(0) + 4
            icon.anchors.verticalCenter: row.verticalCenter
            icon.size: 16
            RoleText {
                visible: !row.editing
                x: details.columnX(0) + 30
                width: details.nameWidth - 34
                anchors.verticalCenter: parent.verticalCenter
                text: row.name
                opacity: row.isCut ? 0.6 : 1
                elide: Text.ElideRight
            }
            Repeater {
                model: details.columns.slice(1)
                delegate: RoleText {
                    role: RoleText.Detail
                    required property var modelData
                    required property int index
                    x: details.columnX(index + 1) + 8
                    width: details.columnWidth(modelData.key) - 16
                    anchors.verticalCenter: row.verticalCenter
                    text: modelData.key === 1 ? row.modifiedText : modelData.key === 2 ? row.type
                        : modelData.key === 3 ? row.sizeText
                        : details.tab.isTrash ? row.originalLocation : row.location
                    horizontalAlignment: modelData.key === 3 ? Text.AlignRight : Text.AlignLeft
                    elide: modelData.key === -1 ? Text.ElideMiddle : Text.ElideRight
                }
            }
        }
    }

    FolderStatus {
        folder: details.model
        tab: details.tab
        anchors { left: list.left; right: list.right; top: list.top; margins: Theme.pageInset }
    }

    TouchScroll {
        id: touchScroll
        viewport: list
        enabled: details.chooser || !details.tab.quickPeekVisible
        bars: [scrollBar, hScrollBar]
        onSideways: distance => details.scrollHorizontalBy(distance)
    }
    ScrollBar {
        id: scrollBar
        flickable: list
        anchors { right: list.right; top: list.top; bottom: hScrollBar.visible ? hScrollBar.top : list.bottom; margins: 2 }
    }
    Item {
        id: hScrollBar
        objectName: "horizontalScrollBar"
        visible: details.maxHorizontalOffset > 0
        anchors { left: list.left; right: scrollBar.visible ? scrollBar.left : list.right; bottom: list.bottom; margins: 2 }
        height: hHover.hovered || hDrag.pressed ? 12 : 6
        Behavior on height { NumberAnimation { duration: Theme.fast } }
        readonly property real ratio: details.totalColumnsWidth > 0 ? Math.min(1, details.width / details.totalColumnsWidth) : 1
        Rectangle {
            anchors.fill: parent
            radius: height / 2
            color: Theme.scrollTrack
            visible: hHover.hovered || hDrag.pressed
        }
        Fill {
            id: hThumb
            y: 2
            height: parent.height - 4
            width: Math.max(32, hScrollBar.width * hScrollBar.ratio)
            x: details.maxHorizontalOffset > 0
                ? (hScrollBar.width - width) * (details.horizontalOffset / details.maxHorizontalOffset) : 0
            radius: height / 2
            color: hHover.hovered || hDrag.pressed ? Theme.scrollThumbHover : Theme.scrollThumb
        }
        HoverHandler { id: hHover }
        MouseArea {
            id: hDrag
            anchors.fill: parent
            property real grab: 0
            onPressed: mouse => {
                grab = mouse.x - hThumb.x
                if (grab < 0 || grab > hThumb.width) {
                    grab = hThumb.width / 2
                    move(mouse.x)
                }
            }
            onPositionChanged: mouse => move(mouse.x)
            function move(x) {
                const track = Math.max(1, hScrollBar.width - hThumb.width)
                const left = Math.max(0, Math.min(track, x - grab))
                details.horizontalOffset = (left / track) * details.maxHorizontalOffset
            }
        }
    }
}
