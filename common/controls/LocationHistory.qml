// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

// One history per navigation owner. Call visit after accepting a route.
// A commit updates the list and cursor together. A fresh route after
// Back discards the old forward branch, a refresh does not.
QtObject {
    property string initial
    property var state: initial ? { items: [initial], index: 0 } : { items: [], index: -1 }
    readonly property string current: state.items[state.index] ?? ""
    // Asynchronous visitors can try these destinations first, then
    // commit back() or forward() only if opening the location succeeds.
    readonly property string previous: state.items[state.index - 1] ?? ""
    readonly property string next: state.items[state.index + 1] ?? ""
    readonly property bool canGoBack: state.index > 0
    readonly property bool canGoForward: state.index + 1 < state.items.length
    signal revisited(string key)

    function visit(key: string) {
        if (!key || key === current)
            return
        const next = state.items.slice(0, state.index + 1)
        next.push(key)
        state = { items: next, index: next.length - 1 }
    }
    function back() {
        if (canGoBack) {
            state = { items: state.items, index: state.index - 1 }
            revisited(current)
        }
    }
    function forward() {
        if (canGoForward) {
            state = { items: state.items, index: state.index + 1 }
            revisited(current)
        }
    }
}
