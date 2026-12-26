// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound

import QtQuick
import Vela.Controls

// Navigation pane on the left: Home, pinned Quick access folders, This PC
// with mounted and unmounted drives (UDisks2), and the Recycle Bin. Entries
// accept file drops.
NavigationPane {
    id: placesPane
    property string current // the open location, to highlight it
    signal navigate(string location)
    signal openInNewTab(string location)
    signal emptyTrashRequested()
    signal openVolume(string volume) // an unmounted drive: mounted and opened
    signal openVolumeInNewTab(string volume)
    signal contextMenu(var entries, real x, real y, bool keyboard)

    component Entry: NavigationRow {
        id: entry
        property string location
        property bool pinned: false
        property string volume: ""
        property string device: ""
        property bool droppable: location.startsWith("/")
        property int indent: 0

        pane: placesPane
        destination: volume !== "" ? "volume:" + volume : (pinned ? "pin:" : "place:") + location
        selected: placesPane.current === location
        objectName: "place:" + location
        height: 32
        leftPadding: 12 + indent
        spacing: 10
        restColor: Theme.restLayer
        selectedColor: Theme.selection
        hoverColor: Theme.hoverLayer
        dropHighlight: drop.containsDrag
        trailing: Icon {
            visible: entry.pinned
            name: "window-pin"
            size: 14
            opacity: 0.65
        }

        function openMenu(x, y, keyboard) {
            const p = entry.mapToItem(null, x, y)
            placesPane.contextMenu(placesPane.entryMenu(entry), p.x, p.y, keyboard)
        }
        onActivated: {
            if (volume !== "") placesPane.openVolume(volume)
            else placesPane.navigate(location)
        }
        // The hold only arms the row. A flick can still cancel it and
        // the release must never land in the newly opened menu.
        property string held
        onPressAndHold: held = pressedDestination
        onCanceled: held = ""
        onReleased: {
            const armed = held
            held = ""
            if (armed && armed === destination && enabled)
                openMenu(width / 2, height / 2, false)
        }
        hasMenu: true
        onKeyboardMenu: openMenu(width / 2, height, true)
        MouseArea {
            anchors.fill: parent
            acceptedButtons: Qt.MiddleButton | Qt.RightButton
            property string start
            onPressed: start = entry.destination
            onClicked: mouse => {
                if (start !== entry.destination)
                    return
                if (mouse.button === Qt.MiddleButton) {
                    if (entry.volume !== "") placesPane.openVolumeInNewTab(entry.volume)
                    else placesPane.openInNewTab(entry.location)
                } else {
                    entry.openMenu(mouse.x, mouse.y, false)
                }
            }
        }
        DropArea {
            id: drop
            anchors.fill: parent
            enabled: entry.droppable
            onEntered: drag => { if (!drag.hasUrls) drag.accepted = false }
            onDropped: drop => {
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
            return [{ get text() { return qsTr("&Open") }, icon: "document-open",
                get enabled() { return Places.drives.some(d => d.volume === volume && !d.mounted) },
                action: () => placesPane.openVolume(volume) }]
        }
        const entries = [
            { get text() { return qsTr("&Open") }, icon: "document-open", action: () => placesPane.navigate(loc) },
            { get text() { return qsTr("Open in new &tab") }, icon: "tab-new", action: () => placesPane.openInNewTab(loc) },
            { get text() { return qsTr("Open in new &window") }, icon: "window-new", action: () => Ops.newWindow(loc) }
        ]
        if (loc.startsWith("/") && loc !== Places.trash) {
            entries.push({ separator: true })
            entries.push(Places.isPinned(loc)
                ? { get text() { return qsTr("&Unpin from Quick access") }, icon: "window-unpin", action: () => Places.unpin(loc) }
                : { get text() { return qsTr("Pin to &Quick access") }, icon: "window-pin", action: () => Places.pin(loc) })
            entries.push({ get text() { return qsTr("Open in &Terminal") }, icon: "utilities-terminal-symbolic", action: () => System.openTerminal(loc) })
            if (device !== "") {
                entries.push({ get text() { return qsTr("E&ject") }, icon: "media-eject",
                    get enabled() { return Places.drives.some(d => d.mounted && d.path === loc && d.device === device) },
                    action: () => Places.eject(device) })
            }
            entries.push({ separator: true })
            entries.push({ get text() { return qsTr("P&roperties") }, icon: "document-properties", action: () => Ops.showProperties([loc]) })
        }
        if (loc === Places.trash) {
            entries.push({ separator: true })
            entries.push({ get text() { return qsTr("&Empty Recycle Bin") }, icon: "trash-empty", action: () => placesPane.emptyTrashRequested() })
        }
        return entries
    }

    Entry { icon.name: "go-home"; text: qsTr("Home"); location: "home:" }
    Item { width: 1; height: 8 }
    Repeater {
        model: Places.quickAccess
        delegate: Entry {
            required property var modelData
            icon.name: modelData.icon
            text: modelData.name
            location: modelData.path
            pinned: true
        }
    }
    Rectangle { width: placesPane.rowWidth; height: 1; color: Theme.divider }
    Entry { icon.name: "computer"; text: qsTr("This PC"); location: "thispc:" }
    Repeater {
        model: Places.drives
        delegate: Entry {
            required property var modelData
            icon.name: modelData.icon
            text: modelData.name
            location: modelData.path
            volume: modelData.volume || ""
            device: modelData.mounted && modelData.removable ? modelData.device : ""
            opacity: modelData.mounted ? 1 : 0.7
            indent: 16
        }
    }
    Entry { icon.name: "user-home"; text: Places.userName; location: Places.home; indent: 16 }
    Rectangle { width: placesPane.rowWidth; height: 1; color: Theme.divider }
    Entry { icon.name: "user-trash"; text: qsTr("Recycle Bin"); location: Places.trash }
}
