// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound
import QtQuick
import Vela.Controls

Loader {
    id: key
    required property WifiDraft draft
    required property string ssid
    required property string prompt
    required property var screenPoint
    required property bool requested
    readonly property int length: (item as TextInput)?.length ?? 0
    readonly property bool composing: (item as TextInput)?.inputMethodComposing ?? false
    signal accepted()
    active: requested && draft.available && ssid !== "" && draft.ssid === ssid
    focus: active

    sourceComponent: MenuTextField {
        id: field
        verticalAlignment: TextInput.AlignVCenter
        echoMode: TextInput.Password
        passwordMaskDelay: 0
        InputPrivacy.concealed: true
        inputMethodHints: Qt.ImhHiddenText | Qt.ImhSensitiveData | Qt.ImhNoPredictiveText
        Accessible.name: key.prompt
        Accessible.description: key.prompt
        Component.onCompleted: text = key.draft.value
        mapToScreen: (x, y) => key.screenPoint(field, x, y)
        onTextEdited: {
            if (enabled && key.item === field && key.active)
                key.draft.value = text
        }
        onAccepted: {
            if (enabled && key.item === field && key.active && !inputMethodComposing)
                key.accepted()
        }
        onKeyPressed: event => {
            if (event.isAutoRepeat && (event.key === Qt.Key_Return || event.key === Qt.Key_Enter))
                event.accepted = true
        }
        Connections {
            target: key.draft
            function onResetting() {
                if (field.activeFocus && field.inputMethodComposing)
                    Qt.inputMethod.reset()
                field.text = ""
                if (field.inputMethodComposing)
                    field.clear()
            }
        }
    }
}
