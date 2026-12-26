// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// Icon views: large icons (with thumbnails), medium and small (icon and name
// on one line), sharing selection, dragging and inline renaming with Details.
Item {
    id: view
    property var tab
    property bool chooser: false
    readonly property var operations: chooser ? null : Ops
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
    function ensureVisible(row) { grid.positionViewAtIndex(row, GridView.Contain) }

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
        interactive: false // dragging selects
        WheelScroll {
            area: view
            zooms: true
        }
        reuseItems: true
        cacheBuffer: 400
        currentIndex: view.model.currentIndex
        highlightFollowsCurrentItem: false

        // Keep vertical scroll steady across bulk batch merges in the same folder/search.
        property real savedContentY: 0
        property string savedPath: ""
        property string savedSearch: ""
        Connections {
            target: view.model
            function onModelAboutToBeReset() {
                grid.savedContentY = grid.contentY
                grid.savedPath = view.model.path
                grid.savedSearch = view.model.search
            }
            function onModelReset() {
                if (view.model.path === grid.savedPath && view.model.search === grid.savedSearch) {
                    const target = grid.savedContentY
                    Qt.callLater(() => {
                        if (!view.model || view.model.path !== grid.savedPath || view.model.search !== grid.savedSearch) return
                        grid.forceLayout()
                        const rows = Math.ceil(view.model.count / Math.max(1, view.columns))
                        const max = Math.max(0, rows * view.cellHeight - grid.height + grid.bottomMargin)
                        grid.contentY = Math.max(0, Math.min(max, target))
                    })
                }
            }
        }

        SelectionBand {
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
            readonly property bool small: view.mode === "small"
            // A recycled cell takes its new file's state at once.
            GridView.onPooled: { pooled = true; fill.animated = false }
            GridView.onReused: { pooled = false; fill.animated = true }

            Fill {
                id: fill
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
                visible: view.chooser || view.tab.renamingPath !== cell.path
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
            Loader {
                active: !view.chooser && view.tab.renamingPath === cell.path
                x: cell.small ? 30 : 4
                y: cell.small ? 2 : icon.y + icon.height + 2
                width: cell.small ? parent.width - 34 : parent.width - 8
                z: 2
                sourceComponent: RenameField {
                    path: cell.path
                    name: cell.name
                    initialText: view.tab.retryRenamePath === cell.path ? view.tab.retryRenameText : ""
                    isDir: cell.isDir
                    centered: !cell.small
                    onDone: newName => view.tab.finishRename(cell.path, newName)
                    onCancelled: view.tab.cancelRename()
                }
            }

            Item {
                id: proxy
                Drag.active: cellMouse.drag.active
                Drag.dragType: Drag.Automatic
                Drag.supportedActions: Qt.CopyAction | Qt.MoveAction | Qt.LinkAction
                Drag.proposedAction: Qt.MoveAction
                Drag.mimeData: view.chooser ? ({}) : ({ "text/uri-list": view.tab.dragUrls(cell.index).join("\r\n") })
                Drag.imageSource: Theme.fileIcons + encodeURIComponent(cell.iconName)
                Drag.imageSourceSize: Qt.size(48, 48)
            }
            MouseArea {
                id: cellMouse
                anchors { fill: parent; margins: 2 }
                hoverEnabled: true
                acceptedButtons: view.chooser ? Qt.LeftButton : Qt.LeftButton | Qt.RightButton | Qt.MiddleButton
                drag.target: view.chooser ? null : proxy
                drag.threshold: 8
                onPressed: mouse => view.tab.pressItem(cell.index, mouse.button, mouse.modifiers)
                onReleased: mouse => { proxy.x = 0; proxy.y = 0; view.tab.releaseItem(cell.index, mouse.button, mouse.modifiers) }
                onCanceled: { proxy.x = 0; proxy.y = 0 }
                onDoubleClicked: mouse => { if (mouse.button === Qt.LeftButton) view.tab.activate(cell.index) }
                onClicked: mouse => {
                    if (mouse.button === Qt.RightButton) {
                        const p = mapToItem(null, mouse.x, mouse.y)
                        view.tab.itemMenu(cell.index, p.x, p.y)
                    } else if (mouse.button === Qt.MiddleButton && cell.isDir) {
                        view.tab.openInNewTab(cell.path)
                    }
                }
            }
            DropArea {
                id: cellDrop
                anchors.fill: parent
                enabled: !view.chooser && cell.isDir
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
        enabled: !view.chooser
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
