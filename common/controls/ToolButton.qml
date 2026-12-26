// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtQuick.Templates as T

// Command bar or address bar button: no background until hovered; an icon
// (`icon.name`), optional text, an arrow if it opens a menu; `checked` (a pane
// or a view that is on) rests on the hover color. Built on QtQuick.Templates:
// a click, Space or Enter activate it; Tab gives it focus and a ring while a
// click keeps keyboard focus with the view. Its color fades between states.
//
// Expressive: M3's extra small buttons (32 high: the icon button with 6 on
// each side, with text 16), round, state layers of on surface variant (M3's
// standard icon button), the pressed shape (small, 8) and, `checked`, a
// square (medium, 12) secondary container (Vela's selected look), the
// corners morphing on the fast spatial curve; the label in Medium; the
// tooltip M3's plain one.
T.ToolButton {
    id: button
    property alias usable: button.enabled
    property string styleVariant: Theme.controlsVariant
    readonly property bool expressive: styleVariant === "expressive"
    readonly property real stateLayer: down ? Theme.statePressed : hovered ? Theme.stateHover : 0
    property bool menu: false // with the little arrow: opens a menu
    // In the corner of a rounder shape (a tab): its radius and how far
    // inside it the button is, for Theme.nested.
    property real outerRadius: 0
    property real outerGap: 0
    property string tooltip

    implicitWidth: implicitContentWidth + leftPadding + rightPadding
    implicitHeight: 32
    leftPadding: expressive ? (text !== "" ? 16 : 6) : text !== "" ? 10 : 8
    rightPadding: leftPadding
    spacing: 8
    focusPolicy: Qt.TabFocus
    hoverEnabled: true
    opacity: enabled ? 1 : 0.4
    icon.width: Theme.iconSmall
    icon.height: Theme.iconSmall
    Accessible.name: text !== "" ? text : tooltip

    function activate(event) {
        if (event.isAutoRepeat || !enabled)
            return
        if (action)
            action.trigger(button)
        else
            clicked()
    }
    Keys.onReturnPressed: event => activate(event)
    Keys.onEnterPressed: event => activate(event)
    onClicked: tip.dismiss()

    background: Fill {
        radius: !button.expressive ? Theme.nested(button.outerRadius, button.outerGap, Theme.radius)
            : button.down ? Theme.shapeSmall
            : button.checked ? Theme.shapeMedium
            : height / 2
        color: button.expressive
            ? (button.checked ? Theme.mix(Theme.secondaryContainer, Theme.secondaryContainerText, button.stateLayer)
                              : Qt.rgba(Theme.surfaceVariantText.r, Theme.surfaceVariantText.g, Theme.surfaceVariantText.b, button.stateLayer))
            : button.down ? Theme.subtlePressed : button.hovered || button.checked ? Theme.subtleHover : Theme.subtleRest
        Behavior on radius {
            enabled: button.expressive && Theme.motion > 0
            Spatial { speed: "fast"; rest: Theme.fast }
        }
        FocusRing { visible: button.visualFocus; expressive: button.expressive }
    }

    contentItem: Item {
        implicitWidth: content.implicitWidth
        implicitHeight: content.implicitHeight
        Row {
            id: content
            anchors.centerIn: parent
            spacing: button.spacing
            Icon {
                visible: name !== ""
                anchors.verticalCenter: parent.verticalCenter
                name: button.icon.name
                size: button.icon.width
            }
            Text {
                visible: button.text !== ""
                anchors.verticalCenter: parent.verticalCenter
                text: button.text
                textFormat: Text.PlainText
                color: button.expressive && button.checked ? Theme.secondaryContainerText : Theme.text
                font.pixelSize: Theme.fontBody
                font.weight: button.expressive ? Font.Medium : Font.Normal
            }
            Chevron {
                visible: button.menu
                anchors.verticalCenter: parent.verticalCenter
                down: true
                color: Theme.textSecondary
            }
        }
    }

    HoverTip {
        id: tip
        target: button
        text: button.tooltip
        hovered: button.hovered
        expressive: button.expressive
    }
}
