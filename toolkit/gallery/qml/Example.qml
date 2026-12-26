// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound

import QtQuick
import Vela.Controls

// The examples live inside the page. Put menus and dialogs in front of
// the full window so the scrolling viewport never clips their input.
Item {
    id: example
    default property alias objects: content.data
    property alias overlays: overlays.data
    required property string guide
    required property string focusHint
    required property Item start
    readonly property real available: content.width
    property int actions: 0
    property string lastAction
    property alias menu: popup
    function record(action: string) {
        ++actions
        lastAction = action
    }

    function reveal() {
        const focus = Window.window?.activeFocusItem
        let child = focus
        while (child && child !== content)
            child = child.parent
        if (!child)
            return
        const top = focus.mapToItem(content, 0, 0).y + content.y - 6
        const bottom = top + Math.min(view.height, focus.height + 12)
        if (top < view.contentY || bottom > view.contentY + view.height) {
            view.cancelFlick()
            view.contentY = Math.max(0, Math.min(view.contentHeight - view.height,
                top < view.contentY ? top : bottom - view.height))
        }
    }
    Connections {
        target: example.Window.window
        function onActiveFocusItemChanged() { Qt.callLater(example.reveal) }
    }
    Flickable {
        id: view
        anchors.fill: parent
        clip: true
        contentHeight: content.height + 2 * content.y
        boundsBehavior: Flickable.StopAtBounds
        WheelScroll {}
        Column {
            id: content
            x: Math.max(16, (view.width - width) / 2)
            y: 22
            width: Math.min(780, Math.max(0, view.width - 32))
            spacing: 18
            onPositioningComplete: if (example.visible) Qt.callLater(example.reveal)
            RoleText { width: parent.width; text: example.guide; role: RoleText.LargeBody }
            RoleText { width: parent.width; text: example.focusHint; secondary: true }
        }
    }
    Item {
        id: overlays
        parent: example.Window.window?.contentItem ?? example
        anchors.fill: parent
        z: 1000
        MenuStack { id: popup; anchors.fill: parent; z: 1200; fallbackFocus: example.start }
    }
}
