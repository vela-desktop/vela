// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// Both the overview and the clock start an ordinary Wayland copy. A
// cancelled drag keeps its item and cannot remove a later offer.
Item {
    id: source
    signal dragging(bool active)
    property double generation: 0

    Drag.active: gesture.active
    Drag.dragType: Drag.Automatic
    Drag.supportedActions: Qt.CopyAction
    Drag.proposedAction: Qt.CopyAction
    Drag.mimeData: Relay.mimeData
    Drag.imageSource: Theme.icons + (Relay.fileCount ? "text-x-generic" : "edit-paste")
    Drag.onDragStarted: {
        generation = Relay.generation
        dragging(true)
    }
    Drag.onDragFinished: action => {
        if (action === Qt.CopyAction) Relay.remove(generation)
        dragging(false)
    }
    DragHandler {
        id: gesture
        target: null
        acceptedButtons: Qt.LeftButton
    }
}
