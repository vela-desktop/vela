// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// The same folder can be displayed as icons, details or in a picker.
// Avoid flashing a loading message for a local folder that arrives at once.
PageMessage {
    id: status
    required property var folder
    required property var tab
    objectName: "folderStatus"
    mode: !folder || folder.count ? PageMessage.Content
        : folder.loading ? (delay.elapsed ? PageMessage.Loading : PageMessage.Content)
        : !folder.exists ? PageMessage.Error : PageMessage.Empty
    message: mode === PageMessage.Error ? qsTr("Can't find this folder.")
        : mode === PageMessage.Loading ? qsTr("Loading…")
        : folder?.search ? qsTr("No items match your search.") : qsTr("This folder is empty.")
    retryLabel: qsTr("Try again")
    fallbackFocus: tab?.focusTarget ?? null
    onRetryRequested: folder.reload()
    Timer {
        id: delay
        property bool elapsed: false
        interval: 180
        running: !!status.folder && status.folder.loading && !status.folder.count
        onRunningChanged: if (running) elapsed = false
        onTriggered: elapsed = true
    }
}
