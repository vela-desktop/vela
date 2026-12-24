// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls
import "../qml"

// The alphabet beside Start's "All apps" (Alphabet.qml, docs/start-menu.md
// §5.3): only the letters it is given; hovering chooses nothing, a press
// chooses the letter under it and a drag each letter it passes; a click on
// the chosen one lets go only when asked; the wheel steps between letters
// once one is chosen, else scrolls the list; the wave swells the
// letters near the pointer, and stays still with reduced motion.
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
            { letter: "#", isNew: false },
            { letter: "A", isNew: false },
            { letter: "K", isNew: true },
            { letter: "Z", isNew: false }
        ]
        // As Start does: what's chosen comes back as `current`.
        onChosen: letter => current = letter
    }
    SignalSpy { id: chosen; target: alphabet; signalName: "chosen" }
    // The list beside it, as in Start.
    Flickable {
        id: list
        width: 150
        height: 300
        contentHeight: 3000
        WheelScroll { area: alphabet }
    }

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
        function pills() {
            const column = findChild(alphabet, "alphabetLetters")
            const out = []
            for (let i = 0; i < column.children.length; ++i) {
                const pill = findChild(column.children[i], "alphabetPill")
                if (pill)
                    out.push(pill)
            }
            return out
        }
        // The middle of the letter at `index`.
        function at(index) {
            const step = alphabet.step
            return (alphabet.height - step * 4) / 2 + step * (index + 0.5)
        }

        function init() {
            mouseMove(parent, 10, 10) // away from it
            alphabet.current = ""
            alphabet.clickAgain = true
            alphabet.wheelSteps = true
            chosen.clear()
            list.cancelFlick()
            list.contentY = 0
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

        function test_hovering_chooses_nothing_but_shows_a_pill() {
            mouseMove(alphabet, 12, at(1)) // A
            mouseMove(alphabet, 12, at(2)) // K
            compare(chosen.count, 0)
            compare(pills().map(p => p.visible), [false, false, true, false])
            mouseMove(parent, 10, 10)
            compare(pills().map(p => p.visible), [false, false, false, false])
        }

        function test_a_press_chooses_and_a_drag_chooses_as_it_goes() {
            mousePress(alphabet, 12, at(1))
            compare(chosen.count, 1)
            compare(chosen.signalArguments[0][0], "A")
            mouseMove(alphabet, 12, at(2))
            mouseMove(alphabet, 12, at(3))
            mouseRelease(alphabet, 12, at(3))
            compare(chosen.count, 3)
            compare(chosen.signalArguments[2][0], "Z")
            compare(alphabet.current, "Z")
            compare(pills()[3].visible, true, "the letter chosen keeps its pill")
            compare(pills()[3].color, Theme.accentFill)
        }

        function test_a_click_on_the_chosen_letter_lets_go_when_asked() {
            mouseClick(alphabet, 12, at(2))
            compare(alphabet.current, "K")
            mouseClick(alphabet, 12, at(2))
            compare(alphabet.current, "")
            compare(chosen.signalArguments[1][0], "")
            alphabet.clickAgain = false
            mouseClick(alphabet, 12, at(2))
            mouseClick(alphabet, 12, at(2))
            compare(alphabet.current, "K", "not asked: a second click keeps it")
            // A drag that starts on it chooses the others, never lets go.
            alphabet.clickAgain = true
            mousePress(alphabet, 12, at(2))
            mouseMove(alphabet, 12, at(1))
            mouseRelease(alphabet, 12, at(1))
            compare(alphabet.current, "A")
        }

        function test_the_wheel_steps_once_a_letter_is_chosen() {
            mouseWheel(alphabet, 12, at(1), 0, -120)
            compare(chosen.count, 0, "nothing chosen: the list scrolls")
            tryCompare(list, "contentY", 72)
            alphabet.current = "A"
            mouseWheel(alphabet, 12, at(1), 0, -120) // down: the next
            compare(alphabet.current, "K")
            // A touchpad's small moves add up, three notches' worth a
            // letter.
            for (let i = 0; i < 5; ++i)
                mouseWheel(alphabet, 12, at(1), 0, 60)
            compare(alphabet.current, "K")
            mouseWheel(alphabet, 12, at(1), 0, 60)
            compare(alphabet.current, "A")
            mouseWheel(alphabet, 12, at(1), 0, 120)
            mouseWheel(alphabet, 12, at(1), 0, 120)
            compare(alphabet.current, "#", "no further than the first")
            alphabet.wheelSteps = false
            mouseWheel(alphabet, 12, at(1), 0, -120)
            compare(alphabet.current, "#")
            tryCompare(list, "contentY", 144)
        }

        function test_stepping_from_none_and_at_the_ends() {
            alphabet.stepLetter(1)
            compare(alphabet.current, "#")
            alphabet.current = ""
            alphabet.stepLetter(-1)
            compare(alphabet.current, "Z")
            chosen.clear()
            alphabet.stepLetter(1)
            compare(chosen.count, 0)
        }

        function test_the_wave_swells_near_the_pointer_unless_motion_is_reduced() {
            mouseMove(alphabet, 12, at(1)) // A
            const letters = letterItems()
            // The letter and its pill swell together, in their parent.
            const scales = letters.map(l => l.parent.scale)
            if (Theme.motion > 0) {
                verify(scales[1] > 1.5, "the letter under the pointer swells the most")
                verify(scales[0] > 1 && scales[0] < scales[1])
                verify(scales[3] < scales[2] && scales[2] < scales[1], "smaller further from the pointer")
            } else {
                for (const s of scales)
                    compare(s, 1)
            }
            compare(letters[1].color, Theme.accent, "the letter under the pointer is marked")
        }
    }
}
