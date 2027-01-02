// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// The Windows right-click menu (Undo, Cut, Copy, Paste, Delete, Select all)
// of the text field it is in: a right click on it, or the Menu key and
// Shift+F10 the field passes on with `Keys.onPressed: event => menu.key(event)`.
MouseArea {
    id: menu
    readonly property Item input: parent
    // From field to output coordinates: every shell window knows where it is.
    property var mapToScreen: (x, y) => input.mapToItem(null, x, y)

    anchors.fill: parent
    acceptedButtons: Qt.RightButton
    cursorShape: Qt.IBeamCursor

    // A queued action may outlive a selection, a composition, or even
    // the field itself. Keep a revision instead of copying its text.
    property int revision: 0
    Connections {
        target: menu.input
        function onTextChanged() { ++menu.revision }
        function onSelectionStartChanged() { ++menu.revision }
        function onSelectionEndChanged() { ++menu.revision }
        function onEchoModeChanged() { ++menu.revision }
        function onReadOnlyChanged() { ++menu.revision }
        function onInputMethodComposingChanged() { ++menu.revision }
        function onVisibleChanged() { ++menu.revision }
        function onEnabledChanged() { ++menu.revision }
    }
    function entries() {
        const owner = menu
        const editor = input
        const at = revision
        const selected = editor.selectionStart !== editor.selectionEnd
        const editable = !editor.readOnly
        const plain = editor.echoMode === TextInput.Normal
        function command(key, icon, shortcut, label, available, run) {
            function ready() {
                return !!owner && !!editor && owner.input === editor && owner.revision === at
                    && editor.visible && editor.enabled && !editor.inputMethodComposing && available()
            }
            return {
                commandId: key, icon,
                get text() { return label() },
                get shortcut() { return shortcut() },
                get enabled() { return ready() },
                action: () => { if (ready()) run() }
            }
        }
        // Keep the existing translation context when moving the actions
        // next to the input that owns them.
        return [
            command("undo", "edit-undo", () => "Ctrl+Z", () => qsTranslate("Menus", "&Undo"),
                    () => plain && editable && editor.canUndo, () => editor.undo()),
            { separator: true },
            command("cut", "edit-cut", () => "Ctrl+X", () => qsTranslate("Menus", "Cu&t"),
                    () => plain && editable && selected, () => editor.cut()),
            command("copy", "edit-copy", () => "Ctrl+C", () => qsTranslate("Menus", "&Copy"),
                    () => plain && selected, () => editor.copy()),
            command("paste", "edit-paste", () => "Ctrl+V", () => qsTranslate("Menus", "&Paste"),
                    () => editable && editor.canPaste, () => editor.paste()),
            command("delete", "edit-delete", () => qsTranslate("Menus", "Del"), () => qsTranslate("Menus", "&Delete"),
                    () => editable && selected, () => editor.remove(editor.selectionStart, editor.selectionEnd)),
            { separator: true },
            command("all", "edit-select-all", () => "Ctrl+A", () => qsTranslate("Menus", "Select &all"),
                    () => editor.length > 0, () => editor.selectAll())
        ]
    }

    function open(x, y, keyboard) {
        const p = mapToScreen(x, y)
        Menus.open(entries(), p.x, p.y, { keyboard: keyboard })
    }
    function key(event) {
        if (event.key === Qt.Key_Menu || (event.key === Qt.Key_F10 && (event.modifiers & Qt.ShiftModifier))) {
            const r = input.cursorRectangle
            open(r.x, r.y + r.height, true)
            event.accepted = true
        }
    }

    onPressed: mouse => {
        input.forceActiveFocus()
        open(mouse.x, mouse.y, false)
    }
}
