// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound
import QtQuick
import Vela.Controls

Example {
    id: page
    guide: qsTr("Visit a folder, focus a command and narrow the window. More keeps the command within reach.")
    focusHint: qsTr("Tab to the toolbar. Alt+Left goes back and Alt+Right moves forward.")
    start: visit
    property alias history: trail
    property alias commands: bar
    readonly property var names: [qsTr("Home"), qsTr("Pictures"), qsTr("Italy"), qsTr("Sicily"), qsTr("Palermo")]
    function move(key: string) {
        trail.visit(key)
        record(names[Number(key)])
    }

    LocationHistory {
        id: trail
        initial: "0"
        onRevisited: key => page.record(page.names[Number(key)])
    }
    NavigationShortcuts {
        backEnabled: trail.canGoBack
        forwardEnabled: trail.canGoForward
        onBack: trail.back()
        onForward: trail.forward()
    }
    Breadcrumbs {
        width: page.available
        heading: true
        overflowLabel: qsTr("Parent folders")
        items: page.names.slice(0, Number(trail.current) + 1).map((text, i) => ({ key: String(i), title: text }))
        onActivated: key => page.move(key)
        onShowMenu: (entries, opener, initial) => {
            const point = opener.mapToItem(page.menu, 0, opener.height)
            page.menu.open(entries, point.x, point.y, { keyboard: opener.activeFocus, initialCommand: initial })
        }
    }
    Flow {
        width: page.available
        spacing: 8
        Button {
            id: visit
            objectName: "visit"
            text: Number(trail.current) < page.names.length - 1
                ? qsTr("Visit %1").arg(page.names[Number(trail.current) + 1]) : qsTr("Home")
            onClicked: page.move(String((Number(trail.current) + 1) % page.names.length))
        }
        Button { text: qsTr("Back"); enabled: trail.canGoBack; onClicked: trail.back() }
        Button { text: qsTr("Forward"); enabled: trail.canGoForward; onClicked: trail.forward() }
    }

    CommandStrip {
        id: bar
        width: page.available
        menus: page.menu
        moreLabel: qsTr("More")
        commands: [
            Command {
                commandId: "copy"
                icon.name: "edit-copy"
                text: qsTr("Copy")
                onTriggered: page.record(text)
            },
            Command {
                commandId: "paste"
                icon.name: "edit-paste"
                text: qsTr("Paste")
                enabled: false
            },
            Command {
                commandId: "rename"
                icon.name: "edit-rename"
                text: qsTr("Rename")
                onTriggered: page.record(text)
            },
            Command {
                commandId: "folder"
                icon.name: "folder-new"
                text: qsTr("New folder")
                onTriggered: page.record(text)
            },
            Command {
                commandId: "properties"
                icon.name: "document-properties"
                text: qsTr("Properties")
                onTriggered: page.record(text)
            }
        ]
    }
}
