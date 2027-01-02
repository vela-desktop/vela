// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound
import QtQuick
import Vela.Controls

Example {
    id: page
    guide: qsTr("Switch between loading, empty and error states. Retry returns focus to the page.")
    focusHint: qsTr("Press Enter on the error action, then Tab to Retry.")
    start: fail
    property alias message: notice
    Flow {
        width: page.available
        spacing: 10
        Button {
            id: fail
            objectName: "fail"
            text: qsTr("Fail")
            onClicked: {
                notice.mode = PageMessage.Error
                page.record(text)
            }
        }
        Button {
            text: qsTr("Empty")
            onClicked: { notice.mode = PageMessage.Empty; page.record(text) }
        }
        Button {
            text: qsTr("Load")
            onClicked: { notice.mode = PageMessage.Loading; page.record(text) }
        }
    }
    PageMessage {
        id: notice
        width: page.available
        mode: PageMessage.Loading
        message: mode === PageMessage.Empty ? qsTr("Nothing to show")
            : mode === PageMessage.Error ? qsTr("Loading failed") : qsTr("Loading…")
        retryLabel: qsTr("Retry")
        fallbackFocus: fail
        onRetryRequested: { mode = PageMessage.Loading; page.record(retryLabel) }
    }
}
