// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls
import "dialogs.js" as Dialogs

// Dialog: the buttons it is given, Esc and Enter, a disabled accent button,
// closing without choosing, and its panel's PanelMotion: it fades out and
// hides, and a reopening during that keeps it (docs/visual-coherence.md
// §6.9). Content taller than the window scrolls under fixed buttons.
Item {
    id: root
    width: 800
    height: 600

    property bool valid: false

    Button { id: opener; text: "Open" }
    Button { id: fallback; text: "Fallback"; y: 80 }

    Dialog {
        id: dialog
        fallbackFocus: fallback
        title: "Title"
        text: "Text"
        buttons: [
            { text: "Save", accent: true, value: "save", enabled: root.valid },
            { text: "Cancel", value: "cancel" }
        ]
        Rectangle { id: extra; width: parent.width; height: 40 }
    }
    SignalSpy { id: chosen; target: dialog; signalName: "chosen" }

    Dialog {
        id: tall
        title: "Tall"
        Rectangle { id: tallContent; width: parent.width; height: 1000 }
    }

    Dialog {
        id: scrollDialog
        Column {
            width: parent.width
            Button { id: first; text: "First" }
            Item { height: 900; width: 1 }
            Button { id: last; text: "Last" }
        }
        buttons: [{ text: "OK", value: "ok", accent: true }]
    }

    Item {
        width: 364
        height: 384
        Dialog {
            id: narrow
            title: "Long actions"
            property bool italian: false
            buttons: [
                { text: italian ? "Sostituisci tutto" : "Replace every file", value: "all" },
                { text: italian ? "Conserva entrambi" : "Keep both copies", value: "both" },
                { text: italian ? "Ignora questo elemento" : "Skip this item", value: "skip" },
                { text: italian ? "Annulla" : "Cancel", value: "cancel", accent: true }
            ]
        }
    }

    TestCase {
        name: "Dialog"
        when: windowShown

        function init() {
            root.valid = false
            Dialogs.reset(dialog, () => dialog.close())
            tryCompare(dialog, "visible", false, 3000)
            chosen.clear()
        }

        function button(value) {
            return findChild(dialog, "button:" + value)
        }

        function test_narrow_labels_data() {
            return [{tag: "default", style: "default"}, {tag: "expressive", style: "expressive"}]
        }
        function test_narrow_labels(row) {
            narrow.styleVariant = row.style
            narrow.italian = false
            narrow.open()
            waitForEntrance(narrow)
            tryVerify(() => !findChild(narrow, "dialogBody").moving)
            const second = findChild(narrow, "button:both")
            second.forceActiveFocus(Qt.TabFocusReason)
            narrow.italian = true
            waitForRendering(narrow)
            tryVerify(() => findChild(narrow, "button:both").activeFocus)
            const footer = findChild(narrow, "footer")
            for (const id of ["all", "both", "skip", "cancel"]) {
                const action = findChild(narrow, "button:" + id)
                const label = findChild(action, "label")
                const corner = label.mapToItem(action, 0, 0)
                verify(corner.x >= 0 && corner.x + label.width <= action.width, action.text)
                const offset = action.mapToItem(footer, 0, 0)
                verify(offset.x >= 0 && offset.x + action.width <= footer.width, action.text)
                verify(offset.y >= 0 && offset.y + action.height <= footer.height, action.text)
            }
            keyClick(Qt.Key_Escape)
            tryCompare(narrow, "visible", false, 3000)
        }

        function test_modal_focus_and_reversal() {
            opener.forceActiveFocus()
            dialog.open()
            verify(dialog.current)
            keyClick(Qt.Key_Tab)
            verify(button("cancel").activeFocus)
            keyClick(Qt.Key_Tab)
            verify(button("cancel").activeFocus)
            keyClick(Qt.Key_Backtab, Qt.ShiftModifier)
            verify(button("cancel").activeFocus)
            dialog.close()
            verify(dialog.current)
            dialog.open()
            verify(dialog.current)
            dialog.close()
            tryCompare(dialog, "visible", false, 3000)
            verify(opener.activeFocus)
            dialog.open()
            opener.enabled = false
            dialog.close()
            tryCompare(dialog, "visible", false, 3000)
            verify(fallback.activeFocus)
            opener.enabled = true
        }

        function test_overlay_stack_does_not_restore_over_a_new_dialog() {
            opener.forceActiveFocus()
            dialog.open()
            dialog.close()
            scrollDialog.open()
            first.forceActiveFocus()
            tryCompare(dialog, "visible", false, 3000)
            verify(first.activeFocus)
            verify(scrollDialog.current)
            keyClick(Qt.Key_Tab)
            verify(last.activeFocus)
            const view = findChild(scrollDialog, "dialogBody")
            verify(view.contentY > 0)
            keyClick(Qt.Key_Backtab, Qt.ShiftModifier)
            verify(first.activeFocus)
            verify(view.contentY <= 24)
            scrollDialog.close()
            tryCompare(scrollDialog, "visible", false, 3000)
            verify(opener.activeFocus)
        }

        function test_order_matches_focus() {
            opener.forceActiveFocus()
            scrollDialog.open()
            first.forceActiveFocus()
            dialog.open()
            verify(dialog.current)
            verify(!scrollDialog.current)
            waitForEntrance(dialog)
            mouseClick(button("cancel"))
            tryCompare(dialog, "visible", false, 3000)
            verify(first.activeFocus)
            keyClick(Qt.Key_Escape)
            tryCompare(scrollDialog, "visible", false, 3000)
            verify(opener.activeFocus)
}

        // The panel grows in from 1.05. Wait for its final geometry before
        // clicking or measuring, even when only the opacity animates.
        function waitForEntrance(item) {
            const motion = Dialogs.panel(item)
            verify(motion !== undefined)
            tryCompare(motion, "moving", false, 3000)
            verify(motion.opened)
        }

        function test_content_and_buttons() {
            dialog.open()
            verify(extra.visible)
            compare(extra.width, 460 - 48)
            compare(button("save").text, "Save")
            compare(button("save").accent, !dialog.expressive)
            compare(button("cancel").subtle, dialog.expressive)
            verify(!button("save").enabled)
            verify(!button("cancel").accent)
            if (dialog.expressive) {
                compare(button("save").width, button("save").implicitWidth)
                compare(button("cancel").width, button("cancel").implicitWidth)
            } else {
                compare(button("save").width, button("cancel").width)
            }
            root.valid = true
            verify(button("save").enabled)
        }

        function test_escape_cancels_and_fades_out() {
            dialog.open()
            keyClick(Qt.Key_Escape)
            compare(chosen.count, 1)
            compare(chosen.signalArguments[0][0], "cancel")
            verify(dialog.closing)
            verify(dialog.visible, "still visible while it fades")
            tryCompare(dialog, "visible", false, 3000)
        }

        function test_enter_chooses_the_accent_button_only_when_usable() {
            dialog.open()
            keyClick(Qt.Key_Return)
            compare(chosen.count, 0)
            verify(!dialog.closing)
            root.valid = true
            keyClick(Qt.Key_Return)
            compare(chosen.count, 1)
            compare(chosen.signalArguments[0][0], "save")
        }

        function test_one_choice_per_opening() {
            root.valid = true
            dialog.open()
            keyClick(Qt.Key_Return)
            keyClick(Qt.Key_Return)
            keyClick(Qt.Key_Escape)
            verify(dialog.closing)
            dialog.close("save")
            compare(chosen.count, 1)
            compare(chosen.signalArguments[0][0], "save")
            tryCompare(dialog, "visible", false, 3000)
            dialog.open()
            keyClick(Qt.Key_Escape)
            compare(chosen.count, 2, "a new opening chooses again")
        }

        function test_a_click_chooses() {
            dialog.open()
            waitForEntrance(dialog)
            mouseClick(button("cancel"))
            compare(chosen.count, 1)
            compare(chosen.signalArguments[0][0], "cancel")
        }

        function test_close_without_a_value_does_not_choose() {
            dialog.open()
            dialog.close()
            tryCompare(dialog, "visible", false, 3000)
            compare(chosen.count, 0)
        }

        function test_reopened_while_closing_stays() {
            dialog.open()
            wait(Theme.normal)
            dialog.close("cancel")
            wait(Theme.normal / 3)
            dialog.open()
            verify(!dialog.closing)
            wait(Theme.normal * 2)
            verify(dialog.visible)
        }

        function test_taller_than_the_window_scrolls() {
            dialog.open()
            verify(!findChild(dialog, "dialogBody").interactive, "short content doesn't scroll")
            tall.open()
            waitForEntrance(tall)
            const body = findChild(tall, "dialogBody")
            const button = findChild(tall, "button:ok")
            const top = body.mapToItem(root, 0, 0).y
            const bottom = button.mapToItem(root, 0, button.height).y
            verify(top >= 24, "the panel starts at " + top)
            verify(bottom <= root.height - 24, "the button ends at " + bottom)
            verify(body.interactive)
            body.contentY = body.contentHeight - body.height
            const end = tallContent.mapToItem(root, 0, tallContent.height).y
            verify(end <= button.mapToItem(root, 0, 0).y, "the end of the content scrolls into view")
            tall.close()
            tryCompare(tall, "visible", false, 3000)
        }
    }
}
