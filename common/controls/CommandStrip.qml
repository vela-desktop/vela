// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound

import QtQuick

// A row of live actions. The owner supplies one MenuStack above the page
// and keeps the actions alive. Specialized hosts with separators, captured
// targets or logical focus can also use CommandLayout on its own.
FocusScope {
    id: strip
    required property MenuStack menus
    required property string moreLabel
    required property list<Command> commands
    property int spacing: Theme.gap / 2
    readonly property int shown: layout.shown
    readonly property string currentCommand: remembered
    readonly property bool overflow: layout.overflow
    property string remembered: ""
    readonly property bool menuOpen: !!menus && menus.isOpen && menus.options.strip === strip
    implicitWidth: Array.from(layout.widths).reduce((sum, width) => sum + width, 0)
    implicitHeight: Math.max(more.implicitHeight, row.implicitHeight)

    function locate(id: string): Item {
        if (id === layout.overflowId)
            return more
        const index = layout.commandIds.indexOf(id)
        return index >= 0 ? buttons.itemAt(index) : null
    }

    function focusCommand(id: string): bool {
        const button = locate(id)
        const target = locate(layout.placement(id))
        if (!button || !button.enabled || !target || !target.visible || !visible || !enabled)
            return false
        remembered = id
        target.forceActiveFocus(Qt.TabFocusReason)
        return true
    }

    function relocate() {
        if (!activeFocus || menuOpen || !remembered)
            return
        if (!focusCommand(remembered)) {
            for (const id of layout.commandIds) {
                if (focusCommand(id))
                    return
            }
        }
    }

    function openOverflow() {
        if (!overflow || menuOpen)
            return
        const point = more.mapToItem(menus, 0, more.height)
        const host = strip
        const captured = Array.from(commands).slice(shown)
        const entries = captured.map(item => item.menuEntry(null,
            () => host?.visible && host.enabled && item?.enabled && host.commands.includes(item)))
        menus.open(entries, point.x, point.y + 2, {
            keyboard: more.visualFocus,
            initialCommand: remembered,
            strip: host,
            onClosed: () => {
                if (host?.visible && host.enabled && host.remembered && !more.visible)
                    host.focusCommand(host.remembered)
            }
        })
    }

    CommandLayout {
        id: layout
        availableWidth: strip.width + strip.spacing
        commandIds: Array.from(strip.commands).map(c => c.commandId)
        widths: {
            const values = []
            for (let i = 0; i < buttons.count; ++i)
                values.push((buttons.itemAt(i)?.implicitWidth ?? 0) + strip.spacing)
            return values
        }
        overflowWidth: more.implicitWidth + strip.spacing
        onShownChanged: Qt.callLater(strip.relocate)
        onCommandIdsChanged: Qt.callLater(strip.relocate)
    }
    Row {
        id: row
        anchors.verticalCenter: parent.verticalCenter
        spacing: strip.spacing
        Repeater {
            id: buttons
            model: strip.commands
            ToolButton {
                required property Command modelData
                required property int index
                objectName: "command:" + modelData.commandId
                visible: index < layout.shown
                action: modelData
                tooltip: modelData.tooltip
                onActiveFocusChanged: if (activeFocus) strip.remembered = modelData.commandId
            }
        }
        ToolButton {
            id: more
            objectName: "command:more"
            icon.name: "view-more-horizontal"
            tooltip: strip.moreLabel
            visible: layout.overflow
            onActiveFocusChanged: if (activeFocus && layout.direct(strip.remembered)) strip.remembered = "more"
            onClicked: strip.openOverflow()
        }
    }
}
