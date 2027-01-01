// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtQuick.Effects

// Qt 6.7 and 6.8 have MultiEffect but no analytic RectangularShadow.
// Keep the solid shape off screen. Only its blurred alpha is visible.
// The mask can be coarse because even the smallest panel blur spans
// several samples. Keep the final clip and offset in window coordinates.
Item {
    id: shadow

    property real radius
    property real blur
    property vector2d offset
    property color color

    readonly property real step: blur >= 32 ? 4 : blur >= 12 ? 2 : 1

    Rectangle {
        id: mask
        width: shadow.width / shadow.step
        height: shadow.height / shadow.step
        radius: shadow.radius / shadow.step
        color: shadow.color
        visible: false
    }
    MultiEffect {
        x: shadow.offset.x
        y: shadow.offset.y
        width: mask.width
        height: mask.height
        transformOrigin: Item.TopLeft
        scale: shadow.step
        source: mask
        blurEnabled: true
        blurMax: 16
        blur: Math.min(1, shadow.blur / (shadow.step * blurMax))
    }
}
