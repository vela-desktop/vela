// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import "../qml"

TestCase {
    id: test
    name: "NetworkStartup"
    property bool networkReady: false
    property bool wifiAvailable: true
    property bool wifiEnabled: true
    property int refreshes: 0
    property int scans: 0
    function refresh() { ++refreshes }
    function scan() { ++scans }

    Component {
        id: startup
        NetworkStartup { network: test; status: test }
    }

    function test_firstScan_data() {
        return [
            { tag: "direct", ready: false, wifi: true },
            { tag: "navigation", ready: true, wifi: true },
            { tag: "disabled", ready: false, wifi: false }
        ]
    }

    function test_firstScan(data) {
        networkReady = data.ready
        wifiEnabled = data.wifi
        scans = refreshes = 0
        verify(createTemporaryObject(startup, test))
        compare(refreshes, 1)
        compare(scans, data.ready && data.wifi ? 1 : 0)
        networkReady = true
        compare(scans, data.wifi ? 1 : 0)
        wifiEnabled = false
        wifiEnabled = true
        compare(scans, data.wifi ? 1 : 0)
    }
}
