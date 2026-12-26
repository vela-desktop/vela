// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound
import QtQuick
import Vela.Controls
import Vela.Journal

Item {
    id: rail
    required property Notebook book
    required property NoteList projection
    required property int selectedKey
    required property bool busy
    property alias query: search.text
    signal openEntry(int key)
    signal actions(Item opener)

    function find() {
        search.forceActiveFocus(Qt.ShortcutFocusReason)
        search.selectAll()
    }
    function reveal() {
        const row = projection.rowForKey(selectedKey)
        list.currentIndex = row
        if (row >= 0)
            list.positionViewAtIndex(row, ListView.Contain)
    }
    function focusList() {
        list.forceActiveFocus(Qt.TabFocusReason)
        if (list.currentIndex < 0 && list.count > 0)
            list.currentIndex = 0
    }
    onSelectedKeyChanged: Qt.callLater(reveal)
    onVisibleChanged: if (visible) Qt.callLater(reveal)
    Connections {
        target: rail.projection
        function onReversedChanged() { Qt.callLater(rail.reveal) }
        function onQueryChanged() { Qt.callLater(rail.reveal) }
    }
    Connections {
        target: rail.book
        function onStateChanged() {
            if (rail.book.state === Notebook.Error && rail.visible && rail.Window.active)
                Qt.callLater(message.focusRetry)
        }
    }

    Row {
        id: heading
        x: 20
        y: 22
        spacing: 10
        Icon { name: "document-edit"; size: Theme.iconNavigation; anchors.verticalCenter: parent.verticalCenter }
        RoleText { text: qsTr("Travel journal"); role: RoleText.Subtitle }
    }

    TextBox {
        id: search
        objectName: "search"
        anchors { top: heading.bottom; topMargin: 20; left: parent.left; right: parent.right; margins: 16 }
        placeholderText: qsTr("Search entries")
        Accessible.name: placeholderText
        Keys.onDownPressed: if (!inputMethodComposing) rail.focusList()
        onAccepted: if (list.count) rail.openEntry(rail.projection.keyAt(Math.max(0, list.currentIndex)))
    }
    ListView {
        id: list
        objectName: "entries"
        anchors { top: search.bottom; left: parent.left; right: parent.right; bottom: info.top; margins: 10 }
        clip: true
        reuseItems: true
        spacing: 2
        model: rail.projection
        visible: rail.book.state === Notebook.Ready && count > 0
        boundsBehavior: Flickable.StopAtBounds
        keyNavigationEnabled: true
        activeFocusOnTab: true
        onCountChanged: Qt.callLater(rail.reveal)
        Keys.onReturnPressed: event => { if (!event.isAutoRepeat) rail.openEntry(rail.projection.keyAt(currentIndex)) }
        Keys.onEnterPressed: event => { if (!event.isAutoRepeat) rail.openEntry(rail.projection.keyAt(currentIndex)) }
        WheelScroll {}

        delegate: ListItem {
            id: entry
            required property int index
            required property int noteKey
            required property string noteTitle
            required property int revision
            readonly property bool current: ListView.isCurrentItem
            property int pressedKey: 0
            property bool reused: false
            animated: !reused

            width: list.width - 8
            x: 4
            height: Math.max(54, labels.implicitHeight + 10)
            checked: noteKey === rail.selectedKey
            focusPolicy: Qt.NoFocus
            Accessible.role: Accessible.ListItem
            Accessible.name: noteTitle
            Accessible.selectable: true
            Accessible.selected: checked
            Accessible.onPressAction: if (visible && !rail.busy) rail.openEntry(noteKey)
            onPressed: pressedKey = noteKey
            onCanceled: pressedKey = 0
            onClicked: if (!rail.busy && (!pressedKey || noteKey === pressedKey)) rail.openEntry(noteKey)
            ListView.onPooled: {
                pressedKey = pressed ? -1 : 0
                reused = true
            }
            ListView.onReused: {
                if (!pressed)
                    pressedKey = 0
                Qt.callLater(() => { if (entry) entry.reused = false })
            }

            Fill {
                animated: !entry.reused
                x: 14
                width: 5
                height: entry.checked ? 26 : 5
                anchors.verticalCenter: parent.verticalCenter
                radius: 2.5
                color: entry.checked ? Theme.accentFill : Theme.textTertiary
            }
            Column {
                id: labels
                x: 32
                width: parent.width - x - 12
                anchors.verticalCenter: parent.verticalCenter
                spacing: 2
                RoleText {
                    objectName: "entryTitle"
                    text: entry.noteTitle
                    role: entry.checked ? RoleText.Label : RoleText.Body
                    color: entry.expressive && entry.checked ? Theme.secondaryContainerText : Theme.text
                    width: parent.width
                    elide: Text.ElideRight
                }
                RoleText {
                    text: entry.revision ? qsTr("Revision %1").arg(entry.revision) : qsTr("Entry %1").arg(entry.noteKey)
                    role: RoleText.Caption
                    color: entry.expressive && entry.checked ? Theme.secondaryContainerText : Theme.textSecondary
                    width: parent.width
                    elide: Text.ElideRight
                }
            }
            FocusRing { visible: list.activeFocus && entry.current }
        }
    }

    PageMessage {
        id: message
        width: Math.max(0, list.width - 24)
        anchors.centerIn: list
        mode: rail.book.state === Notebook.Loading ? PageMessage.Loading
            : rail.book.state === Notebook.Error ? PageMessage.Error
            : list.count === 0 ? PageMessage.Empty : PageMessage.Content
        message: mode === PageMessage.Loading ? qsTr("Loading entries…") : mode === PageMessage.Error
            ? qsTr("Couldn’t load the journal.") : rail.query ? qsTr("No matching entries") : qsTr("Your journal is empty")
        retryLabel: qsTr("Retry")
        fallbackFocus: search
        onRetryRequested: rail.book.retry()
    }
    Item {
        id: info
        anchors { left: parent.left; right: parent.right; bottom: parent.bottom }
        height: 54
        ToolButton {
            id: tools
            objectName: "examples"
            anchors { right: parent.right; rightMargin: 14; verticalCenter: parent.verticalCenter }
            icon.name: "applications-development"
            tooltip: qsTr("Test actions")
            onClicked: rail.actions(tools)
        }
        RoleText {
            anchors { left: parent.left; leftMargin: 24; right: tools.left; verticalCenter: parent.verticalCenter }
            elide: Text.ElideRight
            role: RoleText.Detail
            text: qsTr("%n entry", "", list.count)
        }
    }
}
