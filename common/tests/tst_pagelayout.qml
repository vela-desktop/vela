// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls
import Vela.Test

Item {
    id: root
    width: 720
    height: 400
    property int retries
    PageLayout {
        id: layout
        width: 700
        height: 400
        navigationWidth: 200
        minimumBodyWidth: 290
        navigation: Item { id: pane; anchors.fill: parent }
        header: RoleText { id: heading; role: RoleText.Title; text: "Title"; width: parent.width; y: 8 }
        commands: Item { id: bar; width: parent.width; y: 5; height: 35 }
        body: Item {
            id: area
            anchors.fill: parent
            PageMessage {
                id: notice
                width: parent.width
                mode: PageMessage.Error
                message: "Failed to load <i>data</i> from the archive. إعادة المحاولة"
                retryLabel: "Riprova"
                fallbackFocus: area
                onRetryRequested: { ++root.retries; mode = PageMessage.Loading }
            }
        }
        footer: Item { width: parent.width; height: 48 }
        overlay: Item { id: overlay; anchors.fill: parent }
    }

    TestCase {
        name: "PageLayout"
        when: windowShown
        function init() {
            layout.width = 700
            heading.text = "Title"
            bar.visible = true
            notice.mode = PageMessage.Error
            root.retries = 0
        }

        function test_bands() {
            compare(area.width, 500)
            compare(area.height, 400 - heading.height - 8 - 40 - 48)
            bar.visible = false
            compare(area.height, 400 - heading.height - 8 - 48)
            layout.width = 350
            compare(area.width, 290)
            compare(pane.width, 60)
            compare(overlay.width, layout.width)
            compare(overlay.height, layout.height)
            layout.width = 260
            verify(!pane.visible)
            compare(area.width, 260)
        }

        function test_text_and_retry() {
            const h = area.height
            heading.text = "A label <i>資料</i> ".repeat(9)
            compare(heading.textFormat, Text.PlainText)
            tryVerify(() => area.height < h)
            compare(AccessibleProbe.state(heading).role, Accessible.Heading)
            const message = findChild(notice, "message")
            compare(message.textFormat, Text.PlainText)
            const retry = findChild(notice, "retry")
            compare(AccessibleProbe.state(retry).name, "Riprova")
            retry.forceActiveFocus(Qt.TabFocusReason)
            keyClick(Qt.Key_Return)
            verify(area.activeFocus)
            keyClick(Qt.Key_Return)
            compare(root.retries, 1)
            verify(!retry.visible)
            notice.mode = PageMessage.Empty
            verify(notice.visible && !retry.visible)
            notice.mode = PageMessage.Content
            verify(!notice.visible)
        }
    }
}
