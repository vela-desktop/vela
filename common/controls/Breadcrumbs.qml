// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Templates as T

// items are ordered from root to current and provide key, title, optional
// icon and optional menuTitle. Keep only the suffix that fits instantiated.
// The host supplies the menu coordinates, navigation and drop policy.
FocusScope {
    id: trail
    required property var items
    required property string overflowLabel
    property bool heading: false
    property int fontSize: heading ? Theme.fontTitle : Theme.fontBody
    property bool allowDrops: false
    property real corner: Theme.radius
    property string focusedKey
    property bool focusedChevron: false
    signal activated(string key)
    signal alternate(string key)
    signal branches(string key, Item opener, bool keyboard)
    signal showMenu(var entries, Item opener, string initialCommand, bool keyboard)
    signal dropped(string key, var event)

    implicitHeight: heading ? Math.ceil(measure.height) + 2 : 32
    FontMetrics {
        id: measure
        font.pixelSize: trail.fontSize
        font.weight: trail.heading ? Theme.weightEmphasis : Font.Normal
    }
    readonly property real moreWidth: Math.min(width, heading ? 44 : 32)
    readonly property var visibleParts: {
        void measure.font // advanceWidth() alone does not track font changes.
        const parts = []
        let free = Math.max(0, width)
        for (let i = items.length - 1; i >= 0; --i) {
            const item = items[i]
            const last = i === items.length - 1
            const arrow = heading ? (last ? 0 : 32) : item.menuTitle ? 18 : 0
            const wanted = Math.ceil(measure.advanceWidth(item.title)) + (heading ? 1 : 12)
                + (item.icon ? 22 : 0) + arrow
            const available = Math.max(0, free - (i ? moreWidth : 0))
            if (!last && wanted > available)
                break
            const allotted = Math.min(wanted, available)
            parts.unshift({ item, index: i, last, allotted, arrow: Math.min(arrow, allotted / 2) })
            free -= allotted
        }
        return parts
    }
    readonly property int hiddenCount: Math.max(0, items.length - visibleParts.length)
    function previousEntries() {
        return items.slice(0, hiddenCount).map(item => {
            const key = item.key
            const current = () => trail?.items.find(i => i.key === key)
            return {
                commandId: key,
                get text() { return (current()?.title ?? "").replace(/&/g, "&&") },
                get enabled() { return !!current() },
                action: () => { if (current()) trail.activated(key) }
            }
        })
    }

    function focusPart(key: string, branch: bool) {
        const index = visibleParts.findIndex(part => part.item.key === key)
        if (index < 0 && more.visible)
            more.forceActiveFocus(Qt.TabFocusReason)
        else if (index >= 0)
            pieces.itemAt(index)?.takeFocus(branch)
    }
    function restore() {
        if (!activeFocus || !focusedKey)
            return
        if (!items.some(i => i.key === focusedKey))
            focusedKey = visibleParts[0]?.item.key ?? ""
        focusPart(focusedKey, focusedChevron)
    }
    onVisiblePartsChanged: if (activeFocus) Qt.callLater(restore)

    Row {
        height: parent.height
        ToolButton {
            id: more
            objectName: "earlierLocations"
            visible: trail.hiddenCount > 0
            width: trail.moreWidth
            height: Math.min(parent.height, 32)
            anchors.verticalCenter: parent.verticalCenter
            tooltip: trail.overflowLabel
            icon.name: "view-more-horizontal-symbolic"
            onActiveFocusChanged: {
                if (activeFocus && (!trail.focusedKey || trail.visibleParts.some(p => p.item.key === trail.focusedKey))) {
                    trail.focusedKey = trail.items[trail.hiddenCount - 1]?.key ?? ""
                    trail.focusedChevron = false
                }
            }
            onClicked: trail.showMenu(trail.previousEntries(), more, visualFocus ? trail.focusedKey : "", visualFocus)
            Keys.onRightPressed: pieces.itemAt(0)?.takeFocus(false)
        }
        Repeater {
            id: pieces
            model: trail.visibleParts.length
            delegate: Item {
                id: part
                required property int index
                readonly property var slot: trail.visibleParts[index]
                readonly property var crumb: slot?.item
                readonly property string key: crumb?.key ?? ""
                readonly property bool link: !trail.heading || !slot?.last
                width: slot?.allotted ?? 0
                height: trail.height

                function takeFocus(branch) {
                    const target = branch && arrow.enabled ? arrow : piece
                    if (target.enabled)
                        target.forceActiveFocus(Qt.TabFocusReason)
                }
                function go(delta) {
                    if (index + delta < 0 && more.visible)
                        more.forceActiveFocus(Qt.BacktabFocusReason)
                    else
                        pieces.itemAt(index + delta)?.takeFocus(false)
                }

                T.Button {
                    id: piece
                    objectName: "crumb" + (part.slot?.index ?? -1)
                    property string pressedKey
                    readonly property alias color: fill.color
                    anchors.verticalCenter: parent.verticalCenter
                    width: Math.max(0, parent.width - arrow.width)
                    height: trail.heading ? parent.height : Math.min(parent.height, 26)
                    text: part.crumb?.title ?? ""
                    focusPolicy: part.link ? Qt.TabFocus : Qt.NoFocus
                    hoverEnabled: part.link
                    Accessible.role: part.link ? Accessible.Button : Accessible.StaticText
                    Accessible.name: text
                    onActiveFocusChanged: if (activeFocus) {
                        trail.focusedKey = part.key
                        trail.focusedChevron = false
                    }
                    onPressed: pressedKey = part.key
                    onCanceled: pressedKey = ""
                    onClicked: {
                        const valid = !pressedKey || pressedKey === part.key
                        pressedKey = ""
                        if (part.link && valid) trail.activated(part.key)
                    }
                    Keys.onLeftPressed: part.go(-1)
                    Keys.onRightPressed: part.go(1)
                    Keys.onDownPressed: event => {
                        if (arrow.enabled && !event.isAutoRepeat)
                            trail.branches(part.key, arrow, true)
                    }
                    Keys.onReturnPressed: event => { if (!event.isAutoRepeat) clicked() }
                    Keys.onEnterPressed: event => { if (!event.isAutoRepeat) clicked() }
                    background: Fill {
                        id: fill
                        radius: trail.corner
                        color: trail.heading ? "transparent"
                            : piece.hovered || drop.containsDrag ? Theme.hoverLayer : Theme.restLayer
                        FocusRing { visible: piece.visualFocus }
                    }
                    contentItem: Item {
                        clip: true
                        Icon {
                            id: symbol
                            visible: !!part.crumb?.icon
                            x: 6
                            anchors.verticalCenter: parent.verticalCenter
                            source: visible ? Theme.fileIcons + encodeURIComponent(part.crumb?.icon ?? "") : ""
                        }
                        Text {
                            objectName: "crumbLabel"
                            x: trail.heading ? 0 : symbol.visible ? 28 : 6
                            width: Math.max(0, parent.width - x - (trail.heading ? 0 : 6))
                            anchors.verticalCenter: parent.verticalCenter
                            text: piece.text
                            textFormat: Text.PlainText
                            elide: Text.ElideRight
                            font: measure.font
                            color: !trail.heading || part.slot?.last ? Theme.text
                                : piece.hovered ? Theme.textSecondary : Theme.textTertiary
                        }
                    }
                    MouseArea {
                        anchors.fill: parent
                        enabled: part.link
                        acceptedButtons: Qt.MiddleButton
                        cursorShape: trail.heading ? Qt.PointingHandCursor : Qt.ArrowCursor
                        property string start
                        onPressed: start = part.key
                        onClicked: if (start === part.key) trail.alternate(part.key)
                    }
                    DropArea {
                        id: drop
                        anchors.fill: parent
                        enabled: trail.allowDrops
                        onEntered: drag => { if (!drag.hasUrls) drag.accepted = false }
                        onDropped: event => trail.dropped(part.key, event)
                    }
                }
                T.Button {
                    id: arrow
                    objectName: "branch" + (part.slot?.index ?? -1)
                    property string pressedKey
                    x: piece.width
                    width: part.slot?.arrow ?? 0
                    height: piece.height
                    visible: width > 0
                    enabled: visible && !!part.crumb?.menuTitle
                    anchors.verticalCenter: parent.verticalCenter
                    Accessible.name: part.crumb?.menuTitle ?? ""
                    Accessible.ignored: !enabled
                    focusPolicy: enabled ? Qt.TabFocus : Qt.NoFocus
                    hoverEnabled: true
                    onActiveFocusChanged: if (activeFocus) {
                        trail.focusedKey = part.key
                        trail.focusedChevron = true
                    }
                    onPressed: pressedKey = part.key
                    onCanceled: pressedKey = ""
                    onClicked: {
                        const valid = !pressedKey || pressedKey === part.key
                        pressedKey = ""
                        if (enabled && valid) trail.branches(part.key, arrow, visualFocus)
                    }
                    Keys.onLeftPressed: part.takeFocus(false)
                    Keys.onRightPressed: part.go(1)
                    Keys.onReturnPressed: event => { if (!event.isAutoRepeat) clicked() }
                    Keys.onEnterPressed: event => { if (!event.isAutoRepeat) clicked() }
                    background: Fill {
                        radius: trail.corner
                        color: arrow.hovered ? Theme.hoverLayer : Theme.restLayer
                        FocusRing { visible: arrow.visualFocus }
                    }
                    contentItem: Item {
                        Chevron {
                            anchors.centerIn: parent
                            scale: trail.heading ? 1.4 : 1
                            color: trail.heading ? Theme.textTertiary : Theme.textSecondary
                        }
                    }
                }
            }
        }
    }
}
