// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// Both the overview and the clock start an ordinary Wayland copy. A
// cancelled drag keeps its item and cannot remove a later offer.
Item {
    id: source
    required property var relay
    signal dragging(bool active)
    property double generation: 0

    Drag.active: gesture.active
    Drag.dragType: Drag.Automatic
    Drag.supportedActions: Qt.CopyAction
    Drag.proposedAction: Qt.CopyAction
    Drag.mimeData: relay.mimeData
    Drag.imageSource: Theme.icons + (relay.fileCount ? "text-x-generic" : "edit-paste")
    Drag.onDragStarted: {
        generation = relay.generation
        dragging(true)
    }
    Drag.onDragFinished: action => {
        if (action === Qt.CopyAction) relay.remove(generation)
        dragging(false)
    }
    DragHandler {
        id: gesture
        target: null
        acceptedButtons: Qt.LeftButton
    }
}
