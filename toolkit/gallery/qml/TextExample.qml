// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound
import QtQuick
import Vela.Controls

Example {
    id: page
    guide: qsTr("Change the accent and text size while the invitation has focus.")
    focusHint: qsTr("Tab moves from the invitation to the icon buttons. Press Enter to activate one.")
    start: invite
    property bool invited: false

    Fill {
        width: page.available
        height: body.implicitHeight + 40
        radius: Theme.expressive ? Theme.shapeLarge : Theme.radiusCard
        color: Theme.card
        Column {
            id: body
            x: 20
            y: 20
            width: parent.width - 40
            spacing: 10
            RoleText { width: parent.width; text: qsTr("Friday evening"); role: RoleText.Caption }
            RoleText { width: parent.width; text: qsTr("Under the stars"); role: RoleText.Title }
            RoleText {
                width: parent.width
                text: qsTr("Meet at the old lighthouse before sunset. Bring a blanket and a pair of binoculars.")
            }
            Button {
                id: invite
                objectName: "invite"
                icon.name: page.invited ? "object-select" : "list-add"
                text: page.invited ? qsTr("Going") : qsTr("Join")
                accent: !page.invited
                onClicked: {
                    page.invited = !page.invited
                    page.record(text)
                }
            }
        }
    }

    RoleText { width: page.available; text: qsTr("Icon sizes in logical pixels"); role: RoleText.Subtitle }
    Flow {
        width: page.available
        spacing: 16
        Repeater {
            model: [Theme.iconSmall, Theme.iconMedium, Theme.iconNavigation, Theme.iconStatus, 32, 48]
            Column {
                required property int modelData
                spacing: 5
                ToolButton {
                    anchors.horizontalCenter: parent.horizontalCenter
                    icon.name: "folder"
                    icon.width: parent.modelData
                    implicitHeight: Math.max(Theme.touchTarget, parent.modelData + 12)
                    tooltip: qsTr("Folder · %1").arg(icon.width)
                    onClicked: page.record(tooltip)
                }
                RoleText { anchors.horizontalCenter: parent.horizontalCenter; role: RoleText.Detail; text: parent.modelData }
            }
        }
    }
    TonalSurface {
        width: page.available
        height: caption.implicitHeight + 30
        outlined: true
        RoleText {
            id: caption
            anchors.centerIn: parent
            width: parent.width - 32
            text: qsTr("One line, with the end elided · København · Αθήνα · 東京 · القاهرة")
            elide: Text.ElideRight
            role: RoleText.Label
            color: Theme.surfaceText
        }
    }
}
