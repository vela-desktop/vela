// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls
import "../qml"

// The alphabet beside Start's "All apps" (Alphabet.qml, docs/start-menu.md
// §5.3): only the letters it is given, the list asked to follow the letter
// under the pointer, kept by a click, put back when the pointer leaves
// without one; the wave swells the letters near the pointer, and stays
// still with reduced motion.
Item {
    width: 200
    height: 300

    Alphabet {
        id: alphabet
        x: 150
        y: 0
        width: 24
        height: 300
        letters: [
            { letter: "#", row: 0, isNew: false },
            { letter: "A", row: 2, isNew: false },
            { letter: "K", row: 5, isNew: true },
            { letter: "Z", row: 9, isNew: false }
        ]
    }
    SignalSpy { id: requested; target: alphabet; signalName: "rowRequested" }
    SignalSpy { id: released; target: alphabet; signalName: "released" }

    TestCase {
        name: "Alphabet"
        when: windowShown

        function letterItems() {
            const column = findChild(alphabet, "alphabetLetters")
            const out = []
            for (let i = 0; i < column.children.length; ++i) {
                const text = findChild(column.children[i], "alphabetLetter")
                if (text)
                    out.push(text)
            }
            return out
        }

        function init() {
            mouseMove(parent, 10, 10) // away from it
            requested.clear()
            released.clear()
        }

        function test_only_the_letters_given() {
            const letters = letterItems()
            compare(letters.length, 4)
            compare(letters.map(l => l.text), ["#", "A", "K", "Z"])
        }

        function test_a_new_app_marks_its_letter() {
            const dots = []
            const column = findChild(alphabet, "alphabetLetters")
            for (let i = 0; i < column.children.length; ++i) {
                const dot = findChild(column.children[i], "alphabetNew")
                if (dot)
                    dots.push(dot.visible)
            }
            compare(dots, [false, false, true, false])
        }

        function test_hovering_follows_and_leaving_goes_back() {
            const step = alphabet.step
            const top = (alphabet.height - step * 4) / 2
            mouseMove(alphabet, 12, top + step * 1.5) // A
            compare(requested.count, 1)
            compare(requested.signalArguments[0][0], 2)
            mouseMove(alphabet, 12, top + step * 2.5) // K
            compare(requested.count, 2)
            compare(requested.signalArguments[1][0], 5)
            mouseMove(parent, 10, 10)
            compare(released.count, 1, "no click: the list goes back")
        }

        function test_a_click_keeps_the_place() {
            const step = alphabet.step
            const top = (alphabet.height - step * 4) / 2
            mouseMove(alphabet, 12, top + step * 3.5)
            mouseClick(alphabet, 12, top + step * 3.5)
            verify(requested.count >= 1)
            compare(requested.signalArguments[requested.count - 1][0], 9)
            mouseMove(parent, 10, 10)
            compare(released.count, 0)
        }

        function test_the_wave_swells_near_the_pointer_unless_motion_is_reduced() {
            const step = alphabet.step
            const top = (alphabet.height - step * 4) / 2
            mouseMove(alphabet, 12, top + step * 1.5) // A
            const letters = letterItems()
            if (Theme.motion > 0) {
                verify(letters[1].scale > 1.5, "the letter under the pointer swells the most")
                verify(letters[0].scale > 1 && letters[0].scale < letters[1].scale)
                verify(letters[3].scale < letters[2].scale && letters[2].scale < letters[1].scale,
                       "smaller further from the pointer")
            } else {
                for (const l of letters)
                    compare(l.scale, 1)
            }
            compare(letters[1].color, Theme.accent, "the letter under the pointer is marked")
        }
    }
}
