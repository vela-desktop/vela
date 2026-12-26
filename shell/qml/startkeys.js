// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Where a key takes Start's selection (docs/start-menu.md §8). The keyboard
// stays in the search field; the selection moves through the menu's parts,
// in Tab's order:
//
//   "search"    no item: the field itself
//   "pins"      the pinned apps, in rows of `columns`
//   "list"      All apps, one per row
//   "results"   the search results, one per row (instead of pins and list)
//   "footer"    the shortcuts beside Power (with "…" when some don't fit),
//               then Power, the last item
//
// `s` describes the menu: { part, index, pins, list, results, footer,
// columns, searching, page } (counts of items; `page` is how many rows a
// screen holds). next(s, key) returns the new { part, index }, or null when
// the key isn't the selection's (it stays with the text field).
.pragma library

function parts(s) {
    const out = ["search"]
    if (s.searching) {
        if (s.results > 0)
            out.push("results")
    } else {
        if (s.pins > 0)
            out.push("pins")
        if (s.list > 0)
            out.push("list")
    }
    if (s.footer > 0)
        out.push("footer")
    return out
}

function count(s, part) {
    return part === "search" ? 1 : (s[part] || 0)
}

// The first item of a part, or its last.
function first(part) {
    return { part: part, index: 0 }
}
function last(s, part) {
    return { part: part, index: Math.max(0, count(s, part) - 1) }
}

function neighbour(s, part, step) {
    const list = parts(s)
    const at = list.indexOf(part)
    const to = at + step
    return to >= 0 && to < list.length ? list[to] : null
}

// Tab's stops: every part, and Power on its own after the shortcuts.
function tab(s, forward) {
    const power = s.footer - 1
    const onPower = s.part === "footer" && s.index === power
    if (forward) {
        if (s.part === "footer" && !onPower)
            return { part: "footer", index: power }
        if (onPower)
            return first("search")
        const to = neighbour(s, s.part, 1)
        return to ? first(to) : first("search")
    }
    if (s.part === "footer" && onPower && power > 0)
        return { part: "footer", index: 0 }
    if (s.part === "search")
        return s.footer > 0 ? { part: "footer", index: power } : first("search")
    const to = neighbour(s, s.part, -1)
    return to ? (to === "footer" ? { part: "footer", index: power } : first(to)) : first("search")
}

// Up from a part's first row: the last row of the part above; for the pins,
// the column kept as far as the row allows.
function above(s, fromIndex) {
    const to = neighbour(s, s.part, -1)
    if (!to || to === "search")
        return first("search")
    if (to === "pins") {
        const rowStart = Math.floor((s.pins - 1) / s.columns) * s.columns
        return { part: "pins", index: Math.min(rowStart + (s.part === "footer" ? 0 : fromIndex % s.columns), s.pins - 1) }
    }
    return last(s, to)
}

function below(s, fromIndex) {
    const to = neighbour(s, s.part, 1)
    if (!to)
        return null
    return first(to)
}

function next(s, key) {
    const n = count(s, s.part)
    switch (key) {
    case "tab":
        return tab(s, true)
    case "backtab":
        return tab(s, false)
    case "home":
        return s.part === "search" ? null : first(s.part)
    case "end":
        return s.part === "search" ? null : last(s, s.part)
    case "pageup":
    case "pagedown": {
        const part = s.part === "search" ? (s.searching ? "results" : "list") : s.part
        if (part !== "list" && part !== "results")
            return null
        const step = Math.max(1, s.page || 1) * (key === "pagedown" ? 1 : -1)
        const from = s.part === part ? s.index : 0
        return { part: part, index: Math.max(0, Math.min(count(s, part) - 1, from + step)) }
    }
    }

    if (s.part === "search") {
        // Down (and, without text, right) starts the selection.
        if (key === "down" || key === "right") {
            const to = neighbour(s, "search", 1)
            return to ? first(to) : null
        }
        return null
    }

    if (s.part === "pins") {
        const c = s.columns
        if (key === "left" || key === "right")
            return { part: "pins", index: (s.index + (key === "right" ? 1 : n - 1)) % n }
        if (key === "up")
            return s.index >= c ? { part: "pins", index: s.index - c } : first("search")
        if (key === "down") {
            if (s.index + c < n)
                return { part: "pins", index: s.index + c }
            // A shorter last row: its last tile, else the part below.
            if (Math.floor(s.index / c) < Math.floor((n - 1) / c))
                return { part: "pins", index: n - 1 }
            return below(s, s.index)
        }
        return null
    }

    if (s.part === "list" || s.part === "results") {
        if (key === "up")
            return s.index > 0 ? { part: s.part, index: s.index - 1 } : above(s, 0)
        if (key === "down")
            return s.index < n - 1 ? { part: s.part, index: s.index + 1 } : below(s, s.index)
        return null // left and right stay with the text
    }

    if (s.part === "footer") {
        if (key === "left")
            return { part: "footer", index: Math.max(0, s.index - 1) }
        if (key === "right")
            return { part: "footer", index: Math.min(n - 1, s.index + 1) }
        if (key === "up")
            return above(s, s.index)
        return null
    }
    return null
}

// Alt+Shift+arrows on a pin (§6): the index it moves to, or -1.
function movedPin(index, pins, columns, key) {
    const to = key === "left" ? index - 1 : key === "right" ? index + 1
        : key === "up" ? index - columns : key === "down" ? index + columns : -1
    return to >= 0 && to < pins && to !== index ? to : -1
}
