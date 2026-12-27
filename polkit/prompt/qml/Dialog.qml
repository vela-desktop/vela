// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Effects
import QtQuick.Window
import Vela.Controls

// User Account Control (docs/polkit-agent.md §6.2): over the screen's veil,
// who is asking and what for, the identity and the password, Yes and No.
//
// Every Text is plain text: names, messages and PAM's words come from apps,
// .desktop files and the system, and markup in them must not change how the
// dialog looks.
Window {
    id: window
    color: "transparent"
    title: qsTr("User Account Control")

    readonly property bool canAnswer: Request.asking && !Request.checking && !Request.unavailable
                                      && !Request.closing && !!field.item && !field.composing
                                      && (field.length > 0 || Request.echo)
    readonly property var selectedIdentity: {
        for (const identity of Request.identities) {
            if (identity.uid === Request.selectedUid)
                return identity
        }
        return null
    }
    property bool showDetails: false

    function answer() {
        if (!canAnswer)
            return
        Request.respond(field.answer())
    }

    function beginQuestion() {
        // Retire the previous editor state before a new question can
        // change a concealed reply into a visible field.
        field.reset(!Request.echo)
        field.takeFocus()
        Qt.callLater(window.reveal, fieldRow)
    }

    // Scrolls the dialog's content so that `item` is in view.
    function reveal(item) {
        const y = item.mapToItem(column, 0, 0).y
        if (y < scroller.contentY)
            scroller.contentY = Math.max(0, y - 16)
        else if (y + item.height > scroller.contentY + scroller.height)
            scroller.contentY = Math.min(scroller.contentHeight - scroller.height, y + item.height + 16 - scroller.height)
    }

    function updateBlur() {
        Effects.setBlur(window, [Qt.rect(0, 0, width, height)])
    }
    onWidthChanged: updateBlur()
    onHeightChanged: updateBlur()
    Component.onCompleted: {
        updateBlur()
        if (Request.asking)
            beginQuestion()
    }

    Connections {
        target: Request
        function onAsked() { window.beginQuestion() }
        function onSelectedUidChanged() { field.reset() }
        function onClosingChanged() { if (Request.closing) field.reset() }
        function onConversationChanged() {
            if (Request.checking || Request.unavailable || !Request.asking)
                field.reset()
        }
        function onRetried() {
            shake.restart()
        }
    }

    // --- the veil ---
    Rectangle {
        anchors.fill: parent
        color: Theme.veilFor(window)
        opacity: 0
        Component.onCompleted: opacity = Qt.binding(() => Request.closing ? 0 : 1)
        Behavior on opacity { Eased { duration: Request.closing ? Theme.normal : Theme.slow } }
    }
    MouseArea {
        anchors.fill: parent
        hoverEnabled: true
        acceptedButtons: Qt.AllButtons
        onWheel: wheel => wheel.accepted = true
    }

    // --- the dialog ---
    FocusScope {
        id: scope
        anchors.fill: parent
        focus: true
        Keys.onEscapePressed: Request.cancel()

        Loader {
            // Like Vela.Controls.Shadow, do not allocate a shader effect
            // when the scene graph cannot render one in offscreen tests.
            active: GraphicsInfo.api === GraphicsInfo.Vulkan
            anchors.fill: panel
            opacity: panel.opacity
            scale: panel.scale
            onLoaded: Effects.ownShadowMaterial(item)
            sourceComponent: RectangularShadow {
                radius: panel.radius
                blur: 48
                offset: Qt.vector2d(0, 16)
                color: Qt.rgba(0, 0, 0, 0.45)
            }
        }

        Rectangle {
            id: panel
            objectName: "panel"
            anchors.centerIn: parent
            width: Math.min(456, parent.width - 32)
            height: Math.min(column.height + footer.height, parent.height - 32)
            radius: Theme.radiusOverlay
            color: Theme.dialog
            border.width: 1
            border.color: Theme.dialogStroke
            opacity: 0
            scale: 1 + 0.05 * Theme.motion
            Component.onCompleted: {
                opacity = Qt.binding(() => Request.closing ? 0 : 1)
                scale = Qt.binding(() => Request.closing ? 1 - 0.02 * Theme.motion : 1)
            }
            Behavior on opacity { NumberAnimation { duration: Request.closing ? Theme.fast : Theme.normal } }
            Behavior on scale { Eased {} }

            Accessible.role: Accessible.Dialog
            Accessible.name: window.title

            // On a short output the content above the buttons scrolls.
            Flickable {
                id: scroller
                anchors { top: parent.top; left: parent.left; right: parent.right; bottom: footer.top }
                contentHeight: column.height
                clip: true
                boundsBehavior: Flickable.StopAtBounds
                interactive: contentHeight > height
                WheelScroll {}
                // Sizes arrive after the first layout: keep the password in view.
                onHeightChanged: if (field.activeFocus) Qt.callLater(window.reveal, fieldRow)
                onContentHeightChanged: if (field.activeFocus) Qt.callLater(window.reveal, fieldRow)
                Column {
                    id: column
                    width: scroller.width

                    // Title and question.
                    Item {
                        width: parent.width
                        height: header.height + 48
                        Column {
                            id: header
                            x: 24
                            y: 24
                            width: parent.width - 48
                            spacing: 12
                            Text {
                                textFormat: Text.PlainText
                                width: parent.width
                                text: window.title
                                color: Theme.textSecondary
                                font.pixelSize: Theme.fontCaption
                            }
                            Text {
                                textFormat: Text.PlainText
                                width: parent.width
                                text: qsTr("Do you want to allow this app to make changes to your device?")
                                color: Theme.text
                                font.pixelSize: Theme.fontSubtitle
                                font.weight: Font.DemiBold
                                wrapMode: Text.Wrap
                            }
                        }
                    }

                    // Who is asking, and what for.
                    Item {
                        width: parent.width
                        height: app.height + 8
                        Row {
                            id: app
                            x: 24
                            width: parent.width - 48
                            spacing: 16
                            Icon {
                                size: 40
                                source: {
                                    const icon = Request.appIcon !== "" ? Request.appIcon
                                               : Request.iconName !== "" ? Request.iconName : "application-x-executable"
                                    return Theme.icons + encodeURIComponent(icon)
                                }
                            }
                            Column {
                                width: parent.width - 56
                                spacing: 4
                                Text {
                                    textFormat: Text.PlainText
                                    objectName: "appName"
                                    width: parent.width
                                    text: Request.appName !== "" ? Request.appName : qsTr("Unknown program")
                                    color: Theme.text
                                    font.pixelSize: Theme.fontBodyLarge
                                    font.weight: Font.DemiBold
                                    elide: Text.ElideRight
                                }
                                Text {
                                    textFormat: Text.PlainText
                                    width: parent.width
                                    text: Request.message
                                    visible: text !== ""
                                    color: Theme.textSecondary
                                    font.pixelSize: Theme.fontBody
                                    wrapMode: Text.Wrap
                                }
                                // "Show more details"
                                Text {
                                    textFormat: Text.PlainText
                                    id: detailsLink
                                    topPadding: 4
                                    text: window.showDetails ? qsTr("Hide details") : qsTr("Show more details")
                                    color: Theme.link
                                    font.pixelSize: Theme.fontBody
                                    font.underline: detailsMouse.containsMouse || activeFocus
                                    activeFocusOnTab: true
                                    Accessible.role: Accessible.Link
                                    Accessible.name: text
                                    Keys.onSpacePressed: window.showDetails = !window.showDetails
                                    Keys.onReturnPressed: window.showDetails = !window.showDetails
                                    MouseArea {
                                        id: detailsMouse
                                        anchors.fill: parent
                                        hoverEnabled: true
                                        cursorShape: Qt.PointingHandCursor
                                        onClicked: window.showDetails = !window.showDetails
                                    }
                                }
                                Flickable {
                                    id: details
                                    visible: window.showDetails
                                    width: parent.width
                                    height: Math.min(detailsColumn.height, 140)
                                    contentHeight: detailsColumn.height
                                    clip: true
                                    boundsBehavior: Flickable.StopAtBounds
                                    WheelScroll {}
                                    Column {
                                        id: detailsColumn
                                        width: details.width
                                        spacing: 2
                                        Repeater {
                                            model: [{ key: qsTr("Action"), value: Request.actionId }].concat(Request.details)
                                            Text {
                                                required property var modelData
                                                width: parent.width
                                                text: modelData.key + ": " + modelData.value
                                                textFormat: Text.PlainText
                                                color: Theme.textSecondary
                                                font.pixelSize: Theme.fontCaption
                                                wrapMode: Text.WrapAnywhere
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }

                    Rectangle {
                        x: 24
                        width: parent.width - 48
                        height: 1
                        color: Theme.divider
                    }

                    // Identity and password.
                    Item {
                        width: parent.width
                        height: credentials.height + 40
                        Column {
                            id: credentials
                            x: 24
                            y: 20
                            width: parent.width - 48
                            spacing: 12

                            Text {
                                textFormat: Text.PlainText
                                width: parent.width
                                text: window.selectedIdentity && window.selectedIdentity.uid === Request.currentUid
                                      ? qsTr("To continue, enter your password.")
                                      : qsTr("To continue, enter an administrator's password.")
                                color: Theme.text
                                font.pixelSize: Theme.fontBody
                                wrapMode: Text.Wrap
                            }

                            // One identity, or the choice among several.
                            Flickable {
                                id: identityList
                                width: parent.width
                                // Three and a half tiles at most: a long list scrolls.
                                height: Math.min(identityColumn.height, 56 * 3.5 + 4 * 3)
                                contentHeight: identityColumn.height
                                clip: true
                                boundsBehavior: Flickable.StopAtBounds
                                WheelScroll {}
                                Column {
                                    id: identityColumn
                                    width: identityList.width
                                    spacing: 4
                                    Repeater {
                                        model: Request.chooseIdentity ? Request.identities
                                               : (window.selectedIdentity ? [window.selectedIdentity] : [])
                                        delegate: Fill {
                                            id: tile
                                            required property var modelData
                                            readonly property bool selected: modelData.uid === Request.selectedUid
                                            objectName: "identity-" + modelData.uid
                                            width: parent.width
                                            height: 56
                                            radius: Theme.radius
                                            color: !Request.chooseIdentity ? Theme.subtleRest
                                                 : selected ? Theme.controlPressed
                                                 : tileMouse.containsMouse ? Theme.subtleHover : Theme.subtleRest
                                            border.width: Request.chooseIdentity && selected ? 1 : 0
                                            border.color: Theme.accentFill
                                            activeFocusOnTab: Request.chooseIdentity
                                            Accessible.role: Request.chooseIdentity ? Accessible.RadioButton : Accessible.StaticText
                                            Accessible.name: modelData.name
                                            Accessible.checked: selected
                                            Accessible.onPressAction: if (Request.chooseIdentity) Request.selectIdentity(modelData.uid)
                                            Keys.onSpacePressed: Request.selectIdentity(modelData.uid)

                                            Row {
                                                anchors.verticalCenter: parent.verticalCenter
                                                x: Request.chooseIdentity ? 8 : 0
                                                spacing: 12
                                                Item {
                                                    width: 40
                                                    height: 40
                                                    Rectangle {
                                                        id: avatarMask
                                                        anchors.fill: parent
                                                        radius: width / 2
                                                        color: Theme.accentFill
                                                        layer.enabled: true
                                                        visible: avatar.status !== Image.Ready
                                                        Text {
                                                            textFormat: Text.PlainText
                                                            anchors.centerIn: parent
                                                            text: (tile.modelData.name || "?").charAt(0).toUpperCase()
                                                            color: Theme.accentText
                                                            font.pixelSize: Theme.fontBodyLarge
                                                            font.weight: Font.DemiBold
                                                        }
                                                    }
                                                    Image {
                                                        id: avatar
                                                        anchors.fill: parent
                                                        visible: false
                                                        source: tile.modelData.avatar ? "file://" + tile.modelData.avatar : ""
                                                        sourceSize: Qt.size(width, height)
                                                        fillMode: Image.PreserveAspectCrop
                                                    }
                                                    MultiEffect {
                                                        anchors.fill: parent
                                                        source: avatar
                                                        visible: avatar.status === Image.Ready
                                                        maskEnabled: true
                                                        maskSource: avatarMask
                                                    }
                                                }
                                                Column {
                                                    anchors.verticalCenter: parent.verticalCenter
                                                    Text {
                                                        textFormat: Text.PlainText
                                                        text: tile.modelData.name
                                                        color: Theme.text
                                                        font.pixelSize: Theme.fontBody
                                                        font.weight: Font.DemiBold
                                                    }
                                                    Text {
                                                        textFormat: Text.PlainText
                                                        text: tile.modelData.login
                                                        visible: text !== tile.modelData.name
                                                        color: Theme.textSecondary
                                                        font.pixelSize: Theme.fontCaption
                                                    }
                                                }
                                            }
                                            MouseArea {
                                                id: tileMouse
                                                anchors.fill: parent
                                                enabled: Request.chooseIdentity
                                                hoverEnabled: true
                                                onClicked: Request.selectIdentity(tile.modelData.uid)
                                            }
                                        }
                                    }
                                }
                            }

                            // PAM's question: usually "Password:", and then the
                            // field's placeholder is enough.
                            Text {
                                textFormat: Text.PlainText
                                readonly property bool plainPassword: /^\s*(password|passwor[dt]|parola d'ordine)\s*:?\s*$/i.test(Request.promptText)
                                width: parent.width
                                visible: Request.promptText !== "" && (Request.echo || !plainPassword)
                                text: Request.promptText
                                color: Theme.text
                                font.pixelSize: Theme.fontBody
                                wrapMode: Text.Wrap
                            }

                            Item {
                                id: fieldRow
                                width: parent.width
                                height: field.height
                                ReplyField {
                                    id: field
                                    objectName: "reply"
                                    editorName: "password"
                                    width: parent.width
                                    enabled: !Request.unavailable && !Request.closing
                                    readOnly: !Request.asking || Request.checking
                                    placeholderText: Request.echo ? "" : qsTr("Password")
                                    question: Request.promptText !== "" ? Request.promptText : qsTr("Password")
                                    focus: true
                                    onAccepted: window.answer()
                                    onActiveFocusChanged: if (activeFocus) Qt.callLater(window.reveal, fieldRow)
                                }
                                // Its beats in twelfths of `fast`: 270 ms at Vela's
                                // speed, scaled with every other duration.
                                SequentialAnimation {
                                    id: shake
                                    loops: 1
                                    NumberAnimation { target: field; property: "x"; to: -10 * Theme.motion; duration: Theme.fast * 5 / 12 }
                                    NumberAnimation { target: field; property: "x"; to: 10 * Theme.motion; duration: Theme.fast * 7 / 12 }
                                    NumberAnimation { target: field; property: "x"; to: -6 * Theme.motion; duration: Theme.fast * 6 / 12 }
                                    NumberAnimation { target: field; property: "x"; to: 4 * Theme.motion; duration: Theme.fast * 5 / 12 }
                                    NumberAnimation { target: field; property: "x"; to: 0; duration: Theme.fast * 4 / 12 }
                                }
                                // While PAM checks: a line running under the field.
                                Item {
                                    anchors { left: field.left; right: field.right; bottom: field.bottom }
                                    height: 2
                                    clip: true
                                    visible: Request.checking
                                    Rectangle {
                                        id: runner
                                        width: parent.width / 3
                                        height: parent.height
                                        radius: 1
                                        color: Theme.accentFill
                                        NumberAnimation on x {
                                            running: Request.checking
                                            from: -runner.width
                                            to: fieldRow.width
                                            duration: 1100 // motion: a progress bar's period, not a transition
                                            loops: Animation.Infinite
                                        }
                                    }
                                }
                            }

                            Text {
                                textFormat: Text.PlainText
                                width: parent.width
                                // The keyboard's real state (capslock.h).
                                visible: Request.capsLock && !Request.echo && field.activeFocus
                                text: qsTr("Caps Lock is on.")
                                color: Theme.caution
                                font.pixelSize: Theme.fontCaption
                            }
                            Text {
                                textFormat: Text.PlainText
                                objectName: "info"
                                width: parent.width
                                visible: text !== ""
                                text: Request.infoText
                                color: Theme.textSecondary
                                font.pixelSize: Theme.fontCaption
                                wrapMode: Text.Wrap
                            }
                            Text {
                                textFormat: Text.PlainText
                                objectName: "error"
                                width: parent.width
                                visible: text !== ""
                                text: Request.errorText
                                color: Theme.critical
                                font.pixelSize: Theme.fontCaption
                                wrapMode: Text.Wrap
                                Accessible.role: Accessible.AlertMessage
                            }
                        }
                    }
                }
            }

            // Yes and No, in the band at the bottom: always in view.
            Rectangle {
                id: footer
                anchors.bottom: parent.bottom
                width: parent.width
                height: 80
                color: Theme.dialogFooter
                bottomLeftRadius: Theme.radiusOverlay
                bottomRightRadius: Theme.radiusOverlay
                Row {
                    anchors { fill: parent; margins: 24 }
                    spacing: 8
                    AnswerButton {
                        request: field.item
                        width: (parent.width - 8) / 2
                        accent: true
                        text: qsTr("Yes")
                        usable: window.canAnswer
                        onAnswered: window.answer()
                    }
                    AnswerButton {
                        request: field.item
                        width: (parent.width - 8) / 2
                        text: qsTr("No")
                        onAnswered: Request.cancel()
                    }
                }
            }
        }
    }
}
