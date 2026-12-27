// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

// Keep the connector, including an unplugged one, when output management
// publishes a new list. Only a choice by the user changes vela.conf.
TouchChoice {
    required property var outputs
    required property string connector
    saved: connector

    readonly property var displays: outputs.filter(o => o.enabled)
    readonly property bool relevant: displays.length > 1 || connector !== ""
    model: {
        const options = [{ code: "", text: qsTr("Not set") }]
        for (const display of displays) {
            const label = display.description && display.description !== display.name
                ? qsTr("%1 (%2)").arg(display.name).arg(display.description) : display.name
            options.push({ code: display.name, text: label })
        }
        if (!options.some(o => o.code === connector))
            options.push({ code: connector, text: qsTr("%1 (not available)").arg(connector) })
        return options
    }
}
