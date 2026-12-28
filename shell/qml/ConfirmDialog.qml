// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// A question before an action that can't be undone (such as emptying the
// Recycle Bin), like Windows confirmation dialogs. Opened with
// Menus.confirm(); Enter confirms, Esc gives up.
// Expressive: M3's basic dialog, as Vela.Controls' Dialog: extra large
// corners, the headline in headline small, the supporting text in on
// surface variant, 24 around, "Yes" a tonal button at the trailing edge and
// "No" a text button before it. 200 high, Vela's choice for the larger
// headline.
ShellDialog {
    id: root
    readonly property bool expressive: Theme.expressive
    readonly property int panelHeight: expressive ? 200 : 170
    dialogPanel: panel
    dialogWidth: 420
    dialogHeight: root.panelHeight
    onOutside: root.answer(false)
    onDismissed: {
        if (root.pendingReview) Qt.callLater(root.showReview)
    }

    property string title
    property string text
    property string yesText: qsTr("Yes")
    property var action: null
    property var pendingReview: null

    Connections {
        target: Menus
        function onConfirmRequested(title, text, yesText, action, screen) {
            root.ask(title, text, yesText, action, screen)
        }
        function onReviewRequested(title, text, yesText, action, screen) {
            root.review(title, text, yesText, action, screen)
        }
    }

    // Only the Recycle Bin report can wait. Never queue a destructive
    // action for a later Enter. All reports open the same remaining items.
    function review(heading, message, accept, callback, display) {
        pendingReview = () => ask(heading, message, accept, callback, display)
        showReview()
    }

    function showReview() {
        if (action || !pendingReview) return
        const show = pendingReview
        pendingReview = null
        show()
    }

    function ask(heading, message, accept, callback, display) {
        // A late worker reply cannot change the action that owns Enter.
        // A fast failure can ask for review during the exit animation.
        // Only a question still waiting for its answer owns the dialog.
        if (action || !callback) return
        Shell.placeOnScreen(root, display || Shell.primaryScreen)
        title = heading
        text = message
        yesText = accept || qsTr("Yes")
        action = callback
        root.present()
    }

    function answer(yes) {
        if (!action) return
        const run = yes ? action : null
        root.dismiss()
        action = null
        if (run) {
            Qt.callLater(run)
        }
    }

    onActiveChanged: {
        if (!active && root.opened) {
            answer(false)
        }
    }

    OverlaySurface {
        id: panel
        objectName: "confirmPanel"
        expressive: root.expressive
        focus: true
        Keys.onEscapePressed: root.answer(false)
        Keys.onReturnPressed: event => { if (!event.isAutoRepeat) root.answer(true) }
        Keys.onEnterPressed: event => { if (!event.isAutoRepeat) root.answer(true) }

        Text {
            id: titleText
            objectName: "confirmTitle"
            x: 24
            y: root.expressive ? 24 : 20
            width: root.expressive ? parent.width - 48 : implicitWidth
            textFormat: Text.PlainText
            text: root.title
            color: Theme.text
            font.pixelSize: root.expressive ? Math.round(Theme.fontBody * 24 / 14) : Theme.fontBody + 2
            font.weight: root.expressive ? Font.Normal : Font.DemiBold
            elide: root.expressive ? Text.ElideRight : Text.ElideNone
        }
        BodyText {
            objectName: "confirmText"
            x: 24
            // M3: 16 between the headline and the body.
            y: root.expressive ? titleText.y + titleText.height + 16 : 52
            width: parent.width - 48
            textFormat: Text.PlainText
            text: root.text
            color: root.expressive ? Theme.textSecondary : Theme.text
            wrapMode: Text.Wrap
        }

        Row {
            anchors { right: parent.right; bottom: parent.bottom; margins: root.expressive ? 24 : 20 }
            spacing: 8
            // Expressive: "Yes" closest to the trailing edge.
            layoutDirection: root.expressive ? Qt.RightToLeft : Qt.LeftToRight

            AnswerButton {
                request: root.action
                objectName: "confirmYes"
                text: root.yesText
                accent: !root.expressive
                onAnswered: root.answer(true)
            }
            AnswerButton {
                request: root.action
                objectName: "confirmNo"
                text: qsTr("No")
                subtle: root.expressive
                onAnswered: root.answer(false)
            }
        }
    }
}
