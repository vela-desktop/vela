// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import "../qml"

Item {
    ConfirmDialog { id: prompt }

    TestCase {
        name: "DesktopConfirmation"
        when: windowShown

        function test_review_while_another_action_is_pending_data() {
            return [{ tag: "yes", yes: true }, { tag: "no", yes: false }]
        }

        function test_review_while_another_action_is_pending(row) {
            let answers = []
            prompt.ask("Delete", "Second request", "Delete", () => answers.push("delete"), "first")
            prompt.review("Failure", "Check items", "Review", () => answers.push("review"), "second")
            compare(prompt.title, "Delete")
            compare(Shell.placed[Shell.placed.length - 1], "first")
            prompt.answer(row.yes)
            prompt.answer(true)
            tryCompare(prompt, "title", "Failure")
            verify(prompt.visible)
            compare(Shell.placed[Shell.placed.length - 1], "second")
            compare(answers, row.yes ? ["delete"] : [])
            prompt.answer(true)
            tryVerify(() => !prompt.visible)
            compare(answers, row.yes ? ["delete", "review"] : ["review"])
        }

        function test_review_after_immediate_failure() {
            let answers = []
            prompt.ask("Delete", "First", "Delete", () => {
                answers.push("first")
                prompt.ask("Review", "Check items", "Review", () => answers.push("review"), "second")
            }, "first")
            prompt.answer(true)
            tryCompare(prompt, "title", "Review")
            verify(prompt.visible)
            compare(answers, ["first"])
            prompt.answer(true)
            tryVerify(() => !prompt.visible)
            tryVerify(() => answers.length === 2)
            compare(answers, ["first", "review"])
        }

        function test_late_question_cannot_replace_the_current_action() {
            let answers = []
            prompt.ask("Review", "Earlier result", "Review", () => answers.push("first"), "first")
            verify(prompt.visible)
            prompt.ask("Delete", "Second result", "Delete", () => answers.push("second"), "second")
            compare(prompt.title, "Review")
            compare(prompt.text, "Earlier result")
            compare(Shell.placed[Shell.placed.length - 1], "first")
            prompt.answer(true)
            prompt.answer(true)
            tryVerify(() => !prompt.visible)
            compare(answers, ["first"])
            prompt.ask("Delete", "Third result", "Delete", () => answers.push("third"), "third")
            verify(prompt.visible)
            compare(prompt.title, "Delete")
            prompt.answer(false)
            tryVerify(() => !prompt.visible)
            compare(answers, ["first"])
        }
    }
}
