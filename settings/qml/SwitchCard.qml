// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// Keep the binding on the switch itself, so only a user toggle writes
// to the backend. A reply or a preference reload just updates checked.
Card {
    id: card
    property alias switchName: control.objectName
    property alias usable: control.enabled
    property alias checked: control.checked
    signal toggled()

    trailing: Switch {
        id: control
        onToggled: card.toggled()
    }
}
