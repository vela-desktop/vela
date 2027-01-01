// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound
import QtQuick
import Vela.Controls

Example {
    id: page
    guide: qsTr("The two reports share a name. Unpin either one or hide the parent of the open submenu.")
    focusHint: qsTr("Use arrows to open levels. Tab reaches the pin. F3 filters other entries and F4 hides the parent.")
    start: open
    property var pinned: ["A", "B"]
    property bool filtered: false
    property bool hidden: false
    menu.hiddenEntries: (filtered ? ["extra", "parent"] : []).concat(hidden ? ["parent"] : [])

    function entries() {
        const files = pinned.map(path => ({
            text: "report.pdf",
            icon: "application-pdf",
            commandId: path,
            shortcut: path,
            pin: {
                pinned: true,
                label: qsTr("Unpin"),
                toggle: () => {
                    page.pinned = page.pinned.filter(p => p !== path)
                    page.record(qsTr("Unpinned %1").arg(path))
                }
            },
            action: () => page.record(qsTr("Opened %1").arg(path))
        }))
        const folder = {
            key: "parent", commandId: "folder", text: qsTr("Folders"), icon: "folder",
            children: [
                { commandId: "visit", text: qsTr("Work"), children: [
                    { commandId: "todo", text: qsTr("To do"), action: () => page.record(qsTr("To do")) }
                ] },
                { commandId: "home", text: qsTr("Home"), action: () => page.record(qsTr("Home")) }
            ]
        }
        const rest = Array.from({ length: 60 }, (_, i) => ({
            key: "extra", commandId: "item:" + i, text: qsTr("Document %1").arg(i + 1),
            action: () => page.record(qsTr("Document %1").arg(i + 1))
        }))
        return [folder].concat(files, rest)
    }

    Shortcut { sequence: "F3"; autoRepeat: false; onActivated: page.filtered = !page.filtered }
    Shortcut { sequence: "F4"; autoRepeat: false; onActivated: page.hidden = !page.hidden }
    Button {
        id: open
        objectName: "open"
        text: qsTr("Open menu")
        onClicked: {
            const point = mapToItem(page.menu, 0, height)
            page.menu.open(page.entries(), point.x, point.y, {
                keyboard: visualFocus, rebuild: () => page.entries(), minWidth: 250
            })
        }
    }
    RoleText {
        width: page.available
        text: page.filtered ? qsTr("Only pinned reports") : page.hidden ? qsTr("Folders hidden") : qsTr("All items")
    }
    RoleText {
        width: page.available
        text: qsTr("Pinned reports · %1").arg(page.pinned.join(", ") || "—")
        role: RoleText.Label
    }
}
