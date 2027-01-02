// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound

import QtQuick

// A short navigation list. Supply NavigationRows and optional separators.
// Selection comes from the host. A rebuilt list restores keyboard focus
// by destination only while this pane still owns it.
Flickable {
    id: pane
    default property alias entries: column.data
    property int inset: Theme.gap
    property int verticalInset: Theme.gap
    property alias spacing: column.spacing
    property string focusKey
    readonly property real rowWidth: column.width

    clip: true
    contentHeight: column.height + 2 * verticalInset
    boundsBehavior: Flickable.StopAtBounds
    interactive: contentHeight > height
    WheelScroll {}

    Column {
        id: column
        x: pane.inset
        y: pane.verticalInset
        width: Math.max(0, pane.width - pane.inset * 2)
        spacing: 2
        onChildrenChanged: if (pane.focusKey) Qt.callLater(pane.restore)
        onPositioningComplete: if (pane.focusKey) Qt.callLater(pane.restore)
    }

    function rows() {
        return Array.from(column.children).filter(row => row.visible && row.enabled && row.destination)
    }

    function remember(row) {
        focusKey = row.destination
        reveal(row)
    }

    function reveal(row) {
        const top = row.y + verticalInset - 4
        const bottom = top + row.height + 8
        if (top < contentY || bottom > contentY + height) {
            cancelFlick()
            contentY = Math.max(0, Math.min(contentHeight - height, top < contentY ? top : bottom - height))
        }
    }

    function step(row, key: int) {
        const choices = rows()
        const current = choices.indexOf(row)
        const next = key === Qt.Key_Home ? 0 : key === Qt.Key_End ? choices.length - 1
            : current + (key === Qt.Key_Up ? -1 : 1)
        if (current >= 0 && choices[next])
            choices[next].forceActiveFocus(Qt.TabFocusReason)
    }

    function restore() {
        if (!focusKey || !visible)
            return
        const choices = rows()
        const previous = choices.find(row => row.destination === focusKey)
        const target = previous ?? choices.find(row => row.selected) ?? choices[0]
        if (target) {
            if (!target.activeFocus)
                target.forceActiveFocus(Qt.TabFocusReason)
            remember(target)
        } else {
            focusKey = ""
        }
    }

    onVisibleChanged: if (!visible) focusKey = ""
    Connections {
        target: pane.Window.window
        function onActiveFocusItemChanged() {
            const window = pane.Window.window
            const item = window?.activeFocusItem
            if (item && item !== window.contentItem && item !== pane && item.parent !== column)
                pane.focusKey = ""
        }
    }
}
