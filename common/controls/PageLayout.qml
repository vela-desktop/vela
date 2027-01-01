// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

// Children in a band supply a height, including any leading y offset.
// Each slot owns its items, which may anchor to the slot's edges.
// The body owns scrolling. The overlay spans the whole window area.
Item {
    id: layout
    property alias navigation: rail.data
    property alias header: heading.data
    property alias commands: bar.data
    property alias body: region.data
    property alias footer: bottomBand.data
    property alias overlay: front.data
    property real navigationWidth: 0
    property real minimumBodyWidth: 0
    readonly property real bodyWidth: region.width
    readonly property real bodyHeight: region.height

    component Band: Item {
        height: {
            let extent = 0
            for (const child of children) {
                if (child.visible)
                    extent = Math.max(extent, child.y + child.height)
            }
            return extent
        }
    }

    Item {
        id: rail
        anchors { left: parent.left; top: parent.top; bottom: parent.bottom }
        width: children.length ? Math.max(0, Math.min(layout.navigationWidth, layout.width - layout.minimumBodyWidth)) : 0
        visible: width > 0
    }
    Band {
        id: heading
        anchors { left: rail.right; right: parent.right; top: parent.top }
    }
    Band {
        id: bar
        anchors { left: rail.right; right: parent.right; top: heading.bottom }
    }
    Item {
        id: region
        anchors { left: rail.right; right: parent.right; top: bar.bottom }
        height: Math.max(0, bottomBand.y - y)
    }
    Band {
        id: bottomBand
        anchors { left: rail.right; right: parent.right; bottom: parent.bottom }
    }
    Item { id: front; anchors.fill: parent }
}
