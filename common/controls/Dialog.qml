// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound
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
    readonly property var overlayReturnPath: inputScope.returnPath
    property int opening: 0
    property Item keyRecorder: null
    readonly property Item recording: current && keyRecorder?.activeFocus ? keyRecorder : null
    onRecordingChanged: inputScope.route?.setRecorder(dialog, recording)
    signal chosen(string value)
    signal dismissed()

    OverlayScope { id: inputScope; owner: dialog }
    Accessible.role: Accessible.Dialog
    Accessible.name: title
    Accessible.description: text

    anchors.fill: parent
    visible: false
    z: inputScope.layer

    function open() {
        ++opening
        inputScope.enter()
        visible = true
        scroller.contentY = 0
        actionView.contentY = 0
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
        if (!current || closing)
            return
        const view = inputScope.contains(item, body) ? scroller
            : inputScope.contains(item, actions) ? actionView : null
        if (!view)
            return
        const bounds = item.mapToItem(view.contentItem, 0, 0, item.width, item.height)
        const top = Math.min(bounds.y - 4, Math.max(view.contentY, bounds.y + bounds.height + 4 - view.height))
        view.contentY = Math.max(0, Math.min(top, view.contentHeight - view.height))
    }
    function afterLayout() {
        if (current)
            reveal(Window.activeFocusItem)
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
        const accent = dialog.buttons.find(b => b.accent)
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
        width: Math.max(0, Math.min(dialog.dialogWidth, dialog.width - 48))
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
            objectName: "dialogPanel"
            // A flyout owns the route through its opener. Disabling that
            // opener would dismiss the flyout on the very same press.
            enabled: dialog.current || inputScope.contains(inputScope.route?.overlay, panel)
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
                onHeightChanged: if (dialog.current) Qt.callLater(dialog.afterLayout)
                onContentHeightChanged: if (dialog.current) Qt.callLater(dialog.afterLayout)
                clip: contentHeight > height
                interactive: contentHeight > height
                boundsBehavior: Flickable.StopAtBounds
                WheelScroll {}
                C.ScrollBar.vertical: C.ScrollBar {
                    policy: scroller.interactive ? C.ScrollBar.AsNeeded : C.ScrollBar.AlwaysOff
                }

                Column {
                    id: body
                    onPositioningComplete: if (dialog.current) Qt.callLater(dialog.afterLayout)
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
                // Keep one row where labels fit. Even a small window
                // leaves room to reach the body and every action.
                readonly property real paddingTop: dialog.expressive ? 0 : 24
                height: Math.min(Math.max(0, dialog.height - 132), actionView.contentHeight)
                color: dialog.expressive ? "transparent" : Theme.dialogFooter
                bottomLeftRadius: Theme.radiusOverlay - 1
                bottomRightRadius: Theme.radiusOverlay - 1
                Flickable {
                    id: actionView
                    anchors.fill: parent
                    contentHeight: actions.height + footer.paddingTop + 24
                    clip: interactive
                    interactive: contentHeight > height
                    boundsBehavior: Flickable.StopAtBounds
                    onHeightChanged: if (dialog.current) Qt.callLater(dialog.afterLayout)
                    WheelScroll {}
                    Flow {
                        id: actions
                        x: 24
                        y: footer.paddingTop
                        width: Math.max(0, actionView.width - 48)
                        spacing: 8
                        layoutDirection: dialog.expressive ? Qt.RightToLeft : Qt.LeftToRight
                        onPositioningComplete: if (dialog.current) Qt.callLater(dialog.afterLayout)
                        readonly property int columns: {
                            let widest = 1
                            for (let i = 0; i < choices.count; ++i)
                                widest = Math.max(widest, choices.itemAt(i)?.implicitWidth ?? 0)
                            return Math.max(1, Math.min(choices.count, Math.floor((width + spacing) / (widest + spacing))))
                        }
                        Repeater {
                            id: choices
                            // Do not destroy the focused button on retranslation.
                            model: dialog.buttons.length
                            delegate: AnswerButton {
                                required property int index
                                readonly property var choice: dialog.buttons[index] ?? { text: "", value: "", enabled: false }
                                request: dialog.opening + ":" + choice.value
                                objectName: "button:" + choice.value
                                styleVariant: dialog.styleVariant
                                width: dialog.expressive ? Math.min(implicitWidth, actions.width)
                                    : (actions.width - actions.spacing * (actions.columns - 1)) / actions.columns
                                text: choice.text
                                accent: !dialog.expressive && choice.accent === true
                                subtle: dialog.expressive && choice.accent !== true
                                usable: dialog.usable(choice)
                                onAnswered: {
                                    if (dialog.current && !dialog.closing)
                                        dialog.close(choice.value)
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
