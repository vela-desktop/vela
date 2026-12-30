// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

// Qt can still deliver a drop to a disabled target which accepted the
// drag before a question opened. Re-enable it only on a fresh enter.
DropArea {
    property bool interrupted: false
    readonly property bool receiving: containsDrag && !interrupted
    signal filesEntered(var drag)
    signal filesDropped(var drop)

    onEnabledChanged: if (!enabled) interrupted = true
    onVisibleChanged: if (!visible) interrupted = true
    onEntered: drag => {
        interrupted = !enabled || !visible || !drag.hasUrls
        if (interrupted)
            drag.accepted = false
        else
            filesEntered(drag)
    }
    onDropped: drop => {
        if (interrupted || !enabled || !visible)
            drop.accepted = false
        else
            filesDropped(drop)
    }
}
