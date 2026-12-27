// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls
import Vela.Test
import "../qml"

// Card.qml: a clickable card (LinkCard: Personalization's Background,
// Colors, Themes...) is a button for the keyboard and screen readers too; a
// card that only holds controls is neither.
Item {
    id: root
    property var pages: ({ colors: { title: "Colors", icon: "preferences-desktop-color" } })
    property string visited
    function navigate(id) { visited = id }

    width: 700
    height: 400

    Column {
        width: parent.width
        spacing: 8
        PageLink {
            id: link
            destination: "colors"
            description: "Accent color, light or dark mode"
        }
        Card {
            id: plain
            title: "Task view"
            trailing: Switch { id: taskView }
        }
        Card {
            id: alignment
            title: "Alignment"
            trailing: Choice { id: position; model: ["Left", "Center"]; currentIndex: 1 }
        }
        Card {
            title: "Update channel"
            trailing: [
                Button { id: details; text: "Details" },
                Switch { id: beta; Accessible.name: "Beta updates" }
            ]
        }
        Card {
            id: volume
            title: "Volume"
            trailing: Row {
                spacing: 8
                Slider { id: wrappedSlider; width: 120; value: 0.5 }
                Text { text: "50" }
            }
        }
    }
    SignalSpy { id: clicks; target: link; signalName: "clicked" }

    TestCase {
        name: "Card"
        when: windowShown

        function button(card) {
            for (let i = 0; i < card.children.length; ++i) {
                if (card.children[i].focusPolicy !== undefined && card.children[i].Accessible.role === Accessible.Button) {
                    return card.children[i]
                }
            }
            return null
        }

        function init() {
            clicks.clear()
        }

        function test_link_follows_the_catalog() {
            const saved = root.pages
            try {
                root.pages = { colors: { title: "New title", icon: "preferences-desktop-color" } }
                compare(button(link).Accessible.name, "New title")
                compare(link.icon, root.pages.colors.icon)
                root.visited = ""
                mouseClick(link)
                compare(root.visited, "colors")
            } finally {
                root.pages = saved
            }
        }

        function test_a_clickable_card_works_with_the_keyboard() {
            const b = button(link)
            verify(b)
            compare(b.focusPolicy, Qt.TabFocus)
            b.forceActiveFocus(Qt.TabFocusReason)
            verify(b.visualFocus)
            keyClick(Qt.Key_Space)
            keyClick(Qt.Key_Return)
            keyClick(Qt.Key_Enter)
            compare(clicks.count, 3)
            mouseClick(link)
            compare(clicks.count, 4)
        }

        function test_screen_readers_hear_a_button_with_its_title() {
            const b = button(link)
            compare(b.Accessible.role, Accessible.Button)
            compare(b.Accessible.name, "Colors")
            compare(b.Accessible.description, "Accent color, light or dark mode")
            verify(!b.Accessible.ignored)
        }

        // What a screen reader hears on the control: the card's title, or it
        // says "On" without saying of what.
        function test_controls_take_the_cards_title() {
            compare(AccessibleProbe.state(taskView).name, "Task view")
            compare(AccessibleProbe.state(taskView).role, Accessible.CheckBox)
            compare(AccessibleProbe.state(position).name, "Alignment", "not its current value")
            alignment.title = "Allineamento"
            compare(AccessibleProbe.state(position).name, "Allineamento")
            alignment.title = "Alignment"
            compare(AccessibleProbe.state(wrappedSlider).name, "Volume")
            volume.title = "Output volume"
            compare(AccessibleProbe.state(wrappedSlider).name, "Output volume")
            volume.title = "Volume"
        }

        function test_controls_with_a_name_keep_it() {
            compare(AccessibleProbe.state(beta).name, "Beta updates")
            compare(AccessibleProbe.state(details).name, "Details")
        }

        // The names are there too for a screen reader started later.
        function test_the_title_survives_a_late_screen_reader() {
            AccessibleProbe.restart()
            compare(AccessibleProbe.state(taskView).name, "Task view")
            compare(AccessibleProbe.state(position).name, "Alignment")
            compare(AccessibleProbe.state(details).name, "Details")
        }

        function test_a_card_with_controls_is_no_button() {
            const b = button(plain)
            verify(b)
            verify(!b.enabled)
            compare(b.focusPolicy, Qt.NoFocus)
            verify(b.Accessible.ignored)
        }

        // A page can ask for the whole of a long title and description.
        Component {
            id: longCard
            Card {
                width: 260
                title: "Lock the screen when it turns off after a while"
                description: "One two three four five six seven eight nine ten eleven twelve thirteen fourteen fifteen sixteen seventeen eighteen nineteen twenty"
            }
        }
        function test_more_lines() {
            const card = createTemporaryObject(longCard, card0Parent())
            verify(card)
            const height = card.height
            card.titleLines = 2
            card.descriptionLines = 6
            tryVerify(() => card.height > height + 20)
        }
        function card0Parent() { return plain.parent }
    }
}
