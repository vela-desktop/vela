// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

// A centered dialog moves with its shadow. Each dialog decides how to
// handle a click outside, losing focus, and answering or cancelling.
Window {
    id: dialog
    default property alias contents: motion.data
    required property OverlaySurface dialogPanel
    property alias dialogWidth: motion.width
    property alias dialogHeight: motion.height
    readonly property alias opened: motion.opened
    readonly property real room: motion.room
    signal outside()
    signal dismissed()

    visible: false
    color: "transparent"
    width: room + dialogWidth + room
    height: room + dialogHeight + room

    function present() {
        visible = true
        motion.open()
        dialogPanel.forceActiveFocus()
    }
    function dismiss() {
        motion.close()
    }

    // Centered in the output, including the space for the shadow.
    function screenPoint(item, x, y) {
        const p = item.mapToItem(null, x, y)
        return Qt.point((Screen.width - width) / 2 + p.x, (Screen.height - height) / 2 + p.y)
    }

    ShadowRoom {
        panels: [dialog.dialogPanel]
        onOutside: dialog.outside()
    }
    OverlayMotion {
        id: motion
        surface: dialog.dialogPanel
        onClosed: {
            dialog.visible = false
            dialog.dismissed()
        }
    }
}
