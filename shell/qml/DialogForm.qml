// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// The file dialogs live inside a lazily loaded DialogWindow. The form
// supplies the dimensions, while the host owns visibility and activation.
Item {
    id: form
    required property DialogWindow host
    default property alias contents: motion.data
    required property OverlaySurface dialogPanel
    property alias dialogWidth: motion.width
    property alias dialogHeight: motion.height
    signal dismissed()

    width: motion.room + dialogWidth + motion.room
    height: motion.room + dialogHeight + motion.room

    function present() {
        host.reveal()
        motion.open()
        dialogPanel.forceActiveFocus()
    }
    function close() {
        motion.close()
    }
    function deactivate() {
        if (motion.opened && !Menus.isOpen) close()
    }

    // Centered in the output, including the space for the shadow.
    function screenPoint(item, x, y) {
        const p = item.mapToItem(null, x, y)
        return Qt.point((Screen.width - width) / 2 + p.x, (Screen.height - height) / 2 + p.y)
    }

    ShadowRoom {
        panels: [form.dialogPanel]
        onOutside: form.close()
    }
    OverlayMotion {
        id: motion
        surface: form.dialogPanel
        initialOpacity: Theme.firstFade(Screen.refreshRate)
        onClosed: {
            form.host.visible = false
            form.dismissed()
        }
    }
}
