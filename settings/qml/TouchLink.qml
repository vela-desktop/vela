// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

LinkCard {
    property bool accessibility: false
    visible: Catalog.hasTouchscreen
    icon: "input-touchscreen-symbolic"
    title: accessibility ? qsTr("Touch") : qsTr("Touchscreen")
    description: accessibility ? qsTr("Press and hold, double tap, touch indicator")
                               : qsTr("Touchscreen and pen input, display, gestures")
    onClicked: root.navigate(accessibility ? "touch" : "touchscreen")
}
