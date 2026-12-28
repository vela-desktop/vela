// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// Show the current drag position in a description if needed, but only
// write the rounded value on release, a key press or a wheel notch.
Card {
    id: card
    property alias sliderWidth: control.width
    property alias from: control.from
    property alias to: control.to
    property alias stepSize: control.stepSize
    property alias value: control.value
    readonly property int reading: Math.round(control.pressed ? control.valueAt(control.position) : control.value)
    signal released(int value)

    trailing: Slider {
        id: control
        width: 220
        from: 1
        to: 20
        stepSize: 1
        live: false
        onReleased: value => card.released(Math.round(value))
    }
}
