// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Bluetooth
import Vela.Controls

// The Windows 11 Home: the device at the top, then the most used cards.
Page {
    // The device: wallpaper thumbnail, name, Rename.
    Item {
        width: parent.width
        height: 140
        Rectangle {
            id: preview
            width: 186
            height: 116
            radius: Theme.radiusCard
            color: "black"
            clip: true
            // 4 inside the frame: its corners less that.
            RoundClip {
                anchors.fill: parent
                anchors.margins: 4
                radius: Theme.nested(preview.radius, 4, 0)
                Image {
                    anchors.fill: parent
                    source: Prefs.wallpaper.startsWith(":") ? "qrc" + Prefs.wallpaper : "file://" + Prefs.wallpaper
                    sourceSize: Qt.size(356, 216)
                    fillMode: Image.PreserveAspectCrop
                    asynchronous: true
                }
            }
        }
        Column {
            anchors { left: preview.right; leftMargin: 20; verticalCenter: preview.verticalCenter }
            spacing: 2
            Text {
                text: About.hostname
                color: Theme.text
                font.pixelSize: Theme.fontSubtitle
                font.weight: Font.DemiBold
            }
            BodyText {
                text: About.model
                visible: text !== ""
                color: Theme.textSecondary
            }
            BodyText {
                text: qsTr("Rename")
                color: Theme.accentFill
                topPadding: 4
                MouseArea {
                    anchors.fill: parent
                    cursorShape: Qt.PointingHandCursor
                    onClicked: root.navigate("about")
                }
            }
        }
    }

    CardGroup {
        title: qsTr("Recommended settings")
        PageLink {
            destination: "background"
            description: qsTr("Pictures, colors and photos for your desktop")
        }
        PageLink {
            destination: "colors"
            description: qsTr("Accent color, light or dark mode for apps")
        }
        PageLink {
            destination: "display"
            description: qsTr("Resolution, scale, refresh rate")
        }
    }

    CardGroup {
        title: qsTr("Bluetooth devices")
        visible: Bluetooth.available || Bluetooth.platformBlocked
        Card {
            icon: "preferences-system-bluetooth"
            title: qsTranslate("SettingsCatalog", "Bluetooth")
            // BlueZ's own Discoverable (docs/bluetooth.md §6.6, rule 2).
            description: !Bluetooth.powered ? qsTr("Off")
                : Bluetooth.adapter.discoverable ? qsTr("Discoverable as \"%1\"").arg(Bluetooth.adapter.name)
                : qsTr("On")
            trailing: Switch {
                checked: Bluetooth.powered
                usable: Bluetooth.active
                onToggled: Bluetooth.setPowered(checked)
            }
        }
        LinkCard {
            icon: "list-add"
            title: qsTr("View all devices")
            onClicked: root.navigate("bluetooth")
        }
    }

    CardGroup {
        title: qsTr("Connection")
        LinkCard {
            icon: Status.networkIconName
            title: Status.networkConnected ? (Status.networkName !== "" ? Status.networkName : qsTr("Connected")) : qsTr("Not connected")
            description: Status.networkConnected ? (Status.networkWireless ? qsTr("Wi-Fi · Connected, secured") : qsTr("Ethernet · Connected")) : qsTr("No Internet connection")
            onClicked: root.navigate("network")
        }
    }
}
