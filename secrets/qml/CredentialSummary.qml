// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// The same identifying information in the details pane and the confirmation.
// Labels, accounts and services come from other applications.
Column {
    id: summary
    required property var entry
    spacing: 16

    Text {
        objectName: "entryName"
        width: parent.width
        text: summary.entry?.label || qsTr("Unnamed credential")
        textFormat: Text.PlainText
        wrapMode: Text.Wrap
        color: Theme.text
        font.pixelSize: Theme.fontSubtitle
        font.weight: Theme.weightEmphasis
    }

    component Attribute: Column {
        required property string heading
        required property string value
        visible: value !== ""
        width: parent.width
        spacing: 3
        Text {
            text: parent.heading
            font.pixelSize: Theme.fontCaption
            color: Theme.textSecondary
        }
        Text {
            width: parent.width
            text: parent.value
            textFormat: Text.PlainText
            wrapMode: Text.Wrap
            color: Theme.text
            font.pixelSize: Theme.fontBody
        }
    }

    Attribute {
        heading: qsTr("Account")
        value: summary.entry?.account || ""
    }
    Attribute {
        heading: qsTr("Service")
        value: summary.entry?.service || ""
    }
}
