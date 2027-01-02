// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound
import QtQuick
import Vela.Controls

Example {
    id: page
    guide: qsTr("Edit any field. F7 enlarges the text and F8 switches language while the dialog is open.")
    focusHint: qsTr("Enter opens the form. Tab cycles through the fields and actions. Escape returns to the opener.")
    start: opener
    property alias dialog: form
    Button {
        id: opener
        objectName: "open"
        text: qsTr("Edit itinerary")
        onClicked: {
            forceActiveFocus(Qt.TabFocusReason)
            form.open()
        }
    }
    Repeater {
        model: 50
        RoleText {
            required property int index
            text: qsTr("Day %1").arg(index + 1)
            role: RoleText.Label
        }
    }
    overlays: Dialog {
        id: form
        fallbackFocus: opener
        title: qsTr("Edit itinerary")
        text: qsTr("These stops are sample data. Your changes stay in this example.")
        buttons: [
            { text: qsTr("Cancel"), value: "cancel" },
            { text: qsTr("Apply"), value: "apply", accent: true }
        ]
        onChosen: choice => page.record(choice === "apply" ? qsTr("Applied") : qsTr("Cancelled"))
        Column {
            width: parent.width
            spacing: 12
            Repeater {
                model: 14
                TextBox {
                    required property int index
                    objectName: "stop:" + index
                    width: parent.width
                    Accessible.name: placeholderText
                    placeholderText: qsTr("Stop %1").arg(index + 1)
                }
            }
        }
    }
}
