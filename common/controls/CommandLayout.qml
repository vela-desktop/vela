// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

// Non-visual. Each width includes the space before its command. Reserve
// space for overflow only if requested or at least one command is hidden.
// Hosts choose whether placement moves real focus or a logical selection.
QtObject {
    id: layout
    required property real availableWidth
    required property list<string> commandIds
    required property real overflowWidth
    property list<real> widths: []
    property real itemWidth: 0
    property bool alwaysOverflow: false
    property string overflowId: "more"

    readonly property int shown: {
        let used = 0
        let fit = 0
        for (let i = 0; i < commandIds.length; ++i) {
            used += Math.max(0, widths[i] ?? itemWidth)
            if (used + overflowWidth <= availableWidth)
                fit = i + 1
        }
        return !alwaysOverflow && used <= availableWidth ? commandIds.length : fit
    }
    readonly property bool overflow: alwaysOverflow || shown < commandIds.length

    function direct(id: string): bool {
        const index = commandIds.indexOf(id)
        return index >= 0 && index < shown
    }

    // Preserve the ID, even while the launcher represents it. If the
    // command disappeared the host must choose a safe fallback.
    function placement(id: string): string {
        if (id === overflowId)
            return overflow ? overflowId : commandIds[shown - 1] ?? ""
        if (!commandIds.includes(id))
            return ""
        return direct(id) ? id : overflowId
    }
}
