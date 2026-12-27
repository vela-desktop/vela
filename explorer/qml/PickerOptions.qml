// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later


pragma ComponentBehavior: Bound

import QtQuick
import Vela.Controls

// The application controls the labels and choices, never the action
// handlers. Pass only indexes back to the broker that knows their IDs.
Dialog {
    id: options
    required property var controller
    required property QtObject activeOverlay
    readonly property var request: controller.options
    title: qsTr("Options")
    buttons: [{ text: qsTr("Done"), accent: true, value: "done" }]

    Column {
        enabled: !options.closing
        width: parent.width
        spacing: 16
        Repeater {
            model: options.request.choices
            delegate: Column {
                id: row
                required property int index
                required property var modelData
                width: parent.width
                spacing: 6
                RoleText {
                    id: caption
                    width: parent.width
                    text: row.modelData.label
                }
                Switch {
                    objectName: "toggleOption:" + row.index
                    enabled: options.current
                    visible: row.modelData.toggle
                    checked: row.modelData.initial === 1
                    Accessible.name: caption.text
                    onToggled: options.controller.answer(row.index, checked ? 1 : 0)
                }
                Choice {
                    id: choice
                    objectName: "choiceOption:" + row.index
                    enabled: options.current || options.activeOverlay === choice
                    visible: !row.modelData.toggle
                    width: parent.width
                    model: row.modelData.items
                    currentIndex: row.modelData.initial
                    Accessible.name: caption.text
                    onChosen: option => options.controller.answer(row.index, option)
                }
            }
        }
        Column {
            width: parent.width
            spacing: 4
            visible: options.request.method === "SaveFiles"
            RoleText { text: qsTr("Files to save"); role: RoleText.Label }
            RoleText {
                width: parent.width
                text: options.request.names.join("\n")
            }
        }
    }
}
