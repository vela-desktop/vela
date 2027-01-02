// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

Card {
    id: card
    property alias choiceName: control.objectName
    property alias usable: control.usable
    property alias model: control.model
    property alias currentIndex: control.currentIndex
    signal chosen(int index)

    trailing: Choice {
        id: control
        onChosen: index => card.chosen(index)
    }
}
