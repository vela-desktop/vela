// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// The button acts independently of the card's own navigation.
Card {
    id: card
    property alias buttonName: control.objectName
    property alias buttonText: control.text
    property alias usable: control.enabled
    signal triggered()

    trailing: Button {
        id: control
        onClicked: card.triggered()
    }
}
