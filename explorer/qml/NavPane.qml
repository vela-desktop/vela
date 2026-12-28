// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound

import QtQuick
import Vela.Controls

// Navigation pane on the left: Home, pinned Quick access folders, This PC
// with mounted and unmounted drives (UDisks2), and the Recycle Bin. Entries
// accept file drops.
Flickable {
    id: pane
    property string current // the open location, to highlight it
    signal navigate(string location)
    signal openInNewTab(string location)
    signal emptyTrashRequested()
    signal openVolume(string volume) // an unmounted drive: mounted and opened
    signal openVolumeInNewTab(string volume)
    signal contextMenu(var entries, real x, real y)

    contentHeight: column.height + 16
    clip: true
    boundsBehavior: Flickable.StopAtBounds
    WheelScroll {}

    // Expressive: M3's navigation drawer item at Vela's 32 rows: the place
    // in use a full pill of secondary container with its text in Medium, no
    // bar; the others state layers.
    component Entry: Fill {
        id: entry
        readonly property bool expressive: Theme.expressive
        property string icon
        property string label
        property string location
        property bool pinned: false
        property string volume: "" // unmounted drive (udisks)
        property string device: "" // mounted removable drive: it can be ejected
        property bool droppable: location.startsWith("/")
        property int indent: 0
        readonly property bool selected: pane.current === location
        objectName: "place:" + location
        width: column.width
        height: 32
        radius: expressive ? height / 2 : Theme.radius
        color: drop.receiving ? Theme.selectionHover : selected ? Theme.selection : mouse.containsMouse ? Theme.hoverLayer : Theme.restLayer
        Accessible.role: Accessible.ListItem
        Accessible.name: entry.label

        Rectangle {
            objectName: "selectionBar"
            visible: entry.selected && !entry.expressive
            anchors.verticalCenter: parent.verticalCenter
            width: 3
            height: 16
            radius: 1.5
            color: Theme.accentFill
        }
        Icon {
            x: 12 + entry.indent
            anchors.verticalCenter: parent.verticalCenter
            size: 16
            source: Theme.fileIcons + encodeURIComponent(entry.icon)
        }
        Text {
            objectName: "label"
            x: 38 + entry.indent
            width: parent.width - x - (entry.pinned ? 28 : 8)
            anchors.verticalCenter: parent.verticalCenter
            text: entry.label
            color: entry.expressive && entry.selected ? Theme.secondaryContainerText : Theme.text
            font.pixelSize: Theme.fontBody
            font.weight: entry.expressive && entry.selected ? Theme.weightLabel : Font.Normal
            elide: Text.ElideRight
        }
        Text {
            visible: entry.pinned
            anchors { right: parent.right; rightMargin: 10; verticalCenter: parent.verticalCenter }
            text: "\u{1F4CC}"
            font.pixelSize: 10
            opacity: 0.55
        }
        MouseArea {
            id: mouse
            TouchPress { id: touch; inFlickable: true }
            anchors.fill: parent
            hoverEnabled: true
            acceptedButtons: Qt.LeftButton | Qt.MiddleButton | Qt.RightButton
            onClicked: mouse => {
                if (touch.touching && touch.moved)
                    return
                if (mouse.button === Qt.MiddleButton) {
                    if (entry.volume !== "") pane.openVolumeInNewTab(entry.volume)
                    else pane.openInNewTab(entry.location)
                } else if (mouse.button === Qt.RightButton || touch.held()) {
                    const p = entry.mapToItem(null, mouse.x, mouse.y)
                    pane.contextMenu(pane.entryMenu(entry), p.x, p.y)
                } else if (entry.volume !== "") {
                    pane.openVolume(entry.volume)
                } else {
                    pane.navigate(entry.location)
                }
            }
        }
        FileDropArea {
            id: drop
            anchors.fill: parent
            enabled: entry.droppable
            onFilesDropped: drop => {
                const act = Ops.dropActionFromModifiers()
                Ops.drop(drop.urls.map(u => u.toString()), entry.location, act)
                drop.accept(act === 1 ? Qt.CopyAction : Qt.MoveAction)
            }
        }
    }

    // An entry's menu: Open, Open in new tab, the pin, Properties.
    function entryMenu(entry) {
        const loc = entry.location
        const volume = entry.volume
        const device = entry.device
        if (volume !== "") {
            const available = () => Places.drives.some(d => d.volume === volume && !d.mounted)
            return [{ text: qsTr("&Open"), icon: "document-open",
                get enabled() { return available() },
                action: () => { if (available()) pane.openVolume(volume) } }]
        }
        const entries = [
            { text: qsTr("&Open"), icon: "document-open", action: () => pane.navigate(loc) },
            { text: qsTr("Open in new &tab"), icon: "tab-new", action: () => pane.openInNewTab(loc) },
            { text: qsTr("Open in new &window"), icon: "window-new", action: () => Ops.newWindow(loc) }
        ]
        if (loc.startsWith("/") && loc !== Places.trash) {
            entries.push({ separator: true })
            entries.push(Places.isPinned(loc)
                ? { text: qsTr("&Unpin from Quick access"), icon: "window-unpin", action: () => Places.unpin(loc) }
                : { text: qsTr("Pin to &Quick access"), icon: "window-pin", action: () => Places.pin(loc) })
            entries.push({ text: qsTr("Open in &Terminal"), icon: "utilities-terminal-symbolic", action: () => System.openTerminal(loc) })
            if (device !== "") {
                const mounted = () => Places.drives.some(d => d.mounted && d.path === loc && d.device === device)
                entries.push({ text: qsTr("E&ject"), icon: "media-eject",
                    get enabled() { return mounted() },
                    action: () => { if (mounted()) Places.eject(device) } })
            }
            entries.push({ separator: true })
            entries.push({ text: qsTr("P&roperties"), icon: "document-properties", action: () => Ops.showProperties([loc]) })
        }
        if (loc === Places.trash) {
            entries.push({ separator: true })
            entries.push({ text: qsTr("&Empty Recycle Bin"), icon: "trash-empty", action: () => pane.emptyTrashRequested() })
        }
        return entries
    }

    Column {
        id: column
        x: 8
        y: 8
        width: pane.width - 16
        spacing: 2

        Entry { icon: "go-home"; label: qsTr("Home"); location: "home:" }
        Item { width: 1; height: 8 }
        Repeater {
            model: Places.quickAccess
            delegate: Entry {
                required property var modelData
                icon: modelData.icon
                label: modelData.name
                location: modelData.path
                pinned: true
            }
        }
        Rectangle { width: parent.width; height: 1; color: Theme.divider }
        Entry { icon: "computer"; label: qsTr("This PC"); location: "thispc:" }
        Repeater {
            model: Places.drives
            delegate: Entry {
                required property var modelData
                icon: modelData.icon
                label: modelData.name
                location: modelData.path
                volume: modelData.volume || ""
                device: modelData.mounted && modelData.removable ? modelData.device : ""
                opacity: modelData.mounted ? 1 : 0.7
                indent: 16
            }
        }
        Entry { icon: "user-home"; label: Places.userName; location: Places.home; indent: 16 }
        Rectangle { width: parent.width; height: 1; color: Theme.divider }
        Entry { icon: "user-trash"; label: qsTr("Recycle Bin"); location: Places.trash }
    }
}
