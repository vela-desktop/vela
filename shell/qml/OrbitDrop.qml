// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

// Only ask for data on release. Ignore private offers and shell-internal
// moves. Never echo move/cut metadata to the receiving application.
DropArea {
    id: area

    // The Start button and previews open on a pause during a drag. They
    // never receive the data. Release over the actual destination instead.
    property bool spring: false
    property var relay: null
    signal openRequested()
    enabled: spring || (!!relay && relay.available)

    Timer {
        interval: 500
        running: area.spring && area.containsDrag && area.visible && area.enabled
        onTriggered: area.openRequested()
    }

    function accepts(drag) {
        if (!(drag.supportedActions & Qt.CopyAction)) return false
        const formats = drag.formats
        if (formats.includes("x-kde-passwordManagerHint") || formats.includes("x-special/gnome-copied-files")
            || formats.includes("application/x-vela-start-pin")) return false
        return formats.includes("text/uri-list") || formats.some(f => f.split(";")[0] === "text/plain")
    }
    onEntered: drag => {
        if (accepts(drag)) drag.accept(Qt.CopyAction)
        else drag.accepted = false
    }
    onPositionChanged: drag => drag.accept(Qt.CopyAction)
    onDropped: drop => {
        if (!spring && enabled && visible && accepts(drop)
                && (drop.formats.includes("text/uri-list") ? relay.holdFiles(drop.urls) : relay.holdText(drop.text))) {
            drop.accept(Qt.CopyAction)
        } else {
            drop.accepted = false
        }
    }
}
