// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// The sharing island can grow past the exclusive zone without resizing
// maximized windows. Multiple recipients use the full screen-sharing menu.
Window {
    id: root
    readonly property var sharing: Sharing
    visible: false
    color: "transparent"
    readonly property int inset: Styles.taskbar.margin
    readonly property var recipient: root.sharing.users.length === 1 ? root.sharing.users[0] : null
    readonly property bool available: Styles.taskbar.orbit && Menus.orbitNotificationLimit >= 300
        && !Menus.orbitNotificationWidth && !!recipient
    width: Math.min(400, Math.max(300, Menus.orbitNotificationLimit))
    height: body.implicitHeight + 32 + inset

    function closeCard() { Menus.orbitSharingOpen = false }
    onAvailableChanged: if (!available) closeCard()
    onActiveChanged: if (!active && visible) closeCard()
    Connections {
        target: Menus
        function onOrbitOutputChanged() { root.closeCard() }
        function onOrbitSharingOpenChanged() {
            if (Menus.orbitSharingOpen && root.available) {
                Shell.placeOnScreen(root, Menus.orbitOutput)
                root.visible = true
                motion.open()
                Effects.setBlur(root, [motion.visibleArea], card.radius)
            } else {
                root.visible = false
                motion.close()
            }
        }
    }

    PanelMotion {
        id: motion
        width: root.width
        height: root.height - root.inset
        y: Styles.taskbar.position === "top" ? root.inset : 0
        focus: true
        Keys.onEscapePressed: root.closeCard()
        onVisibleAreaChanged: if (root.visible) Effects.setBlur(root, [visibleArea], card.radius)
        Rectangle {
            id: card
            anchors.fill: parent
            radius: 24
            color: Theme.taskbar
            border.color: Theme.stroke
            Column {
                id: body
                anchors { left: parent.left; right: parent.right; top: parent.top; margins: 16 }
                spacing: 11
                Row {
                    width: parent.width
                    spacing: 10
                    Rectangle {
                        width: 12
                        height: width
                        radius: 6
                        color: "#ff675a"
                        anchors.verticalCenter: parent.verticalCenter
                    }
                    Text {
                        width: Math.max(0, parent.width - elapsed.width - 32)
                        text: qsTr("Screen sharing")
                        elide: Text.ElideRight
                        font.pixelSize: Theme.fontBody
                        font.weight: Font.DemiBold
                        color: Theme.text
                    }
                    Text {
                        id: elapsed
                        font.pixelSize: Theme.fontBody
                        color: Theme.textSecondary
                        font.features: { "tnum": 1 }
                        Timer {
                            interval: 1000
                            running: root.visible
                            repeat: true
                            triggeredOnStart: true
                            onTriggered: {
                                const seconds = root.sharing.elapsedSeconds()
                                elapsed.text = Math.floor(seconds / 60) + ":" + String(seconds % 60).padStart(2, "0")
                            }
                        }
                    }
                }
                Text {
                    width: parent.width
                    text: root.sharing.summary + (Notifications.silenced ? "\n" + qsTr("Notifications are silenced meanwhile.") : "")
                    textFormat: Text.PlainText
                    color: Theme.text
                    wrapMode: Text.Wrap
                    maximumLineCount: 3
                    elide: Text.ElideRight
                    font.pixelSize: Theme.fontBody
                }
                Row {
                    width: parent.width
                    spacing: 10
                    SmallButton {
                        id: go
                        width: Math.min(implicitWidth, parent.width - dismiss.implicitWidth - 10)
                        enabled: !!root.recipient && !!(root.recipient.desktopId || root.recipient.window)
                        text: root.recipient ? qsTr("Go to %1").arg(root.recipient.name) : ""
                        accent: true
                        onClicked: {
                            const user = root.recipient
                            if (!user) return
                            root.closeCard()
                            if (!(user.desktopId && Tasks.showApp(user.desktopId)) && user.window)
                                Shell.windowAction(user.window, "activate")
                            Menus.windowChosen()
                        }
                    }
                    SmallButton { id: dismiss; text: qsTr("Close"); onClicked: root.closeCard() }
                }
            }
        }
    }
}
