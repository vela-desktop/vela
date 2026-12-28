// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// Thin scroll bar for a non-draggable Flickable (file views where dragging
// starts rubber-band selection): widens on hover; wheel scrolls the view.
Item {
    id: bar
    property Flickable flickable
    readonly property real first: flickable ? flickable.originY - flickable.topMargin : 0
    readonly property real extent: flickable ? flickable.contentHeight + flickable.topMargin + flickable.bottomMargin : 0
    readonly property real range: flickable ? Math.max(0, extent - flickable.height) : 0
    readonly property real ratio: extent > 0 ? Math.min(1, flickable.height / extent) : 1
    readonly property real travel: Math.max(0, height - thumb.height)
    visible: ratio < 1
    width: hover.hovered || drag.active ? 12 : 6
    Behavior on width { NumberAnimation { duration: Theme.fast } }

    function scrollBy(dy) {
        flickable.contentY = Math.max(first, Math.min(first + range, flickable.contentY + dy))
    }

    Rectangle {
        anchors.fill: parent
        radius: width / 2
        color: Theme.scrollTrack
        visible: hover.hovered || drag.active
    }
    Fill {
        id: thumb
        x: 2
        width: parent.width - 4
        y: bar.range > 0 ? bar.travel * Math.max(0, Math.min(1, (bar.flickable.contentY - bar.first) / bar.range)) : 0
        height: Math.min(bar.height, Math.max(24, bar.height * bar.ratio))
        radius: width / 2
        color: hover.hovered || drag.active ? Theme.scrollThumbHover : Theme.scrollThumb
    }
    HoverHandler { id: hover }
    MouseArea {
        id: drag
        anchors.fill: parent
        property real grab: 0
        property bool active: pressed
        onPressed: mouse => {
            grab = mouse.y - thumb.y
            if (grab < 0 || grab > thumb.height) {
                grab = thumb.height / 2
                move(mouse.y)
            }
        }
        onPositionChanged: mouse => move(mouse.y)
        function move(y) {
            if (bar.travel <= 0) return
            const top = Math.max(0, Math.min(bar.travel, y - grab))
            bar.flickable.contentY = bar.first + (top / bar.travel) * bar.range
        }
    }
}
