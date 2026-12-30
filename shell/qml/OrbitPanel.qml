// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound

import QtQuick
import Vela.Bluetooth
import Vela.Controls

// The first page in Quick Settings when the taskbar uses Orbit.
Item {
    id: root
    required property var access
    required property var notices
    required property var status
    objectName: "orbitPanel"
    required property real availableHeight
    signal showPage(string page)
    signal openSettings(string name)
    signal invoke(int notificationId, string key, int contactId)

    implicitHeight: historyTitle.y + historyTitle.height + Math.min(Math.max(64, history.contentHeight),
        Math.max(64, availableHeight - historyTitle.y - historyTitle.height))

    // SmallButton keeps the check state tied to the service on refusal.
    component Tile: SmallButton {
        id: tile
        required property string label
        required property string settings
        property string detail: on ? qsTr("On") : qsTr("Off")
        signal activate()
        width: (root.width - tiles.spacing) / 2
        height: 62
        toggle: true
        Accessible.name: label
        Accessible.description: detail
        readonly property color ink: on ? Qt.rgba(Theme.surface.r, Theme.surface.g, Theme.surface.b, 1) : Theme.text
        TouchPress { id: touch }
        onClicked: touch.choose(tile.activate, () => root.openSettings(settings))
        TapHandler {
            acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad | PointerDevice.Stylus
            acceptedButtons: Qt.RightButton
            onTapped: root.openSettings(tile.settings)
        }

        background: Fill {
            radius: 13
            color: tile.on ? Theme.mix(Theme.text, tile.ink, tile.down ? 0.18 : tile.hovered ? 0.09 : 0)
                : Qt.rgba(Theme.text.r, Theme.text.g, Theme.text.b, tile.down ? 0.21 : tile.hovered ? 0.16 : 0.10)
            FocusRing { visible: tile.visualFocus }
        }
        contentItem: Item {
            Icon {
                anchors.verticalCenter: parent.verticalCenter
                size: 18
                source: "image://icon/v" + Theme.iconRevision + "/t" + ("" + tile.ink).substring(1, 7)
                    + "/" + encodeURIComponent(tile.icon.name)
            }
            Column {
                x: 26
                width: parent.width - x
                anchors.verticalCenter: parent.verticalCenter
                spacing: 2
                Text {
                    width: parent.width
                    text: tile.label
                    color: tile.ink
                    font.pixelSize: Theme.fontBody
                    font.weight: Font.DemiBold
                    wrapMode: Text.Wrap
                    maximumLineCount: 2
                    elide: Text.ElideRight
                }
                Text {
                    width: parent.width
                    text: tile.detail
                    textFormat: Text.PlainText
                    color: tile.ink
                    opacity: 0.8
                    font.pixelSize: Theme.fontCaption
                    elide: Text.ElideRight
                }
            }
        }
    }

    Flow {
        id: tiles
        width: parent.width
        spacing: 8

        Tile {
            objectName: "orbitNetwork"
            width: bluetooth.visible ? (root.width - tiles.spacing) / 2 : root.width
            toggle: root.status.wifiAvailable
            icon.name: toggle ? (root.status.wifiEnabled ? "network-wireless" : "network-wireless-disconnected")
                : root.status.networkIconName
            label: toggle ? qsTr("Wi-Fi") : qsTr("Network")
            detail: root.status.networkConnected && (!toggle || root.status.networkWireless) && root.status.networkName !== ""
                ? root.status.networkName : on ? qsTr("On") : toggle ? qsTr("Off") : qsTr("Not connected")
            on: toggle ? root.status.wifiEnabled : root.status.networkConnected
            settings: "network"
            onActivate: {
                if (toggle) root.status.setWifiEnabled(!root.status.wifiEnabled)
                else root.openSettings(settings)
            }
        }
        Tile {
            id: bluetooth
            objectName: "orbitBluetooth"
            visible: Bluetooth.available || Bluetooth.platformBlocked
            readonly property var device: Bluetooth.paired.find(d => d.connected)
            icon.name: on ? "network-bluetooth" : "network-bluetooth-inactive"
            label: qsTr("Bluetooth")
            detail: !on ? qsTr("Off") : !device ? qsTr("On") : device.battery >= 0
                ? qsTr("%1, %2%").arg(device.name).arg(device.battery) : device.name
            on: Bluetooth.powered
            settings: "bluetooth-settings"
            onActivate: Bluetooth.setPowered(!Bluetooth.powered)
        }
        Tile {
            objectName: "orbitNightLight"
            icon.name: "redshift-status-on"
            label: qsTr("Night light")
            on: root.access.nightLight
            settings: "night-light-settings"
            onActivate: root.access.nightLight = !root.access.nightLight
        }
        Tile {
            objectName: "doNotDisturb"
            icon.name: on ? "notifications-disabled" : "notifications"
            label: qsTr("Do not disturb")
            on: root.notices.doNotDisturb
            settings: "notification-settings"
            onActivate: root.notices.doNotDisturb = !root.notices.doNotDisturb
        }
    }

    Item {
        id: historyTitle
        y: tiles.height + 8
        width: parent.width
        height: 36 + (silenced.visible ? silenced.height + 4 : 0)
        Text {
            x: 3
            width: actions.x - x - 4
            height: 36
            verticalAlignment: Text.AlignVCenter
            text: qsTr("Notifications")
            color: Theme.text
            font.pixelSize: Theme.fontBody + 1
            font.weight: Font.DemiBold
            elide: Text.ElideRight
        }
        Row {
            id: actions
            anchors.right: parent.right
            y: 4
            SmallButton {
                visible: history.count > 0
                text: qsTr("Clear all")
                onClicked: root.notices.clearHistory()
            }
            SmallButton {
                objectName: "orbitCalendar"
                icon.name: "view-calendar-month"
                Accessible.name: qsTr("Calendar")
                onClicked: root.showPage("calendar")
            }
            SmallButton {
                objectName: "orbitControls"
                icon.name: "configure"
                Accessible.name: qsTr("Quick settings")
                onClicked: root.showPage("controls")
            }
        }
        Text {
            id: silenced
            y: 36
            width: parent.width
            visible: root.notices.automaticDoNotDisturb && !root.notices.doNotDisturb
            text: qsTr("Silenced while your screen is shared")
            color: Theme.textSecondary
            font.pixelSize: Theme.fontCaption
            wrapMode: Text.Wrap
        }
    }

    NotificationList {
        id: history
        anchors { top: historyTitle.bottom; left: parent.left; right: parent.right; bottom: parent.bottom }
        compact: true
        model: root.notices.history
        onInvoked: (notificationId, key, contactId) => root.invoke(notificationId, key, contactId)
        onDismissed: notificationId => root.notices.dismissFromHistory(notificationId)
    }
}
