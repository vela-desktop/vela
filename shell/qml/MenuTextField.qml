// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// A bare shell text field, for a frame of its own, with the Windows
// right-click menu (TextMenu).
TextInput {
    id: input
    property alias mapToScreen: menu.mapToScreen

    color: Theme.text
    selectionColor: Theme.accent
    selectedTextColor: Theme.selectedInk
    font.pixelSize: Theme.fontBody
    selectByMouse: true
    persistentSelection: true // the menu takes the keyboard: the selection must stay
    clip: true
    // Every key, before the text and its menu: whoever uses the field may
    // take it (event.accepted).
    signal keyPressed(var event)
    Keys.onPressed: event => {
        input.keyPressed(event)
        if (!event.accepted)
            menu.key(event)
    }

    TextMenu { id: menu; objectName: "textMenu" }
}
