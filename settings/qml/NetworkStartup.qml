// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQml

// Read cached devices immediately. Scan once when both the page and the
// initial NetworkManager snapshot are ready, in either order.
QtObject {
    required property var network
    required property var status
    property bool opened: false
    readonly property bool ready: opened && status.networkReady

    Component.onCompleted: {
        network.refresh()
        opened = true
    }
    onReadyChanged: {
        if (ready && status.wifiAvailable && status.wifiEnabled) {
            network.scan()
        }
    }
}
