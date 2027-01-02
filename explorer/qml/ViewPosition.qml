// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

// A bulk merge or a sort resets the item view. Keep the offset from its
// origin until the new delegates have been laid out. A change of directory
// or search first clears the model. A selection made after a reset (such
// as the result of Paste) takes precedence over the old scroll position.
Connections {
    id: position
    required property var fileView
    readonly property var viewport: fileView.viewport
    property bool pending: false
    property real offset: 0

    target: fileView.model
    function onModelAboutToBeReset() {
        if (!pending)
            offset = viewport.contentY - viewport.originY
        pending = true
    }
    function onModelReset() {
        if (!fileView.model.count)
            pending = false
        else
            Qt.callLater(restore)
    }
    function restore() {
        if (!pending || !target) return
        pending = false
        viewport.forceLayout()
        const path = fileView.chooser ? "" : fileView.tab.renamingPath
        if (path) {
            fileView.ensureVisible(fileView.model.indexOf(path))
            return
        }
        const max = Math.max(0, viewport.contentHeight - viewport.height + viewport.bottomMargin)
        viewport.contentY = viewport.originY + Math.max(0, Math.min(max, offset))
    }
}
