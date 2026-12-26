// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtQuick.Controls.Basic as C

// The Windows 11 dialog inside a window (ContentDialog): above the content,
// which darkens; title, text, any content (the default property) and up to
// four buttons in a band at the bottom (`buttons`: [{text, accent, value,
// enabled}]). `chosen(value)` with the pressed one; Esc chooses "cancel",
// Enter the accent button. It grows in from 1.05 and fades out (PanelMotion);
// close() without a value closes it without choosing. One choice per
// opening: once it leaves, nothing chooses again. Taller than the window
// allows (24 above and below), the body scrolls and the buttons stay.
//
// Expressive (M3's basic dialog): extra large corners (28), the headline in
// headline small, 24 around and between the text and the actions, no
// footer band: the actions at the trailing edge, the accent one a tonal
// button closest to it, the others text buttons.
Item {
    id: dialog
    property string styleVariant: Theme.controlsVariant
    readonly property bool expressive: styleVariant === "expressive"
    property string title
    property string text
    property var buttons: [{ text: qsTr("OK"), accent: true, value: "ok" }]
    property int dialogWidth: 460
    default property alias content: extra.data
    readonly property bool closing: motion.closing
    property alias fallbackFocus: inputScope.fallback
    readonly property bool current: inputScope.current
    signal chosen(string value)
    signal dismissed()

    OverlayScope { id: inputScope; owner: dialog }
    Accessible.role: Accessible.Dialog
    Accessible.name: title
    Accessible.description: text

    anchors.fill: parent
    visible: false
    z: 1000

    function open() {
        inputScope.enter()
        visible = true
        scroller.contentY = 0
        motion.open()
        panel.forceActiveFocus()
    }
    function close(value) {
        if (!motion.opened)
            return
        motion.close()
        if (value !== undefined)
            chosen(value)
    }
    // Cycle only over the visible tab stops inside this dialog. A newly
    // focused editor can be below the fold of a long confirmation.
    function step(forward) {
        if (!current || closing)
            return
        const first = Window.activeFocusItem || panel
        let next = first
        let windowStart = null
        do {
            next = next.nextItemInFocusChain(forward)
            if (!next || next === windowStart)
                break
            if (!windowStart)
                windowStart = next
            if (motion.inside(next) && next.activeFocusOnTab && next.enabled && next.visible) {
                next.forceActiveFocus(forward ? Qt.TabFocusReason : Qt.BacktabFocusReason)
                return
            }
        } while (next !== first)
        panel.forceActiveFocus()
    }

    function reveal(item) {
        if (!current || closing || !inputScope.contains(item, body))
            return
        const bounds = item.mapToItem(body, 0, 0, item.width, item.height)
        const top = Math.min(bounds.y, Math.max(scroller.contentY, bounds.y + bounds.height - scroller.height))
        scroller.contentY = Math.max(0, Math.min(top, scroller.contentHeight - scroller.height))
    }
    Connections {
        target: dialog.Window.window
        function onActiveFocusItemChanged() { dialog.reveal(dialog.Window.activeFocusItem) }
    }
    Connections {
        target: inputScope.route
        enabled: dialog.current
        function onTabRequested(forward) { dialog.step(forward) }
    }

    // What Enter does: the accent button, if it can be pressed.
    function accept() {
        const accent = buttons.find(b => b.accent)
        if (accent && usable(accent))
            close(accent.value)
    }
    function usable(button) {
        return button.enabled === undefined || button.enabled
    }

    Rectangle {
        anchors.fill: parent
        color: Theme.smoke
        opacity: motion.opacity
        // The content below can't be touched.
        MouseArea { anchors.fill: parent; hoverEnabled: true; acceptedButtons: Qt.AllButtons; onWheel: {} }
    }

    PanelMotion {
        id: motion
        anchors.centerIn: parent
        width: Math.min(dialog.dialogWidth, dialog.width - 48)
        height: panel.height
        scaleFrom: 1.05
        duration: Theme.normal
        onClosed: {
            dialog.visible = false
            inputScope.leave()
            dialog.dismissed()
        }

        Shadow {
            target: panel
            depth: Theme.shadow.dialog
            radius: panel.radius
        }

        Rectangle {
            id: panel
            width: parent.width
            height: scroller.height + footer.height
            radius: dialog.expressive ? Theme.shapeExtraLarge : Theme.radiusOverlay
            color: Theme.dialog
            border.width: dialog.expressive ? 0 : 1
            border.color: Theme.dialogStroke
            Keys.onEscapePressed: event => { if (!event.isAutoRepeat) dialog.close("cancel") }
            Keys.onReturnPressed: event => { if (!event.isAutoRepeat) dialog.accept() }
            Keys.onEnterPressed: event => { if (!event.isAutoRepeat) dialog.accept() }

            Flickable {
                id: scroller
                objectName: "dialogBody"
                width: parent.width
                height: Math.min(body.height, Math.max(0, dialog.height - 48 - footer.height))
                contentWidth: width
                contentHeight: body.height
                clip: contentHeight > height
                interactive: contentHeight > height
                boundsBehavior: Flickable.StopAtBounds
                WheelScroll {}
                C.ScrollBar.vertical: C.ScrollBar {
                    policy: scroller.interactive ? C.ScrollBar.AsNeeded : C.ScrollBar.AlwaysOff
                }

                Column {
                    id: body
                    x: 24
                    width: scroller.width - 48
                    topPadding: 24
                    bottomPadding: 24
                    // M3: 16 between the headline and the body.
                    spacing: dialog.expressive ? 16 : 12
                    Text {
                        objectName: "title"
                        width: parent.width
                        textFormat: Text.PlainText
                        text: dialog.title
                        visible: text !== ""
                        color: Theme.dialogInk
                        // M3's headline small: 24 (Regular) where the body is
                        // 14, scaled with a theme's body size.
                        font.pixelSize: dialog.expressive ? Math.round(Theme.fontBody * 24 / 14) : Theme.fontSubtitle
                        font.weight: dialog.expressive ? Font.Normal : Font.DemiBold
                        wrapMode: Text.Wrap
                    }
                    Text {
                        objectName: "text"
                        width: parent.width
                        textFormat: Text.PlainText
                        text: dialog.text
                        visible: text !== ""
                        // M3: the supporting text in on surface variant.
                        color: dialog.expressive ? Theme.dialogDetail : Theme.dialogInk
                        font.pixelSize: Theme.fontBody
                        wrapMode: Text.Wrap
                    }
                    Item {
                        id: extra
                        width: parent.width
                        height: childrenRect.height
                        visible: children.length > 0
                    }
                }
            }
            Rectangle {
                id: footer
                objectName: "footer"
                anchors { left: parent.left; right: parent.right; bottom: parent.bottom; margins: dialog.expressive ? 0 : 1 }
                // Expressive: the buttons (40) and the 24 below them; the
                // body's bottom padding is the 24 above.
                height: dialog.expressive ? 64 : 80
                color: dialog.expressive ? "transparent" : Theme.dialogFooter
                bottomLeftRadius: Theme.radiusOverlay - 1
                bottomRightRadius: Theme.radiusOverlay - 1
                Row {
                    anchors { fill: parent; margins: 24; topMargin: dialog.expressive ? 0 : 24 }
                    spacing: 8
                    // Expressive: from the trailing edge, so the first button
                    // (the accent one, where Fluent puts it first) is closest
                    // to it.
                    layoutDirection: dialog.expressive ? Qt.RightToLeft : Qt.LeftToRight
                    Repeater {
                        model: dialog.buttons
                        delegate: Button {
                            required property var modelData
                            objectName: "button:" + modelData.value
                            styleVariant: dialog.styleVariant
                            width: dialog.expressive ? implicitWidth : (parent.width - 8 * (dialog.buttons.length - 1)) / dialog.buttons.length
                            text: modelData.text
                            accent: !dialog.expressive && modelData.accent === true
                            // Expressive: the accent action tonal, the others
                            // text buttons (M3's dialog actions).
                            subtle: dialog.expressive && modelData.accent !== true
                            usable: dialog.usable(modelData)
                            onClicked: if (dialog.current && !dialog.closing && enabled) dialog.close(modelData.value)
                        }
                    }
                }
            }
        }
    }
}
