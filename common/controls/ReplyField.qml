// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound
import QtQuick

// A short-lived answer. Use reset() at each question boundary, even
// when the user has already erased the reply. An empty TextInput can
// still have pending composition or a non-empty undo history.
Loader {
    id: reply
    required property string question
    property string placeholderText
    property string editorName
    property bool readOnly: false
    property int maximumLength: 32767
    property var validator: null
    property int plainHints: Qt.ImhNone
    readonly property TextBox editor: item as TextBox
    readonly property int length: editor?.length ?? 0
    readonly property bool composing: editor?.inputMethodComposing ?? false
    signal accepted()

    function answer() {
        return editor?.text ?? ""
    }

    function reset(concealed = true) {
        if (editor) {
            editor.discardInput()
            editor.enabled = false
        }
        active = false
        sourceComponent = concealed ? hidden : plain
        active = true
    }
    function takeFocus() {
        editor?.forceActiveFocus(Qt.OtherFocusReason)
    }

    component Editor: TextBox {
        objectName: reply.editorName
        placeholderText: reply.placeholderText
        readOnly: reply.readOnly
        maximumLength: reply.maximumLength
        validator: reply.validator
        focus: true
        // Some Qt versions mask Name along with Value on passwords.
        Accessible.name: reply.question
        Accessible.description: password ? reply.question : ""
        Keys.onPressed: event => {
            if (event.isAutoRepeat && (event.key === Qt.Key_Return || event.key === Qt.Key_Enter))
                event.accepted = true
        }
        onAccepted: if (enabled && !readOnly && !inputMethodComposing && reply.item === this) reply.accepted()
    }
    // Never rebind echoMode on the retired editor, even while deferred
    // destruction still keeps the object alive.
    // A replacement can get focus as it is created. Set its echo mode
    // before Qt Virtual Keyboard queries it, without evaluating a binding
    // that updates the input method again during that first query.
    Component { id: hidden; Editor { password: true; echoMode: TextInput.Password } }
    Component { id: plain; Editor { password: false; inputMethodHints: reply.plainHints } }
    sourceComponent: hidden
}
