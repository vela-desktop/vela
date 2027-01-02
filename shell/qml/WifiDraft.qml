// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

// The network rows are rebuilt on every scan. Keep just the open
// network's draft across refreshes and discard it at a request boundary.
QtObject {
    required property var networks
    required property bool available
    required property string retry
    property string ssid
    property string value
    signal resetting()

    function select(name) {
        clearAnswer()
        ssid = name
    }
    function clearAnswer() {
        resetting()
        value = ""
    }
    function take(name) {
        if (!name || name !== ssid)
            return ""
        const answer = value
        clearAnswer()
        return answer
    }
    function needsKey(network) {
        return network.secure && !network.active && (!network.known || retry === network.ssid)
    }
    function check() {
        if (!ssid)
            return
        const current = networks.find(network => network.ssid === ssid)
        if (!available || !current)
            select("")
        else if (!needsKey(current))
            clearAnswer()
    }
    onNetworksChanged: check()
    onAvailableChanged: check()
    onRetryChanged: check()
}
