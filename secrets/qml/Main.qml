// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound
import QtQuick
import QtQuick.Controls.Basic as C
import Vela.Controls

Window {
    id: root
    required property QtObject vault
    readonly property var backend: vault
    readonly property bool ready: backend.state === "ready"
    readonly property bool locked: backend.state === "locked"
    readonly property bool busy: backend.busy
    readonly property bool available: ready && shown && !busy && !dialog.visible
    readonly property bool shown: visible && visibility !== Window.Minimized
    readonly property var entries: ready && shown ? backend.entries : []
    readonly property var results: {
        const query = search.text.trim().toLocaleLowerCase()
        if (!query)
            return entries
        return entries.filter(e => [e.label, e.account, e.service].some(
            value => value.toLocaleLowerCase().includes(query)))
    }
    readonly property var entry: results[list.currentIndex] ?? null

    width: 820
    height: 610
    minimumWidth: 640
    minimumHeight: 470
    visible: false
    title: qsTr("Vela Secrets")
    color: Effects.blurAvailable ? Theme.background : Qt.rgba(Theme.background.r, Theme.background.g, Theme.background.b, 1)
    readonly property var glass: Theme.background.a < 1 ? [Qt.rect(0, 0, width, height)] : []
    onGlassChanged: Effects.setBlur(root, glass)
    onActiveChanged: Theme.windowActive = active

    function reset() {
        dialog.dismiss()
        search.text = ""
    }
    onShownChanged: if (!shown) reset()
    onReadyChanged: if (!ready) reset()
    onEntriesChanged: {
        if (dialog.target && !entries.some(item => item.id === dialog.target.id))
            dialog.dismiss()
    }
    Connections {
        target: root.vault
        function onItemInvalidated(path) {
            if (dialog.target?.path === path)
                dialog.dismiss()
        }
    }

    // Both the details and the dialog body can exceed their viewport.
    // A ListView handles its own current row, but it can be inside the body.
    readonly property Flickable focusView: {
        for (let item = activeFocusItem?.parent; item; item = item.parent) {
            const view = item as Flickable
            if (view && !(view instanceof ListView))
                return view
        }
        return null
    }
    function showFocus() {
        const view = focusView
        const item = activeFocusItem
        if (!view || !item || !item.visible)
            return
        const top = item.mapToItem(view.contentItem, 0, 0).y
        const bottom = top + item.height
        if (top < view.contentY + 4)
            view.contentY = Math.max(0, top - 8)
        else if (bottom > view.contentY + view.height - 4)
            view.contentY = Math.max(0, Math.min(view.contentHeight, bottom + 8) - view.height)
    }
    onActiveFocusItemChanged: Qt.callLater(showFocus)
    Connections {
        target: root.focusView
        function onHeightChanged() { Qt.callLater(root.showFocus) }
        function onContentHeightChanged() { Qt.callLater(root.showFocus) }
    }

    Shortcut {
        sequences: [StandardKey.Find]
        enabled: root.available
        onActivated: {
            search.forceActiveFocus()
            search.selectAll()
        }
    }
    Shortcut {
        sequence: "F5"
        enabled: !root.busy && !dialog.visible
        onActivated: root.backend.refresh()
    }
    Shortcut {
        sequences: [StandardKey.New]
        enabled: root.available
        onActivated: dialog.begin("add")
    }

    Item {
        anchors { fill: parent; margins: 24 }
        enabled: !dialog.visible

        Text {
            anchors { left: parent.left; right: tools.left; rightMargin: 12; verticalCenter: tools.verticalCenter }
            text: qsTr("Credentials")
            color: Theme.text
            font.pixelSize: Theme.fontTitle
            font.weight: Theme.weightEmphasis
            elide: Text.ElideRight
        }

        Row {
            id: tools
            anchors.right: parent.right
            height: Math.max(refresh.height, lock.height)
            enabled: !root.busy
            spacing: 8

            Button {
                id: refresh
                objectName: "refresh"
                text: qsTr("Refresh")
                icon.name: "view-refresh"
                subtle: true
                onClicked: root.backend.refresh()
            }
            Button {
                id: lock
                objectName: "lock"
                visible: root.ready
                text: qsTr("Lock")
                icon.name: "system-lock-screen"
                onClicked: root.backend.lock()
            }
        }

        Rectangle {
            id: status
            anchors { left: parent.left; right: parent.right; top: tools.bottom; topMargin: 16 }
            visible: root.busy || root.backend.message !== ""
            height: Math.max(message.height + 16, dismiss.height + 8)
            radius: Theme.expressive ? Theme.shapeMedium : Theme.radiusCard
            color: Theme.card
            Text {
                id: message
                objectName: "message"
                anchors { left: parent.left; leftMargin: 16; right: dismiss.left; rightMargin: 8; verticalCenter: parent.verticalCenter }
                text: root.busy ? qsTr("Working…") : root.backend.message
                textFormat: Text.PlainText
                wrapMode: Text.Wrap
                color: !root.busy && root.backend.error ? Theme.critical : Theme.text
                font.pixelSize: Theme.fontBody
                Accessible.role: Accessible.AlertMessage
            }
            Button {
                id: dismiss
                objectName: "statusAction"
                anchors { right: parent.right; rightMargin: 4; verticalCenter: parent.verticalCenter }
                text: root.busy ? qsTr("Cancel") : qsTr("Dismiss")
                subtle: true
                onClicked: root.busy ? root.backend.cancel() : root.backend.clearMessage()
            }
        }

        Row {
            id: actions
            anchors { left: parent.left; right: parent.right; top: status.visible ? status.bottom : tools.bottom; topMargin: 16 }
            spacing: 8
            visible: root.ready
            enabled: !root.busy
            TextBox {
                id: search
                objectName: "search"
                width: parent.width - add.width - copy.width - 2 * parent.spacing
                placeholderText: qsTr("Search by name, account or service")
                Accessible.name: placeholderText
                Keys.onEscapePressed: text = ""
                Keys.onDownPressed: if (list.count) list.forceActiveFocus(Qt.TabFocusReason)
            }
            Button {
                id: copy
                objectName: "import"
                text: qsTr("Import…")
                onClicked: dialog.begin("import")
            }
            Button {
                id: add
                objectName: "add"
                text: qsTr("Add…")
                accent: true
                icon.name: "list-add"
                onClicked: dialog.begin("add")
            }
        }

        Item {
            id: body
            anchors { left: parent.left; right: parent.right; bottom: parent.bottom }
            anchors.top: actions.visible ? actions.bottom : status.visible ? status.bottom : tools.bottom
            anchors.topMargin: 16

            Column {
                objectName: "emptyState"
                anchors.centerIn: parent
                width: Math.min(440, parent.width)
                visible: !root.results.length && (root.ready || !root.busy)
                spacing: 12
                Icon {
                    anchors.horizontalCenter: parent.horizontalCenter
                    name: root.ready && root.entries.length ? "edit-find" : "dialog-password"
                    size: 48
                }
                Text {
                    objectName: "emptyTitle"
                    width: parent.width
                    horizontalAlignment: Text.AlignHCenter
                    text: root.locked ? qsTr("Credentials are locked")
                        : !root.ready ? qsTr("Vela Secrets is unavailable")
                        : root.entries.length ? qsTr("No matching credentials") : qsTr("No credentials yet")
                    wrapMode: Text.Wrap
                    font.pixelSize: Theme.fontSubtitle
                    font.weight: Theme.weightEmphasis
                    color: Theme.text
                }
                Text {
                    width: parent.width
                    horizontalAlignment: Text.AlignHCenter
                    text: root.locked ? qsTr("At the first unlock, choose a new password in the system prompt. Do not leave it blank. Use the same password to unlock again.")
                        : !root.ready ? qsTr("Sign in to the Vela Secrets session and check that oo7 is running.")
                        : root.entries.length ? qsTr("Try a different search or press Esc in the search box to clear it.")
                        : qsTr("Add a password or import credentials from KWallet or GNOME Keyring.")
                    wrapMode: Text.Wrap
                    font.pixelSize: Theme.fontBody
                    color: Theme.textSecondary
                }
                Button {
                    objectName: "unlock"
                    anchors.horizontalCenter: parent.horizontalCenter
                    visible: root.locked
                    text: qsTr("Unlock")
                    accent: true
                    onClicked: root.backend.unlock()
                }
            }

            Item {
                anchors.fill: parent
                visible: root.results.length > 0
                enabled: !root.busy

                Text {
                    id: countLabel
                    anchors.left: parent.left
                    anchors.leftMargin: 12
                    text: qsTr("%n credential(s)", "", list.count)
                    font.pixelSize: Theme.fontCaption
                    color: Theme.textSecondary
                }

                ListView {
                    id: list
                    objectName: "entries"
                    anchors { left: parent.left; top: countLabel.bottom; topMargin: 8; bottom: parent.bottom }
                    width: Math.floor(parent.width * 0.41)
                    model: root.results
                    clip: true
                    spacing: 8
                    leftMargin: 4
                    topMargin: 4
                    bottomMargin: 4
                    boundsBehavior: Flickable.StopAtBounds
                    activeFocusOnTab: true
                    keyNavigationEnabled: true
                    WheelScroll {}
                    C.ScrollBar.vertical: C.ScrollBar {}

                    delegate: ListItem {
                        id: row
                        required property int index
                        required property var modelData
                        width: list.width - 12
                        height: Math.max(60, labels.height + 16)
                        highlighted: ListView.isCurrentItem
                        focusPolicy: Qt.NoFocus
                        Accessible.name: labels.name + " " + labels.detail
                        onClicked: {
                            list.currentIndex = index
                            list.forceActiveFocus(Qt.MouseFocusReason)
                        }
                        Fill {
                            anchors { left: parent.left; leftMargin: 4; verticalCenter: parent.verticalCenter }
                            width: 3
                            height: 22
                            radius: 2
                            visible: !Theme.expressive
                            color: row.highlighted ? Theme.accentFill : "transparent"
                        }
                        Column {
                            id: labels
                            readonly property string name: row.modelData.label || qsTr("Unnamed credential")
                            readonly property string detail: row.modelData.account || row.modelData.service
                            anchors { left: parent.left; right: parent.right; margins: 16; verticalCenter: parent.verticalCenter }
                            spacing: 3
                            Text {
                                width: parent.width
                                text: labels.name
                                textFormat: Text.PlainText
                                elide: Text.ElideRight
                                maximumLineCount: 1
                                color: Theme.text
                                font.pixelSize: Theme.fontBody
                                font.weight: Theme.weightEmphasis
                            }
                            Text {
                                visible: text !== ""
                                width: parent.width
                                text: labels.detail
                                textFormat: Text.PlainText
                                elide: Text.ElideRight
                                maximumLineCount: 1
                                color: Theme.textSecondary
                                font.pixelSize: Theme.fontCaption
                            }
                        }
                    }
                }

                Rectangle {
                    anchors { left: list.right; leftMargin: 8; right: parent.right; top: parent.top; bottom: parent.bottom }
                    radius: Theme.expressive ? Theme.shapeLarge : Theme.radiusCard
                    color: Theme.card
                    border.color: Theme.cardStroke
                    visible: !!root.entry

                    Flickable {
                        id: detailsView
                        objectName: "detailsView"
                        anchors { fill: parent; margins: 8 }
                        contentWidth: width
                        contentHeight: details.height
                        boundsBehavior: Flickable.StopAtBounds
                        clip: true
                        WheelScroll {}
                        C.ScrollBar.vertical: C.ScrollBar {}
                        Connections {
                            target: root
                            function onEntryChanged() { detailsView.contentY = 0 }
                        }
                        Column {
                            id: details
                            x: 16
                            width: parent.width - 32
                            topPadding: 16
                            bottomPadding: 16
                            spacing: 20

                            Icon { name: "dialog-password"; size: 32 }
                            CredentialSummary {
                                width: parent.width
                                entry: root.entry
                            }
                            Rectangle { width: parent.width; height: 1; color: Theme.divider }
                            Text {
                                width: parent.width
                                text: root.entry?.editable
                                    ? qsTr("Changing this password updates only the saved copy.")
                                    : qsTr("Use the app that saved this credential to change it.")
                                wrapMode: Text.Wrap
                                font.pixelSize: Theme.fontBody
                                color: Theme.textSecondary
                            }
                            Flow {
                                width: parent.width
                                spacing: 8
                                Button {
                                    objectName: "update"
                                    visible: !!root.entry?.editable
                                    enabled: !root.backend.pending
                                    text: qsTr("Change password…")
                                    onClicked: dialog.begin("update", root.entry)
                                }
                                Button {
                                    objectName: "remove"
                                    enabled: !root.backend.pending
                                    text: qsTr("Delete…")
                                    icon.name: "edit-delete"
                                    onClicked: dialog.begin("remove", root.entry)
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    CredentialDialog {
        id: dialog
        objectName: "credentialDialog"
        backend: root.backend
    }
}
