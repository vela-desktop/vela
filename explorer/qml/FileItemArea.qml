// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// Both Details rows and icon cells drag the mouse selection. A finger
// scrolls the view instead: select only on a completed tap. A hold uses
// the right button selection rules, including keeping a multi-selection.
OpenArea {
    id: area
    required property var tab
    required property var entry
    required property TouchScroll scroll
    required property bool chooser
    required property int dragIconSize
    itemKey: entry.path
    touch: scroll.touch
    stopping: scroll.stopping
    acceptedButtons: chooser ? Qt.LeftButton : Qt.LeftButton | Qt.RightButton | Qt.MiddleButton
    drag.target: chooser || touch.touching ? null : proxy
    drag.threshold: 8

    Item {
        id: proxy
        Drag.active: area.drag.active
        Drag.dragType: Drag.Automatic
        Drag.supportedActions: Qt.CopyAction | Qt.MoveAction | Qt.LinkAction
        Drag.proposedAction: Qt.MoveAction
        Drag.mimeData: area.chooser ? ({}) : ({ "text/uri-list": area.tab.dragUrls(area.entry.index).join("\r\n") })
        Drag.imageSource: Theme.fileIcons + encodeURIComponent(area.entry.iconName)
        // Qt 6.7 has no imageSourceSize. An unconditional binding keeps
        // both file views from loading, even for touch-only interaction.
        Component.onCompleted: {
            if ("imageSourceSize" in proxy.Drag)
                proxy.Drag.imageSourceSize = Qt.size(area.dragIconSize, area.dragIconSize)
        }
    }
    onPressed: mouse => {
        if (!touch.touching)
            tab.pressItem(entry.index, mouse.button, mouse.modifiers)
    }
    onReleased: mouse => {
        proxy.x = 0
        proxy.y = 0
        if (!touch.touching)
            tab.releaseItem(entry.index, mouse.button, mouse.modifiers)
    }
    onCanceled: { proxy.x = 0; proxy.y = 0 }
    onTapped: (button, modifiers) => {
        if (!(button & acceptedButtons)) return
        tab.pressItem(entry.index, button, modifiers)
        if (button === Qt.LeftButton)
            tab.releaseItem(entry.index, button, modifiers)
    }
    onActivated: tab.activate(entry.index)
    onContextRequested: p => { if (!chooser) tab.itemMenu(entry.index, p.x, p.y) }
    onMiddleClicked: if (!chooser && entry.isDir) tab.openInNewTab(entry.path)
}
