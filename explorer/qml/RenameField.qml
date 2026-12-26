// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// Inline rename field (F2, Rename): selects the base name without the
// extension; Enter confirms, Esc cancels.
Rectangle {
    id: field
    property string path
    property string name
    property string initialText: ""
    property bool isDir: false
    property bool centered: false
    signal done(string newName)
    signal cancelled()

    height: input.contentHeight + 8
    radius: Theme.radius
    color: Theme.field
    border.width: 1
    border.color: Theme.accent

    function start() {
        const text = initialText !== "" ? initialText : name
        input.text = text
        input.forceActiveFocus()
        if (initialText !== "") {
            input.selectAll()
            return
        }
        const dot = name.lastIndexOf(".")
        if (!isDir && dot > 0) {
            input.select(0, dot)
        } else {
            input.selectAll()
        }
    }
    Component.onCompleted: start()

    TextInput {
        id: input
        anchors { fill: parent; leftMargin: 4; rightMargin: 4; topMargin: 4 }
        color: Theme.text
        selectionColor: Theme.accent
        selectedTextColor: Theme.selectedInk
        font.pixelSize: Theme.fontBody
        selectByMouse: true
        wrapMode: field.centered ? TextInput.WrapAnywhere : TextInput.NoWrap
        horizontalAlignment: field.centered ? TextInput.AlignHCenter : TextInput.AlignLeft
        clip: true
        Keys.onReturnPressed: field.done(text)
        Keys.onEnterPressed: field.done(text)
        Keys.onEscapePressed: field.cancelled()
        onActiveFocusChanged: if (!activeFocus && field.visible) field.done(text)
    }
}
