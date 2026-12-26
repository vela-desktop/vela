// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtQuick.Templates as T
import Vela.Controls

// What a control of Settings opens over the page (Choice's list, the "..."
// menu, the cursor size's explanation): its look, and its place
// (docs/visual-coherence.md §6.14). Under the control it is declared in, or
// above it where the window has no room below, and always inside the window.
// Closed by a click elsewhere or Esc.
T.Popup {
    id: flyout
    modal: true
    dim: false
    property bool expressive: Theme.controlsVariant === "expressive"
    property real gap: 2 // from the control

    // Where the control is, asked again at every opening: the page may have
    // scrolled. The window can change height while it is open.
    property real controlTop: 0
    readonly property real windowHeight: T.Overlay.overlay ? T.Overlay.overlay.height : Infinity
    readonly property real controlHeight: parent ? parent.height : 0
    readonly property real roomAbove: controlTop - gap - margins
    readonly property real roomBelow: windowHeight - controlTop - controlHeight - gap - margins
    // The most it can be tall without covering the control, for a list that
    // scrolls. What can't be shorter covers it rather than leave the window.
    readonly property real room: Math.max(roomAbove, roomBelow)
    property OverlayScope input: OverlayScope { owner: flyout.parent; fallback: flyout.parent }
    onAboutToShow: {
        if (parent && T.Overlay.overlay)
            controlTop = parent.mapToItem(T.Overlay.overlay, 0, 0).y
        input.enter()
    }
    onClosed: input.leave()
    Connections {
        target: flyout.input.route
        enabled: flyout.input.current
        function onTabRequested(forward) {
            flyout.close()
        }
    }

    y: height <= roomBelow || roomAbove < roomBelow ? controlHeight + gap : -height - gap
    margins: 8
    padding: 4
    implicitWidth: implicitContentWidth + leftPadding + rightPadding
    implicitHeight: implicitContentHeight + topPadding + bottomPadding

    background: Rectangle {
        color: Theme.flyout
        radius: Theme.radiusOverlay
        border.width: flyout.expressive ? 0 : 1
        border.color: Qt.rgba(0, 0, 0, 0.4)
    }
    enter: Transition { NumberAnimation { property: "opacity"; from: 0; to: 1; duration: Theme.fast } }
}
