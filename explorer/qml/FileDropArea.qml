// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

// Qt can still deliver a drop to a disabled target which accepted the
// drag before a question opened. Re-enable it only on a fresh enter.
DropArea {
    // A tab uses enter only, to switch to it while dragging.
    property var operations: null
    property bool interrupted: false
    readonly property bool receiving: containsDrag && !interrupted
    signal filesEntered(var drag)
    property var transfer: null // (urls, action) -> whether the request was accepted

    onEnabledChanged: if (!enabled) interrupted = true
    onVisibleChanged: if (!visible) interrupted = true
    onEntered: drag => {
        interrupted = !enabled || !visible || !drag.hasUrls || !(drag.supportedActions & (Qt.CopyAction | Qt.MoveAction))
        if (interrupted)
            drag.accepted = false
        else
            filesEntered(drag)
    }
    onDropped: drop => {
        if (interrupted || !enabled || !visible || !operations || !transfer || !(drop.supportedActions & (Qt.CopyAction | Qt.MoveAction))) {
            drop.accepted = false
            return
        }
        // Automatic would move on the same filesystem. A source offering
        // only a copy must keep its original, even with Shift held.
        let action = (drop.supportedActions & Qt.MoveAction) ? operations.dropActionFromModifiers() : 1
        if (!(drop.supportedActions & Qt.CopyAction)) {
            if (action === 1) {
                drop.accepted = false
                return
            }
            action = 2
        }
        if (transfer(drop.urls.map(u => u.toString()), action))
            drop.accept(action === 1 ? Qt.CopyAction : Qt.MoveAction)
        else
            drop.accepted = false
    }
}
