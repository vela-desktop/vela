// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

// Model state is owned by the page. A retry is an ordinary command,
// so neither an automatic refresh nor a retranslation can issue one.
Column {
    id: notice
    enum Mode { Content, Loading, Empty, Error }
    required property int mode
    required property string message
    property string retryLabel
    readonly property bool canRetry: mode === PageMessage.Error && retryLabel !== ""
    property Item fallbackFocus
    signal retryRequested()
    function focusRetry() {
        if (canRetry)
            retry.forceActiveFocus(Qt.TabFocusReason)
    }
    visible: mode !== PageMessage.Content
    spacing: Theme.gap
    RoleText {
        objectName: "message"
        width: notice.width
        text: notice.message
        secondary: notice.mode !== PageMessage.Error
        horizontalAlignment: Text.AlignHCenter
        Accessible.name: text
    }
    Button {
        id: retry
        objectName: "retry"
        visible: notice.canRetry
        anchors.horizontalCenter: parent.horizontalCenter
        text: notice.retryLabel
        onClicked: {
            if (!notice.canRetry) return
            if (notice.fallbackFocus?.visible && notice.fallbackFocus.enabled)
                notice.fallbackFocus.forceActiveFocus(Qt.OtherFocusReason)
            notice.retryRequested()
        }
    }
}
