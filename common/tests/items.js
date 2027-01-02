// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

.pragma library

// Walk visual children in tree order, including hidden items.
// A first match may be the starting item itself.
function find(item, matches) {
    if (matches(item))
        return item
    for (const child of item.children) {
        const match = find(child, matches)
        if (match)
            return match
    }
    return null
}

function matching(item, matches) {
    const found = []
    function visit(node) {
        if (matches(node))
            found.push(node)
        for (const child of node.children)
            visit(child)
    }
    visit(item)
    return found
}

function descendants(item, matches) {
    return matching(item, child => child !== item && matches(child))
}
