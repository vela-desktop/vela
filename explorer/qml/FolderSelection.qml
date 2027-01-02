// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound

import QtQuick

// Navigation shared by Files and the picker. The host decides whether
// activation opens a document or returns it to a caller.
QtObject {
    id: selection
    required property var folder
    required property var view
    property string typed: ""
    readonly property Timer typedReset: Timer { interval: 900; onTriggered: selection.typed = "" }
    signal focusRequested()

    property string pendingSingle: ""
    function pressItem(row, button, modifiers) {
        pendingSingle = ""
        focusRequested()
        if (button === Qt.RightButton || button === Qt.MiddleButton) {
            if (!folder.isSelected(row)) folder.select(row)
            return
        }
        if (modifiers & Qt.ShiftModifier) {
            folder.extendSelection(row, (modifiers & Qt.ControlModifier) !== 0)
        } else if (modifiers & Qt.ControlModifier) {
            folder.toggle(row)
        } else if (!folder.isSelected(row)) {
            folder.select(row)
        } else {
            folder.currentIndex = row
            pendingSingle = folder.pathAt(row) // among several selected: on release only it stays (if not dragging)
        }
    }
    function releaseItem(row, button, modifiers) {
        if (pendingSingle && pendingSingle === folder.pathAt(row) && folder.isSelected(row)
                && button === Qt.LeftButton && !(modifiers & (Qt.ControlModifier | Qt.ShiftModifier))) {
            folder.select(row)
        }
        pendingSingle = ""
    }

    function moveTo(row, shift, ctrl) {
        if (row < 0 || row >= folder.count) return
        if (shift) folder.extendSelection(row, ctrl, true)
        else if (ctrl) folder.currentIndex = row
        else folder.select(row)
        if (view && view.ensureVisible) view.ensureVisible(row)
    }

    function navigation(event) {
        const ctrl = event.modifiers & Qt.ControlModifier
        const shift = event.modifiers & Qt.ShiftModifier
        const alt = event.modifiers & Qt.AltModifier
        if (event.key === Qt.Key_Home || event.key === Qt.Key_End) {
            const row = event.key === Qt.Key_Home ? 0 : folder.count - 1
            moveTo(row, shift, ctrl)
        }
        else if ([Qt.Key_Up, Qt.Key_Down, Qt.Key_Left, Qt.Key_Right, Qt.Key_PageUp, Qt.Key_PageDown].indexOf(event.key) >= 0) {
            if (folder.count === 0) return
            if (folder.currentIndex < 0) { moveTo(0, false, false); return }
            if (view && view.step) moveTo(view.step(event.key), shift, ctrl)
        }
        else if (event.text.length === 1 && event.text.charCodeAt(0) > 32 && !ctrl && !alt) {
            // Typing a name jumps to the matching item.
            typed += event.text
            typedReset.restart()
            const row = folder.find(typed, typed.length === 1 ? folder.currentIndex : folder.currentIndex - 1)
            if (row >= 0) moveTo(row, false, false)
        }
        else event.accepted = false
    }
}
