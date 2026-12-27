// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtQuick.Shapes
import Vela.Controls

// A notification's tile (NotificationPopups.qml): the app's icon and name,
// the summary, the body (links open), the app's actions, Close with the
// mouse over it. A click invokes the default action, or dismisses one
// without; a right click dismisses. It comes in from the right and, once
// `leaving`, goes back there: from then on it takes no input, and gone() says
// it is out.
// Expressive: on surface container high (Theme.popup) with large corners
// and no outline, a critical one outlined in error, the summary in the
// emphasis weight; it slides in on the default spatial curve.
Rectangle {
    id: toast

    required property int notificationId
    required property string appName
    required property string icon
    required property string summary
    required property string body
    required property var actions
    required property bool hasDefaultAction
    required property bool critical

    // A notification's own actions: the app's ("default" for a click on
    // it, or one of its buttons), its dismissal, a link in its body.
    signal invoked(string key, int contactId)
    signal dismissed()
    signal linkActivated(string link)

    property bool leaving: false
    signal gone()

    // A press can come before it leaves and its release after.
    function invoke(key, contactId) {
        if (!leaving)
            invoked(key, contactId)
    }
    function dismiss() {
        if (!leaving)
            dismissed()
    }
    function activateLink(link) {
        if (!leaving)
            linkActivated(link)
    }

    readonly property bool expressive: Theme.expressive
    objectName: "toast"
    height: content.implicitHeight + 28
    radius: expressive ? Theme.shapeLarge : Theme.radiusOverlay
    color: Theme.popup
    border.width: expressive && !critical ? 0 : 1
    border.color: critical ? (expressive ? Theme.error : Qt.rgba(1, 0.35, 0.35, 0.6)) : Theme.stroke

    // It comes in from the right, like on Windows.
    transform: Translate { id: slide; x: 60 * Theme.motion }
    opacity: 0
    Component.onCompleted: appear.start()
    ParallelAnimation {
        id: appear
        Spatial { target: slide; property: "x"; to: 0; speed: "default"; rest: Theme.slow }
        Eased { target: toast; property: "opacity"; to: 1 }
    }
    onLeavingChanged: {
        if (leaving) {
            appear.stop()
            restore.stop()
            exitSlide.to = slide.x + 60 * Theme.motion
            leave.start()
        }
    }
    ParallelAnimation {
        id: leave
        Eased { id: exitSlide; target: slide; property: "x" }
        // Linear: on the curve it would be gone after a third of the time
        // (docs/visual-coherence.md §6.4).
        NumberAnimation { target: toast; property: "opacity"; to: 0; duration: Theme.normal }
        onFinished: toast.gone()
    }

    // Claim a drag in either direction, including one starting on an
    // action. Only a completed swipe to the right dismisses the popup.
    DragHandler {
        target: null
        enabled: !toast.leaving
        acceptedDevices: PointerDevice.TouchScreen
        dragThreshold: Style.touchTolerance
        onActiveChanged: {
            if (active) {
                appear.stop()
                restore.stop()
                toast.opacity = 1
            }
        }
        onTranslationChanged: {
            if (active)
                slide.x = Math.max(0, activeTranslation.x)
        }
        // Qt can report UngrabExclusive after CancelGrabExclusive too.
        // The last update may still be queued when the finger lifts.
        property bool swiping: false
        onGrabChanged: (transition, point) => {
            if (transition === PointerDevice.GrabExclusive)
                swiping = true
            if (!swiping || toast.leaving || (transition !== PointerDevice.UngrabExclusive
                                              && transition !== PointerDevice.CancelGrabExclusive))
                return
            swiping = false
            const dx = point.scenePosition.x - point.scenePressPosition.x
            const dy = point.scenePosition.y - point.scenePressPosition.y
            if (transition === PointerDevice.UngrabExclusive && dx >= toast.width * 0.3 && dx > Math.abs(dy))
                toast.dismiss()
            else
                restore.restart()
        }
    }
    Eased { id: restore; target: slide; property: "x"; to: 0 }

    // A passive right-button handler on the entire tile also works
    // over nested action buttons and links, without stealing their
    // existing left clicks or hover handling.
    TapHandler {
        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad | PointerDevice.Stylus
        acceptedButtons: Qt.RightButton
        enabled: !toast.leaving
        onTapped: toast.dismiss()
    }

    MouseArea {
        anchors.fill: parent
        // Left click: invoke the app's default action, if any;
        // otherwise dismiss as before.
        onClicked: {
            if (bodyTouch.touching && bodyTouch.moved) return
            if (toast.hasDefaultAction) toast.invoke("default", bodyTouch.contactId)
            else toast.dismiss()
        }
    }

    TouchPress { id: bodyTouch }

    Column {
        id: content
        x: 14
        y: 14
        width: parent.width - 28
        spacing: 6

        // App: icon and name, small, as a header.
        Row {
            spacing: 8
            Icon {
                size: 16
                anchors.verticalCenter: parent.verticalCenter
                source: Theme.versionedIcon(toast.icon)
            }
            Text {
                anchors.verticalCenter: parent.verticalCenter
                text: toast.appName
                color: Theme.textSecondary
                font.pixelSize: Theme.fontCaption
            }
        }

        Text {
            width: parent.width - 20
            text: toast.summary
            textFormat: Text.PlainText // the spec's summary has no markup
            visible: text !== ""
            color: Theme.text
            font.pixelSize: Theme.fontBody
            font.weight: Theme.weightEmphasis
            wrapMode: Text.Wrap
            maximumLineCount: 2
            elide: Text.ElideRight
        }
        Text {
            width: parent.width
            text: toast.body
            visible: text !== ""
            color: Theme.textSecondary
            font.pixelSize: Theme.fontBody
            textFormat: Text.StyledText // <b>, <i>, <a> from the spec
            wrapMode: Text.Wrap
            maximumLineCount: 4
            elide: Text.ElideRight
            linkColor: Theme.accentFill
            onLinkActivated: link => toast.activateLink(link)
        }

        // The app's actions ("Reply", "Mark as read"...).
        Row {
            visible: toast.actions.length > 0
            topPadding: 4
            spacing: 8
            Repeater {
                model: toast.actions
                delegate: Button {
                    required property var modelData
                    implicitWidth: Math.max(80, implicitContentWidth + 24)
                    implicitHeight: 30
                    text: modelData.label
                    font.pixelSize: Theme.fontCaption
                    TouchPress { id: actionTouch }
                    onClicked: {
                        if (!actionTouch.touching || !actionTouch.moved)
                            toast.invoke(modelData.key, actionTouch.contactId)
                    }
                }
            }
        }
    }

    // Close: appears with the mouse over, at the top right. A touch on
    // this corner while the button is hidden is a tap on the notification.
    HoverHandler {
        id: pointerOver
        acceptedDevices: PointerDevice.Mouse | PointerDevice.TouchPad | PointerDevice.Stylus
    }
    Button {
        id: closeButton
        anchors { right: parent.right; top: parent.top; margins: 8 }
        width: 24
        height: 24
        padding: 0
        subtle: true
        opacity: pointerOver.hovered ? 1 : 0
        enabled: pointerOver.hovered
        Behavior on opacity { Eased { duration: Theme.fast } }
        Accessible.name: qsTr("Close")
        onClicked: toast.dismiss()
        contentItem: Item {
            Shape {
                anchors.centerIn: parent
                width: 10
                height: 10
                preferredRendererType: Shape.CurveRenderer
                ShapePath {
                    strokeColor: Theme.text
                    strokeWidth: 1.2
                    capStyle: ShapePath.RoundCap
                    startX: 0; startY: 0
                    PathLine { x: 10; y: 10 }
                    PathMove { x: 10; y: 0 }
                    PathLine { x: 0; y: 10 }
                }
            }
        }
    }

    // Above everything: a click on its way out reaches nothing.
    MouseArea {
        anchors.fill: parent
        visible: toast.leaving
        hoverEnabled: true
        acceptedButtons: Qt.AllButtons
        onWheel: {}
    }
}
