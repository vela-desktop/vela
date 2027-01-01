// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound

import QtQuick
import Vela.Controls

// Address bar: Back, Forward, Up, Refresh; clickable breadcrumbs (with
// subfolder menus on the chevrons); clicking the empty space or Ctrl+L edits
// the path directly; recursive search field on the right.
Item {
    id: bar
    property var tab
    property bool chooser: false
    signal locationEdited()
    readonly property var operations: chooser ? null : Ops
    property var places: Places
    readonly property var hostWindow: Window.window
    property var pendingMenu: null

    function folderMenu(base, names, opener, keyboard) {
        const entries = names.slice(0, 60).map(n => ({
            text: n.replace(/&/g, "&&"), icon: "folder",
            action: () => bar.tab.navigate((base === "/" ? "" : base) + "/" + n)
        }))
        if (entries.length === 0) entries.push({ text: qsTr("No folders"), enabled: false })
        trail.showMenu(entries, opener, "", keyboard)
    }
    Connections {
        target: bar.chooser ? bar.tab.controller : null
        function onSubfolders(base, names) {
            const menu = bar.pendingMenu
            bar.pendingMenu = null
            if (menu && menu.base === base && menu.opener && menu.opener.visible && bar.visible
                    && menu.where === bar.tab.location && !bar.editing && !bar.hostWindow?.inputBlocked)
                bar.folderMenu(base, names, menu.opener, menu.keyboard)
        }
    }

    height: 48

    function focusAddress() {
        editor.text = tab.isFolder ? tab.location : ""
        editing = true
        editor.forceActiveFocus()
        editor.selectAll()
    }
    function resetSearch() {
        search.text = ""
        searchDelay.stop()
    }
    function focusSearch() {
        search.forceActiveFocus()
        search.selectAll()
    }
    property bool editing: false

    // The path pieces: [{label, location, icon}].
    readonly property var crumbs: {
        const loc = tab.location
        if (loc === "home:") return [{ label: qsTr("Home"), location: "home:", icon: "go-home" }]
        if (loc === "thispc:") return [{ label: qsTr("This PC"), location: "thispc:", icon: "computer" }]
        if (loc === bar.places.trash) return [{ label: qsTr("Recycle Bin"), location: bar.places.trash, icon: "user-trash" }]
        const out = []
        let rest
        if (loc === bar.places.home || loc.startsWith(bar.places.home + "/")) {
            out.push({ label: bar.places.userName, location: bar.places.home, icon: "user-home" })
            rest = loc.slice(bar.places.home.length)
        } else {
            if (!chooser) out.push({ label: qsTr("This PC"), location: "thispc:", icon: "computer" })
            out.push({ label: qsTr("Local Disk"), location: "/" })
            rest = loc
        }
        let path = out[out.length - 1].location === "/" ? "" : out[out.length - 1].location
        for (const part of rest.split("/").filter(p => p !== "")) {
            path += "/" + part
            out.push({ label: part, location: path })
        }
        return out
    }

    Row {
        id: buttons
        x: 8
        anchors.verticalCenter: parent.verticalCenter
        spacing: 2
        ToolButton { icon.name: "go-previous"; tooltip: qsTr("Back (Alt+Left Arrow)"); usable: bar.tab.canGoBack; onClicked: bar.tab.back(); width: 36 }
        ToolButton { icon.name: "go-next"; tooltip: qsTr("Forward (Alt+Right Arrow)"); usable: bar.tab.canGoForward; onClicked: bar.tab.forward(); width: 36 }
        ToolButton { icon.name: "go-up"; tooltip: qsTr("Up (Alt+Up Arrow)"); usable: bar.tab.canGoUp; onClicked: bar.tab.up(); width: 36 }
        ToolButton { icon.name: "view-refresh"; tooltip: qsTr("Refresh (F5)"); onClicked: bar.tab.refresh(); width: 36 }
    }

    Fill {
        id: address
        objectName: "addressField"
        anchors { left: buttons.right; leftMargin: 8; right: searchBox.left; rightMargin: 8; verticalCenter: parent.verticalCenter }
        height: 32
        // Expressive: M3's search bar's full pill on surface container
        // high, outlined in primary (2) only while typing.
        radius: Theme.expressive ? height / 2 : Theme.radius
        color: bar.editing ? Theme.field : addressMouse.containsMouse ? Theme.controlHover : Theme.control
        border.width: Theme.expressive ? (bar.editing ? 2 : 0) : 1
        border.color: bar.editing ? (Theme.expressive ? Theme.primary : Theme.accent) : Theme.controlStroke
        clip: true

        MouseArea {
            id: addressMouse
            anchors.fill: parent
            hoverEnabled: true
            onClicked: bar.focusAddress()
        }

        Breadcrumbs {
            id: trail
            objectName: "addressTrail"
            visible: !bar.editing
            anchors { fill: parent; leftMargin: 4; rightMargin: 4 }
            corner: Theme.nested(address.radius, 3, Theme.radius)
            allowDrops: !bar.chooser
            overflowLabel: qsTr("Parent folders")
            items: bar.crumbs.map(c => ({
                key: c.location, title: c.label, icon: c.icon,
                menuTitle: c.location.startsWith("/") && c.location !== bar.places.trash
                    ? qsTr("Subfolders of %1").arg(c.label) : ""
            }))
            onActivated: key => bar.tab.navigate(key)
            onAlternate: key => { if (!bar.chooser) bar.tab.openInNewTab(key) }
            onDropped: (key, event) => {
                if (bar.chooser || !key.startsWith("/")) {
                    event.accepted = false
                    return
                }
                const act = bar.operations.dropActionFromModifiers()
                bar.operations.drop(event.urls.map(u => u.toString()), key, act)
                event.accept(act === 1 ? Qt.CopyAction : Qt.MoveAction)
            }
            onBranches: (base, opener, keyboard) => {
                if (bar.chooser) {
                    bar.pendingMenu = { base, opener, keyboard, where: bar.tab.location }
                    bar.tab.controller.branches(base)
                } else {
                    bar.folderMenu(base, bar.operations.subfolders(base, bar.tab.showHidden), opener, keyboard)
                }
            }
            onShowMenu: (entries, opener, initial, keyboard) => {
                const p = opener.mapToItem(null, 0, opener.height)
                bar.tab.menus.open(entries, p.x, p.y + 2, { keyboard, initialCommand: initial })
            }
        }

        TextInput {
            id: editor
            objectName: "addressEditor"
            onTextEdited: if (bar.chooser) bar.locationEdited()
            Accessible.name: qsTr("Location")
            visible: bar.editing
            anchors { fill: parent; leftMargin: 10; rightMargin: 10 }
            verticalAlignment: TextInput.AlignVCenter
            color: Theme.text
            selectionColor: Theme.accent
            selectedTextColor: Theme.selectedInk
            font.pixelSize: Theme.fontBody
            selectByMouse: true
            clip: true
            Keys.onShortcutOverride: event => {
                if (event.key === Qt.Key_Escape && activeFocus) event.accepted = true
            }
            Keys.onEscapePressed: { bar.editing = false; bar.tab.focusView() }
            Keys.onReturnPressed: {
                if (bar.chooser) {
                    bar.tab.enterAddress(text)
                    return
                }
                const path = bar.operations.resolve(text, bar.tab.location)
                if (path !== "") {
                    bar.editing = false
                    bar.tab.navigate(path)
                    bar.tab.focusView()
                } else {
                    bar.tab.showError(qsTr("Can't find \"%1\". Check the spelling and try again.").arg(text))
                }
            }
            onActiveFocusChanged: if (!activeFocus) bar.editing = false
        }
    }

    // Search: in this folder and its subfolders.
    Fill {
        id: searchBox
        objectName: "searchBox"
        anchors { right: parent.right; rightMargin: 12; verticalCenter: parent.verticalCenter }
        width: Math.min(280, bar.width * 0.25)
        height: 32
        radius: Theme.expressive ? height / 2 : Theme.radius
        color: search.activeFocus ? Theme.field : searchMouse.containsMouse ? Theme.controlHover : Theme.control
        border.width: Theme.expressive ? (search.activeFocus ? 2 : 0) : 1
        border.color: search.activeFocus ? (Theme.expressive ? Theme.primary : Theme.accent) : Theme.controlStroke
        opacity: bar.tab.isFolder ? 1 : 0.5
        MouseArea {
            id: searchMouse
            anchors.fill: parent
            hoverEnabled: true
            onClicked: search.forceActiveFocus()
        }
        Text {
            visible: search.text === ""
            anchors { left: parent.left; leftMargin: 10; verticalCenter: parent.verticalCenter; right: parent.right; rightMargin: 32 }
            text: qsTr("Search %1").arg(bar.tab.title)
            color: Theme.textSecondary
            font.pixelSize: Theme.fontBody
            elide: Text.ElideRight
        }
        TextInput {
            id: search
            objectName: "searchInput"
            onTextEdited: if (bar.chooser) bar.locationEdited()
            Accessible.name: qsTr("Search %1").arg(bar.tab.title)
            anchors { fill: parent; leftMargin: 10; rightMargin: 32 }
            verticalAlignment: TextInput.AlignVCenter
            enabled: bar.tab.isFolder
            color: Theme.text
            selectionColor: Theme.accent
            selectedTextColor: Theme.selectedInk
            font.pixelSize: Theme.fontBody
            selectByMouse: true
            clip: true
            onTextChanged: searchDelay.restart()
            Keys.onShortcutOverride: event => {
                if (event.key === Qt.Key_Escape && activeFocus) event.accepted = true
            }
            Keys.onEscapePressed: { text = ""; bar.tab.focusView() }
            Keys.onReturnPressed: { searchDelay.stop(); bar.tab.search(text) }
            Timer { id: searchDelay; interval: 350; onTriggered: bar.tab.search(search.text) }
            Connections {
                target: bar.tab
                function onLocationChanged() { bar.resetSearch() }
            }
        }
        Icon {
            anchors { right: parent.right; rightMargin: 10; verticalCenter: parent.verticalCenter }
            name: "edit-find"
            opacity: 0.8
        }
    }
}
