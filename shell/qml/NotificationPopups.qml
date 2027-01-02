// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound

import QtQuick
import Vela.Controls

// Notifications, at the bottom right above the taskbar like on Windows 11. The
// window is as tall as the tiles: the rest of the output stays clickable.
// Each tile is a NotificationToast. One that closes moves out first, then the
// others take its place (NotificationStack, notificationstack.h).
Window {
    id: root
    width: 380
    height: Math.max(1, held)
    // C++ controls visibility so the layer can remap without losing notifications.
    visible: false
    color: "transparent"
    readonly property var popups: Popups

    // The tiles and the room around them. While one leaves, the window keeps
    // its height: the others move inside it, and it shrinks once, at the end.
    readonly property real wanted: stack.implicitHeight - gap + 24
    readonly property int gap: 8
    property real held: 1
    function hold() {
        held = popups.leaving ? Math.max(held, wanted) : wanted
    }
    onWantedChanged: hold()
    Connections {
        target: root.popups
        function onLeavingChanged() { root.hold() }
    }

    // The blurred background under the tiles: the whole window, the tiles give
    // the shape (outside is transparent).
    function updateBlur() {
        Effects.setBlur(root, [Qt.rect(0, 0, width, height)])
    }
    onWidthChanged: updateBlur()
    onHeightChanged: updateBlur()
    Component.onCompleted: updateBlur()

    // Keep reading while either device is still here. A mouse leaving
    // during a touch must not restart the timer, or vice versa.
    property bool touching: false // NotificationActivation watches the whole window
    readonly property bool reading: visible && (hover.hovered || touching)
    onReadingChanged: Notifications.setHovered(reading)
    HoverHandler {
        id: hover
        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad | PointerDevice.Stylus
    }

    Column {
        id: stack
        // Against the screen's edge, like the window: what stays doesn't move
        // when it changes height.
        x: 12
        y: Config.taskbarPosition === "top" ? 12 : root.height - 12 - height + root.gap
        width: parent.width - 24

        Repeater {
            model: root.popups

            delegate: Item {
                id: slot
                required property var model
                property real shown: 1
                width: stack.width
                height: (toast.height + root.gap) * shown

                NotificationToast {
                    id: toast
                    color: Theme.panel(root, Theme.popup)
                    width: parent.width
                    notificationId: slot.model.notificationId
                    appName: slot.model.appName
                    icon: slot.model.icon
                    summary: slot.model.summary
                    body: slot.model.body
                    actions: slot.model.actions
                    hasDefaultAction: slot.model.hasDefaultAction
                    critical: slot.model.critical
                    leaving: slot.model.leaving
                    onInvoked: (key, contactId) => Notifications.invoke(notificationId, key, root, contactId)
                    onDismissed: Notifications.dismiss(notificationId)
                    onLinkActivated: link => System.openUrl(link)
                    onGone: close.start()
                }
                Eased {
                    id: close
                    target: slot
                    property: "shown"
                    to: 0
                    duration: Theme.fast
                    onFinished: root.popups.release(slot.model.stackKey)
                }
            }
        }
    }
}
