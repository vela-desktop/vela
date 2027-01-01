// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

// The tooltip of an app's control, the only one of Vela's apps
// (docs/visual-coherence.md §6.14): `text` beside `target` once `hovered` has
// lasted a moment, until it ends or dismiss(). It is drawn in the window's
// content, over the rest, and always whole inside the window: under the
// control, above it where there is no room below, never past the sides.
//
// The taskbar's is a window of its own (shell/qml/TaskbarTooltip.qml).
// Expressive: M3's plain tooltip.
Rectangle {
    id: tip
    objectName: "tooltip"

    required property Item target
    property string text
    property bool hovered: false
    property bool expressive: Theme.expressive
    readonly property int gap: 6 // from the control
    readonly property int margin: 4 // from the window's edges
    property real widest: Infinity // longer text takes more lines

    function dismiss() {
        delay.stop()
        visible = false
    }
    function place() {
        const host = target.Window.window ? target.Window.window.contentItem : null
        if (!host) return false
        parent = host
        widest = host.width - 2 * margin
        const p = target.mapToItem(host, 0, 0)
        const below = p.y + target.height + gap
        const above = p.y - gap - height
        x = Math.max(margin, Math.min(host.width - width - margin, p.x + (target.width - width) / 2))
        // Over the control only in a window too short for both.
        y = Math.max(margin, Math.min(host.height - height - margin,
            below + height + margin <= host.height || above < margin ? below : above))
        return true
    }
    readonly property bool eligible: hovered && Navigation.hoverAllowed && text !== ""
    onEligibleChanged: {
        if (eligible) delay.restart()
        else dismiss()
    }

    visible: false
    Accessible.role: Accessible.ToolTip
    Accessible.name: text
    z: 1000
    width: label.width + 16
    height: label.height + 10
    radius: expressive ? Theme.shapeExtraSmall : Theme.radius
    color: expressive ? Theme.inverseSurface : Theme.flyout
    border.width: expressive ? 0 : 1
    border.color: Theme.stroke

    Text {
        id: label
        anchors.centerIn: parent
        width: Math.min(Math.ceil(implicitWidth), tip.widest - 16)
        text: tip.text
        wrapMode: Text.Wrap
        color: tip.expressive ? Theme.inverseSurfaceText : Theme.text
        font.pixelSize: Theme.fontCaption
    }
    Timer {
        id: delay
        interval: 600
        onTriggered: tip.visible = tip.eligible && tip.place()
    }
}
