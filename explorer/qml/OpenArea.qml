// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// The second press may still become a hold or a flick. MouseArea may
// suppress clicked after a synthesized double click, so decide on release.
MouseArea {
    required property string itemKey
    // On Qt 6.7 a handler assigned directly to a property misses the
    // press. Use a child handler or the view's shared scroll handler.
    required property TouchPress touch
    property bool stopping: false
    property string pressedKey
    signal tapped(int button, int modifiers)
    signal activated()
    signal middleClicked()
    signal contextRequested(point position)
    hoverEnabled: true
    acceptedButtons: Qt.LeftButton | Qt.RightButton

    onPressed: mouse => {
        if (touch.touching)
            pressedKey = itemKey
        else
            touch.previousTap = null
    }
    onReleased: mouse => {
        if (!touch.touching || stopping || touch.moved || pressedKey !== itemKey || !contains(Qt.point(mouse.x, mouse.y)))
            return
        const held = touch.held()
        tapped(held ? Qt.RightButton : Qt.LeftButton, mouse.modifiers)
        if (touch.doubleTap(itemKey))
            activated()
        else if (held && (acceptedButtons & Qt.RightButton))
            contextRequested(mapToItem(null, mouse.x, mouse.y))
    }
    onDoubleClicked: mouse => {
        if (!touch.touching && mouse.button === Qt.LeftButton)
            activated()
    }
    onClicked: mouse => {
        if (mouse.button === Qt.RightButton)
            contextRequested(mapToItem(null, mouse.x, mouse.y))
        else if (mouse.button === Qt.MiddleButton)
            middleClicked()
    }
}
