// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound

import QtQuick
import Vela.Controls

// One layer on the primary output, either a stack next to the taskbar or
// the notification in Orbit's center island. Both share the server timers.
Window {
    id: root
    width: orbit ? Math.round(islandWidth) : 380
    height: Math.max(1, orbit ? Math.ceil(islandHeight) : held)
    // C++ controls visibility so the layer can remap without losing notifications.
    visible: false
    color: "transparent"
    readonly property var popups: Popups
    readonly property var notifications: Notifications
    readonly property var controller: Shell
    readonly property var powerStatus: Status
    readonly property var systemActions: System
    readonly property bool orbit: Styles.taskbar.orbit
    readonly property bool centered: orbit && Menus.orbitNotificationLimit >= 240
    readonly property int inset: centered ? Styles.taskbar.margin : Styles.taskbar.height + 8
    // Keep the gap outside the surface. The numbered buttons underneath
    // must continue receiving clicks while Super is held or space is tight.
    readonly property int edgeAnchor: Styles.taskbar.edgeAnchor
    function placeIsland() {
        if (visible && orbit)
            root.controller.placeAnchored(root, edgeAnchor, 0, inset, inset)
    }
    onEdgeAnchorChanged: placeIsland()
    onInsetChanged: placeIsland()
    onOrbitChanged: placeIsland()
    readonly property real limit: centered ? Menus.orbitNotificationLimit : Math.max(240, Screen.width - 24)
    // Keep a card under the user's finger or cursor until they finish. In
    // particular, a new message must not redirect a reply or an Open click.
    property OrbitNotification pinned: null
    readonly property OrbitNotification current: {
        if (pinned && pinned.notice && !pinned.notice.leaving) return pinned
        let latest = null
        for (let i = cards.count - 1; i >= 0; --i) {
            const card = cards.itemAt(i) as OrbitNotification
            if (!card || !card.notice || card.notice.leaving) continue
            if (card.notice.critical) return card
            if (!latest) latest = card
        }
        return latest
    }
    // Dismissal can reveal another card under a stationary pointer. Pin
    // that card too, after the model finishes reporting the row change.
    function pinCurrent() { pinned = reading ? current : null }
    onCurrentChanged: if (reading && current !== pinned) Qt.callLater(pinCurrent)
    // Keep only the final frozen card visible during the return to the
    // clock. The server can still remove it immediately for privacy.
    readonly property OrbitNotification shown: current || (cards.count
        ? cards.itemAt(cards.count - 1) as OrbitNotification : null)
    // Keep the keyboard owner independent of the selected card. Finishing
    // a reply releases the pin, which may select the next card at once.
    property OrbitNotification editor: null
    readonly property bool replying: visible && !!editor
    onReplyingChanged: root.controller.setPanelKeyboard(root, replying)
    onActiveChanged: if (!active && editor) editor.cancelReply()
    onVisibleChanged: {
        if (!visible && editor) editor.cancelReply()
        placeIsland()
    }
    property real islandWidth: current ? Math.min(limit, current.preferredWidth) : 148
    property real islandHeight: current ? current.implicitHeight : Styles.taskbar.pillHeight
    Behavior on islandWidth { Eased {} }
    Behavior on islandHeight { Eased {} }
    Binding {
        target: Menus
        property: "orbitNotificationWidth"
        value: root.visible && root.centered ? root.islandWidth : 0
    }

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

    // The blurred region follows the island's corners as it expands.
    function updateBlur() {
        if (orbit && shown)
            Effects.setBlur(root, [Qt.rect(0, shown.y, width, shown.height)], shown.radius)
        else
            Effects.setBlur(root, [Qt.rect(0, 0, width, height)])
    }
    onWidthChanged: updateBlur()
    onHeightChanged: updateBlur()
    onShownChanged: updateBlur()
    Component.onCompleted: updateBlur()

    // Keep reading while either device is still here. A mouse leaving
    // during a touch must not restart the timer, or vice versa.
    property bool touching: false // NotificationActivation watches the whole window
    readonly property bool reading: visible && (hover.hovered || touching || replying)
    onReadingChanged: {
        pinCurrent()
        root.notifications.setHovered(reading)
    }
    HoverHandler {
        id: hover
        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad | PointerDevice.Stylus
    }

    Repeater {
        id: cards
        model: root.orbit ? root.popups : null
        delegate: OrbitNotification {
            id: island
            required property var model
            notice: model
            visible: root.shown === island
            opacity: model && !model.leaving ? 1 : 0
            Behavior on opacity { Eased {} }
            repliesEnabled: root.notifications.inlineRepliesEnabled
            onEditingChanged: {
                if (editing) {
                    root.pinned = island
                    root.editor = island
                } else if (root.editor === island) root.editor = null
            }
            saverAvailable: root.powerStatus.powerProfiles.includes("power-saver") && root.powerStatus.powerProfile !== "power-saver"
            batteryPercent: root.powerStatus.batteryPercent
            width: root.width
            height: root.islandHeight
            onHeightChanged: if (visible) root.updateBlur()
            onRadiusChanged: if (visible) root.updateBlur()
            onInvoked: (key, contactId) => root.notifications.invoke(model.notificationId, key, root, contactId)
            onDismissed: root.notifications.dismiss(model.notificationId)
            onLinkActivated: link => root.systemActions.openUrl(link)
            onSaveEnergy: {
                root.powerStatus.powerProfile = "power-saver"
                root.notifications.dismiss(model.notificationId)
            }
            onReplied: (revision, text) => {
                if (root.notifications.reply(model.notificationId, revision, text))
                    Menus.orbitFeedback(qsTr("Reply sent"), false)
            }
            // Release frozen rows after the model finishes reporting their
            // removal. The last row holds the surface for the return to clock.
            Timer {
                interval: root.current ? 0 : Theme.normal
                running: !!island.model && island.model.leaving
                onTriggered: if (island.model) root.popups.release(island.model.stackKey)
            }
        }
    }

    Column {
        id: stack
        // Against the screen's edge, like the window: what stays doesn't move
        // when it changes height.
        x: 12
        y: Styles.taskbar.position === "top" ? 12 : root.height - 12 - height + root.gap
        width: parent.width - 24

        Repeater {
            model: root.orbit ? null : root.popups

            delegate: Item {
                id: slot
                required property var model
                property real shown: 1
                width: stack.width
                height: (toast.height + root.gap) * shown

                NotificationToast {
                    id: toast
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
                    onInvoked: (key, contactId) => root.notifications.invoke(notificationId, key, root, contactId)
                    onDismissed: root.notifications.dismiss(notificationId)
                    onLinkActivated: link => root.systemActions.openUrl(link)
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
