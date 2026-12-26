// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls
import Vela.Files.Backend
import "../qml"

Item {
    id: root
    width: 610
    height: 350
    FolderModel { id: folder }
    Item {
        id: tab
        function dragUrls(row) { return [] }
        readonly property Item focusTarget: tab
        readonly property string renamingPath: ""
        readonly property bool writable: false
        readonly property bool isTrash: false
        readonly property bool isFolder: true
    }
    DetailsView { id: details; anchors.fill: parent; tab: root.owner; model: folder }
    IconView { id: icons; anchors.fill: parent; tab: root.owner; model: folder }
    readonly property Item owner: tab
    TestCase {
        name: "FolderStatus"
        when: windowShown
        function test_retry_data() {
            return [{tag: "Details", view: details}, {tag: "Icons", view: icons}]
        }
        function test_retry(data) {
            details.visible = data.view === details
            icons.visible = data.view === icons
            const status = findChild(data.view, "folderStatus")
            const dir = Ops.disposableDirectory(false)
            verify(dir !== "")
            compare(Ops.disposableDirectory(true), dir)
            folder.path = dir
            folder.reload()
            tryVerify(() => !folder.loading)
            compare(status.mode, PageMessage.Error)
            const retry = findChild(status, "retry")
            verify(retry.visible)
            retry.forceActiveFocus(Qt.TabFocusReason)
            compare(Ops.disposableDirectory(false), dir)
            keyClick(Qt.Key_Return)
            tryVerify(() => !folder.loading && folder.exists)
            compare(status.mode, PageMessage.Empty)
            verify(!retry.visible)
            verify(tab.activeFocus)
            folder.path = TestFolder
            tryVerify(() => folder.count > 0)
            compare(status.mode, PageMessage.Content)
            compare(Ops.disposableDirectory(true), dir)
        }
    }
}
