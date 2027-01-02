// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

// A folder tile rejects a drag of itself. Check again at drop because
// a view can reuse the tile while the pointer stays over it.
DropArea {
    required property var operations
    required property string destination
    property string excludeUrl

    anchors.fill: parent
    onEntered: drag => {
        if (!drag.hasUrls || (excludeUrl && drag.urls.some(u => u.toString() === excludeUrl)))
            drag.accepted = false
    }
    onDropped: drop => {
        const urls = drop.urls.map(u => u.toString())
        if (excludeUrl && urls.includes(excludeUrl)) return
        const act = operations.dropActionFromModifiers()
        operations.drop(urls, destination, act)
        drop.accept(act === 1 ? Qt.CopyAction : Qt.MoveAction)
    }
}
