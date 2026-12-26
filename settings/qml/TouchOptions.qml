// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// Keep a direct link and the navigation history valid while the last
// touchscreen is unplugged. Either page restores its controls on return.
Page {
    id: options
    readonly property var prefs: Prefs
    readonly property bool available: Catalog.hasTouchscreen

    Card {
        visible: !options.available
        icon: "input-touchscreen-symbolic"
        title: qsTr("No touchscreen")
        description: qsTr("Connect a touchscreen to change these settings.")
    }
}
