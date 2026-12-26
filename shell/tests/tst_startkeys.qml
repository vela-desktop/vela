// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import "../qml/startkeys.js" as Keys

// Start's keyboard (startkeys.js, docs/start-menu.md §8), row by row: the
// arrows through the pins, the list and the results, Tab through the parts
// with Power its own stop, the footer's left and right, Home and End, Page
// Up and Down, and moving a pin with Alt+Shift.
TestCase {
    name: "StartKeys"

    // Eight pins in rows of six, 20 apps, two shortcuts and Power.
    function menu(part, index, extra) {
        const s = { part: part, index: index, pins: 8, list: 20, results: 0, footer: 3, columns: 6, searching: false, page: 5 }
        for (const k in extra)
            s[k] = extra[k]
        return s
    }
    function go(s, key) {
        const to = Keys.next(s, key)
        return to === null ? null : [to.part, to.index]
    }

    function test_down_from_the_search_starts_the_selection() {
        compare(go(menu("search", 0), "down"), ["pins", 0])
        compare(go(menu("search", 0, { pins: 0 }), "down"), ["list", 0])
        compare(go(menu("search", 0, { searching: true, results: 4 }), "down"), ["results", 0])
        compare(go(menu("search", 0), "up"), null, "up stays with the text")
        compare(go(menu("search", 0), "home"), null, "Home moves the cursor")
    }

    function test_arrows_through_the_pins() {
        compare(go(menu("pins", 7), "right"), ["pins", 0], "round the row")
        compare(go(menu("pins", 0), "left"), ["pins", 7])
        compare(go(menu("pins", 1), "down"), ["pins", 7], "a shorter last row: its last tile")
        compare(go(menu("pins", 7), "down"), ["list", 0])
        compare(go(menu("pins", 6), "up"), ["pins", 0])
        compare(go(menu("pins", 3), "up"), ["search", 0], "up from the first row: the search")
    }

    function test_up_and_down_through_the_list() {
        compare(go(menu("list", 3), "down"), ["list", 4])
        compare(go(menu("list", 3), "up"), ["list", 2])
        compare(go(menu("list", 0), "up"), ["pins", 6], "the pins' last row")
        compare(go(menu("list", 0, { pins: 0 }), "up"), ["search", 0])
        compare(go(menu("list", 19), "down"), ["footer", 0], "down from the last row: the footer")
        compare(go(menu("list", 3), "left"), null, "left and right stay with the text")
    }

    function test_results() {
        const s = { searching: true, results: 4 }
        compare(go(menu("results", 0, s), "up"), ["search", 0])
        compare(go(menu("results", 3, s), "down"), ["footer", 0])
        compare(go(menu("footer", 0, s), "up"), ["results", 3])
    }

    function test_the_footer() {
        compare(go(menu("footer", 0), "right"), ["footer", 1])
        compare(go(menu("footer", 2), "right"), ["footer", 2], "Power is the last")
        compare(go(menu("footer", 1), "left"), ["footer", 0])
        compare(go(menu("footer", 2), "up"), ["list", 19])
        compare(go(menu("footer", 2), "down"), null)
    }

    function test_tab_goes_through_the_parts() {
        compare(go(menu("search", 0), "tab"), ["pins", 0])
        compare(go(menu("pins", 4), "tab"), ["list", 0])
        compare(go(menu("list", 7), "tab"), ["footer", 0], "the shortcuts")
        compare(go(menu("footer", 1), "tab"), ["footer", 2], "then Power")
        compare(go(menu("footer", 2), "tab"), ["search", 0], "and round")
        compare(go(menu("search", 0), "backtab"), ["footer", 2])
        compare(go(menu("footer", 2), "backtab"), ["footer", 0])
        compare(go(menu("footer", 0), "backtab"), ["list", 0])
        compare(go(menu("pins", 2), "backtab"), ["search", 0])
        compare(go(menu("search", 0, { footer: 1 }), "backtab"), ["footer", 0], "Power alone")
        compare(go(menu("footer", 0, { footer: 1 }), "backtab"), ["list", 0])
    }

    function test_home_end_and_pages() {
        compare(go(menu("list", 7), "home"), ["list", 0])
        compare(go(menu("list", 7), "end"), ["list", 19])
        compare(go(menu("pins", 3), "end"), ["pins", 7])
        compare(go(menu("list", 7), "pagedown"), ["list", 12])
        compare(go(menu("list", 17), "pagedown"), ["list", 19])
        compare(go(menu("list", 2), "pageup"), ["list", 0])
        compare(go(menu("search", 0), "pagedown"), ["list", 5])
        compare(go(menu("footer", 0), "pagedown"), null)
    }

    function test_moving_a_pin() {
        compare(Keys.movedPin(3, 8, 6, "right"), 4)
        compare(Keys.movedPin(0, 8, 6, "left"), -1)
        compare(Keys.movedPin(1, 8, 6, "down"), 7)
        compare(Keys.movedPin(3, 8, 6, "down"), -1)
        compare(Keys.movedPin(7, 8, 6, "up"), 1)
    }
}
