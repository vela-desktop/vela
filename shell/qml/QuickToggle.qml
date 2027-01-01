// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// The row expands the pointer target. Its switch owns all interactions.
ListItem {
    id: row
    required property string label
    required property string symbol
    required property bool checkedValue
    signal requested(bool value)
    height: 48
    outerGap: 16
    focusPolicy: Qt.NoFocus
    Accessible.ignored: true
    onClicked: toggle.requestToggle()
    Icon {
        x: 12
        anchors.verticalCenter: parent.verticalCenter
        name: row.symbol
        size: 18
    }
    Text {
        anchors { left: parent.left; leftMargin: 44; right: toggle.left; rightMargin: 8; verticalCenter: parent.verticalCenter }
        text: row.label
        textFormat: Text.PlainText
        elide: Text.ElideRight
        color: Theme.text
        font.pixelSize: Theme.fontBody
    }
    PreferenceSwitch {
        id: toggle
        value: row.checkedValue
        objectName: "compactSwitch"
        anchors { right: parent.right; rightMargin: 12; verticalCenter: parent.verticalCenter }
        showLabel: false
        Accessible.name: row.label
        onRequested: next => row.requested(next)
    }
}
