// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound

import QtQuick
import Vela.Controls

// The center island. Each live row owns its controls and draft, so a new
// notification cannot take over a press or inherit someone else's reply.
Rectangle {
    id: card
    objectName: "orbitNotification"
    required property var notice
    required property bool repliesEnabled
    required property bool saverAvailable
    required property int batteryPercent
    property bool expanded: false
    property bool editing: false
    readonly property int revision: repliesEnabled && !notice.leaving ? notice.replyRevision : 0
    readonly property bool offerSaver: notice.lowBattery && saverAvailable
    readonly property bool complete: notice.transferComplete && !expanded
    readonly property bool shortBattery: offerSaver && batteryPercent >= 0 && !expanded
    readonly property real preferredWidth: expanded ? 430 : complete ? 250 : offerSaver ? 348 : 398
    signal invoked(string key, int contactId)
    signal dismissed()
    signal linkActivated(string link)
    signal replied(int revision, string text)
    signal saveEnergy()

    implicitHeight: Math.max(expanded ? 112 : complete || shortBattery ? 40 : 54,
                             content.implicitHeight + (expanded ? 28 : shortBattery ? 8 : 14))
    radius: expanded ? 24 : height / 2
    color: Theme.taskbar
    border.color: notice.critical ? Theme.error : Theme.stroke
    border.width: 1
    clip: true
    enabled: !notice.leaving
    Accessible.role: Accessible.Button
    Accessible.name: notice.appName + ", " + notice.summary
    Accessible.onPressAction: expanded = true
    Behavior on radius { Eased {} }
    transform: Translate { id: slide }
    NotificationSwipe {
        offset: slide
        enabled: !card.notice.leaving
        onDismissed: card.dismissed()
    }

    function cancelReply() {
        editing = false
        field.focus = false
        field.clear()
    }
    function submit() {
        if (revision && field.text.trim().length)
            replied(revision, field.text)
    }
    onRevisionChanged: cancelReply()
    onVisibleChanged: {
        if (!visible) {
            cancelReply()
            expanded = false
        }
    }
    Keys.onEscapePressed: {
        if (editing) cancelReply()
        else dismissed()
    }
    HoverHandler {
        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad | PointerDevice.Stylus
        // The power button must stay under the pointer as it approaches.
        // The text beside it still opens the details on click.
        onHoveredChanged: if (hovered && !card.offerSaver) card.expanded = true
    }
    MouseArea {
        anchors.fill: parent
        acceptedButtons: Qt.LeftButton | Qt.RightButton
        onClicked: mouse => {
            if (mouse.button === Qt.RightButton) card.dismissed()
            else card.expanded = true
        }
    }

    component Action: Button {
        id: action
        implicitWidth: Math.min(content.width, Math.max(54, label.implicitWidth + 22))
        implicitHeight: Math.max(32, label.implicitHeight + 8)
        leftPadding: 10
        rightPadding: 10
        font.pixelSize: Theme.fontCaption
        contentItem: Text {
            id: label
            text: action.text
            textFormat: Text.PlainText
            color: action.accent ? Theme.accentText : Theme.text
            font: action.font
            horizontalAlignment: Text.AlignHCenter
            verticalAlignment: Text.AlignVCenter
            elide: Text.ElideRight
        }
    }

    Column {
        id: content
        anchors.centerIn: parent
        width: Math.max(1, card.width - 32)
        spacing: 9

        Row {
            width: parent.width
            spacing: 10
            Icon {
                id: logo
                anchors.verticalCenter: parent.verticalCenter
                size: card.complete || card.shortBattery ? 22 : 30
                source: card.complete ? Theme.icons + "emblem-ok" : Theme.versionedIcon(card.notice.icon)
            }
            Column {
                anchors.verticalCenter: parent.verticalCenter
                width: Math.max(1, parent.width - logo.width - 10
                                - (when.visible ? when.width + 10 : 0)
                                - (saver.visible ? saver.width + 10 : 0))
                Row {
                    width: parent.width
                    spacing: 6
                    Text {
                        width: Math.min(implicitWidth, Math.max(1, parent.width - (app.visible ? app.width + 6 : 0)))
                        text: card.shortBattery ? qsTr("Battery at %1%").arg(card.batteryPercent)
                            : card.notice.summary || card.notice.appName
                        textFormat: Text.PlainText
                        font.pixelSize: Theme.fontBody
                        font.weight: Theme.weightEmphasis
                        color: Theme.text
                        elide: Text.ElideRight
                    }
                    Text {
                        id: app
                        visible: card.expanded && card.notice.summary !== ""
                        width: Math.min(implicitWidth, parent.width * 0.44)
                        anchors.verticalCenter: parent.verticalCenter
                        text: card.notice.appName
                        textFormat: Text.PlainText
                        font.pixelSize: Theme.fontCaption
                        color: Theme.textSecondary
                        elide: Text.ElideRight
                    }
                }
                Text {
                    width: parent.width
                    visible: !card.complete && !card.shortBattery && text !== ""
                    text: card.notice.body
                    textFormat: Text.StyledText
                    font.pixelSize: Theme.fontBody
                    color: Theme.textSecondary
                    wrapMode: Text.Wrap
                    maximumLineCount: card.expanded ? 4 : 1
                    elide: Text.ElideRight
                    linkColor: Theme.accentFill
                    onLinkActivated: link => card.linkActivated(link)
                }
            }
            Text {
                id: when
                anchors.verticalCenter: parent.verticalCenter
                visible: !card.expanded && !saver.visible && !card.complete
                text: qsTr("now")
                color: Theme.textSecondary
                font.pixelSize: Theme.fontCaption
            }
            Action {
                id: saver
                anchors.verticalCenter: parent.verticalCenter
                visible: card.offerSaver
                width: Math.min(implicitWidth, parent.width * 0.5)
                text: qsTr("Enable energy saver")
                onClicked: if (card.offerSaver) card.saveEnergy()
            }
        }

        Flow {
            width: parent.width
            spacing: 6
            visible: card.expanded
            TextBox {
                id: field
                objectName: "orbitReply"
                visible: card.revision !== 0
                width: Math.min(parent.width, Math.max(120, parent.width - dismiss.width - 6
                                - (open.visible ? open.width + 6 : 0) - (send.visible ? send.width + 6 : 0)))
                placeholderText: card.notice.replyPlaceholder || qsTr("Reply")
                Accessible.name: placeholderText
                maximumLength: 4096
                onPressed: card.editing = true
                onAccepted: card.submit()
            }
            Action {
                id: send
                visible: field.visible && field.text.trim().length > 0
                text: qsTr("Send")
                accent: true
                onClicked: card.submit()
            }
            Action {
                id: open
                visible: card.notice.hasDefaultAction
                text: qsTr("Open")
                accent: !send.visible
                TouchPress { id: openTouch }
                onClicked: {
                    if (!openTouch.touching || !openTouch.moved)
                        card.invoked("default", openTouch.contactId)
                }
            }
            Action {
                id: dismiss
                text: qsTr("Dismiss")
                subtle: true
                onClicked: card.dismissed()
            }
            Repeater {
                model: card.expanded ? card.notice.actions : []
                delegate: Action {
                    required property var modelData
                    text: modelData.label
                    TouchPress { id: actionTouch }
                    onClicked: {
                        if (!actionTouch.touching || !actionTouch.moved)
                            card.invoked(modelData.key, actionTouch.contactId)
                    }
                }
            }
        }
    }
}
