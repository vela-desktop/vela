// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtQuick.Controls.Basic as C
import Vela.Controls

// Three file dialogs, for the desktop and for Explorer (which asks for
// them through the shell's socket), like Windows 11:
// - Share: to nearby devices (KDE Connect), by mail, via Bluetooth;
// - "Choose another app": suggested apps and all the others, "Just once" or
//   "Always" (it becomes the default app for that file type);
// - New > Shortcut: the two-step wizard (the item, then the name).
Window {
    id: root
    visible: false
    // The dialog with room for its shadow around it (docs/visual-coherence.md
    // §6.9).
    readonly property real room: shadow.reach
    width: room + motion.width + room
    height: room + motion.height + room
    color: "transparent"

    property string mode: "" // "share", "openWith" or "shortcut"
    // Share
    property var paths: []
    // Choose another app
    property string path: ""
    property var suggested: []
    property var others: []
    property string chosen: ""
    // What the search keeps of both, each with its group.
    property var apps: []
    // New shortcut
    property string folder: ""
    property string folderKey: ""
    property int step: 0
    property string error: ""

    Connections {
        target: Menus
        function onShareRequested(paths, screen) { root.openShare(paths, screen) }
        function onOpenWithRequested(path, screen) { root.openWith(path, screen) }
        function onNewShortcutRequested(folder, screen, directoryId) { root.openShortcut(folder, screen, directoryId) }
    }
    // From Explorer too.
    Connections {
        target: Shell
        function onShareRequested(paths) { root.openShare(paths, Shell.primaryScreen) }
        function onOpenWithRequested(path) { root.openWith(path, Shell.primaryScreen) }
        function onNewShortcutRequested(folder, screen, directoryId) { root.openShortcut(folder, screen, directoryId) }
        function onShareOnScreenRequested(paths, screen) { root.openShare(paths, screen) }
        function onOpenWithOnScreenRequested(path, screen) { root.openWith(path, screen) }
    }

    function show(screen) {
        Shell.placeOnScreen(root, screen || Shell.primaryScreen)
        visible = true
        motion.open()
        panel.forceActiveFocus()
    }
    function close() {
        motion.close()
    }
    function openShare(list, screen) {
        paths = list
        mode = "share"
        FileActions.findDevices()
        show(screen)
    }
    function openWith(file, screen) {
        path = file
        suggested = Apps.appsForFile(file)
        const ids = suggested.map(a => a.id)
        others = Apps.allApps().filter(a => ids.indexOf(a.id) < 0)
        chosen = suggested.length > 0 ? suggested[0].id : ""
        appSearch.text = ""
        filterApps()
        mode = "openWith"
        show(screen)
        appSearch.forceActiveFocus()
    }
    // The apps that match what is typed, the strongest first in each group
    // and the strongest of all chosen: the buttons, and Enter, never open an
    // app out of sight.
    function filterApps() {
        const searching = appSearch.text.trim() !== ""
        const found = searching ? Apps.search(appSearch.text) : []
        const rank = new Map(found.map((id, i) => [id, i]))
        const kept = (list, group) => {
            const rows = list.map(a => ({ id: a.id, name: a.name, icon: a.icon, group: group }))
            return searching ? rows.filter(a => rank.has(a.id)).sort((a, b) => rank.get(a.id) - rank.get(b.id)) : rows
        }
        apps = kept(suggested, "suggested").concat(kept(others, "other"))
        if (searching) {
            const best = apps.reduce((a, b) => a && rank.get(a.id) <= rank.get(b.id) ? a : b, null)
            chosen = best ? best.id : ""
        } else if (chosen === "" && suggested.length > 0) {
            chosen = suggested[0].id
        }
        appList.positionViewAtBeginning()
        const row = apps.findIndex(a => a.id === chosen)
        if (row > 0) appList.positionViewAtIndex(row, ListView.Contain)
    }
    function openShortcut(dir, screen, directoryId) {
        folder = dir
        // Legacy Files requests have no key. Capture it once at opening.
        folderKey = directoryId || FileActions.directoryId(dir)
        step = 0
        error = ""
        targetField.text = ""
        nameField.text = ""
        mode = "shortcut"
        show(screen)
        targetField.forceActiveFocus()
    }
    function launchChosen(always) {
        if (chosen === "") return
        if (always) FileActions.setDefaultApp(chosen, path)
        Apps.launchWithFile(chosen, "file://" + encodeURI(path).replace(/#/g, "%23").replace(/\?/g, "%3F"))
        close()
    }
    function shortcutNext() {
        if (step === 0) {
            if (targetField.text.trim() === "") return
            error = ""
            nameField.text = FileActions.shortcutName(targetField.text, folder)
            step = 1
            nameField.forceActiveFocus()
            nameField.selectAll()
            return
        }
        if (nameField.text.trim() === "") return
        const result = FileActions.createShortcut(folder, targetField.text, nameField.text, folderKey)
        if (result !== "") {
            error = result
            step = 0
            targetField.forceActiveFocus()
            return
        }
        close()
    }

    // In the center of the output: from window to output coordinates (menus).
    function screenPoint(item, x, y) {
        const p = item.mapToItem(null, x, y)
        return Qt.point((Screen.width - root.width) / 2 + p.x, (Screen.height - root.height) / 2 + p.y)
    }

    onActiveChanged: {
        if (!active && motion.opened && !Menus.isOpen) {
            close()
        }
    }

    component Title: Text {
        width: parent.width
        color: Theme.text
        font.pixelSize: 20
        font.weight: Font.DemiBold
        wrapMode: Text.WordWrap
    }
    component Section: Text {
        color: Theme.text
        font.pixelSize: Theme.fontBody
        font.weight: Font.DemiBold
        topPadding: 8
    }
    component Note: Text {
        width: parent.width
        color: Theme.textSecondary
        font.pixelSize: Theme.fontBody
        wrapMode: Text.WordWrap
    }
    // A row with an icon (Share targets, apps); `checked`, the chosen app.
    component Choice: ListItem {
        id: choice
        width: parent.width
        height: 40
        Rectangle {
            visible: choice.checked
            anchors.verticalCenter: parent.verticalCenter
            width: 3
            height: 16
            radius: 1.5
            color: Theme.accentFill
        }
        Icon {
            x: 10
            anchors.verticalCenter: parent.verticalCenter
            name: choice.icon.name
            size: 24
        }
        Text {
            x: 44
            width: parent.width - 52
            anchors.verticalCenter: parent.verticalCenter
            text: choice.text
            color: Theme.text
            font.pixelSize: Theme.fontBody
            elide: Text.ElideRight
        }
    }

    // A click in the shadow's room closes it, like a click outside.
    ShadowRoom {
        panels: [panel]
        onOutside: root.close()
    }

    // It grows in from 1.05, like Windows 11's dialogs, and fades out; its
    // size is the page's.
    PanelMotion {
        id: motion
        x: root.room
        y: root.room
        width: root.mode === "openWith" ? 440 : root.mode === "shortcut" ? 500 : 420
        height: (root.mode === "share" ? share.height : root.mode === "openWith" ? openWith.height : shortcut.height) + 48
        scaleFrom: 1.05
        duration: Theme.normal
        onClosed: {
            root.visible = false
            root.mode = ""
        }

        Shadow {
            id: shadow
            target: panel
            depth: Theme.shadow.dialog
        }

        Rectangle {
            id: panel
            anchors.fill: parent
            radius: Theme.radiusOverlay
            color: Theme.dialog
            border.width: 1
            border.color: Theme.stroke
            focus: true
            Keys.onEscapePressed: root.close()

            // Close, at the top right.
            Fill {
                anchors { right: parent.right; top: parent.top; margins: 8 }
                width: 32
                height: 32
                radius: Theme.nested(Theme.radiusOverlay, 8, Theme.radius) // 8 inside the dialog
                color: closeMouse.containsMouse ? "#c42b1c" : "#00c42b1c"
                Text {
                    anchors.centerIn: parent
                    text: "✕"
                    color: closeMouse.containsMouse ? "white" : Theme.text
                    font.pixelSize: 12
                }
                MouseArea {
                    id: closeMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    onClicked: root.close()
                }
            }

            // ---------------------------------------------------------- Share --
            Column {
                id: share
                visible: root.mode === "share"
                x: 24
                y: 24
                width: parent.width - 48
                spacing: 8

                Title { text: qsTr("Share") }
                Row {
                    spacing: 10
                    Icon {
                        size: 32
                        source: root.paths.length === 1 ? Theme.fileIcons + encodeURIComponent(FileActions.iconFor(root.paths[0])) : Theme.icons + "document-multiple"
                    }
                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        width: share.width - 42
                        text: root.paths.length === 1 ? root.paths[0].substring(root.paths[0].lastIndexOf("/") + 1) : root.paths.length + qsTr(" items")
                        color: Theme.text
                        font.pixelSize: Theme.fontBody
                        elide: Text.ElideMiddle
                    }
                }

                Section { text: qsTr("Nearby sharing") }
                Note {
                    visible: !FileActions.canKdeConnect()
                    text: qsTr("To send files to your phone or another computer, install KDE Connect and pair them.")
                }
                Note {
                    visible: FileActions.canKdeConnect() && FileActions.devices.length === 0
                    text: FileActions.searching ? qsTr("Looking for devices...")
                        : qsTr("No devices nearby. Pair your phone or computer with KDE Connect.")
                }
                Flow {
                    width: parent.width
                    spacing: 8
                    Repeater {
                        model: FileActions.devices
                        delegate: Fill {
                            id: device
                            required property var modelData
                            width: 112
                            height: 92
                            radius: Theme.radius
                            color: deviceMouse.containsMouse ? Theme.subtleHover : Theme.control
                            border.width: 1
                            border.color: Theme.stroke
                            Icon {
                                anchors { horizontalCenter: parent.horizontalCenter; top: parent.top; topMargin: 14 }
                                name: "smartphone"
                                size: 32
                            }
                            Text {
                                anchors { horizontalCenter: parent.horizontalCenter; bottom: parent.bottom; bottomMargin: 12 }
                                width: parent.width - 12
                                text: device.modelData.name
                                color: Theme.text
                                font.pixelSize: Theme.fontCaption
                                horizontalAlignment: Text.AlignHCenter
                                elide: Text.ElideRight
                            }
                            MouseArea {
                                id: deviceMouse
                                anchors.fill: parent
                                hoverEnabled: true
                                onClicked: {
                                    FileActions.sendToDevice(device.modelData.id, root.paths)
                                    root.close()
                                }
                            }
                        }
                    }
                }

                Section { text: qsTr("Share using") }
                Choice {
                    visible: FileActions.canEmail()
                    icon.name: "mail-message-new"
                    text: qsTr("Email")
                    onClicked: { FileActions.sendByEmail(root.paths); root.close() }
                }
                Note {
                    visible: !FileActions.canEmail()
                    text: qsTr("No apps to share with.")
                }
            }

            // -------------------------------------------- Choose another app --
            Column {
                id: openWith
                visible: root.mode === "openWith"
                x: 24
                y: 24
                width: parent.width - 48
                spacing: 8

                Title {
                    width: parent.width - 32
                    text: qsTr("Select an app to open this file") + (FileActions.extension(root.path) !== "" ? " " + FileActions.extension(root.path) : "")
                }
                Note { text: FileActions.typeName(root.path) }

                MenuTextBox {
                    id: appSearch
                    objectName: "appSearch"
                    width: parent.width
                    placeholderText: qsTr("Search apps")
                    mapToScreen: (x, y) => root.screenPoint(appSearch, x, y)
                    onTextChanged: if (root.mode === "openWith") root.filterApps()
                    onAccepted: if (root.chosen !== "") root.launchChosen(false)
                    Keys.onUpPressed: event => {
                        if (root.apps.length === 0) return
                        const cur = root.apps.findIndex(a => a.id === root.chosen)
                        const next = cur <= 0 ? root.apps.length - 1 : cur - 1
                        root.chosen = root.apps[next].id
                        appList.positionViewAtIndex(next, ListView.Contain)
                        event.accepted = true
                    }
                    Keys.onDownPressed: event => {
                        if (root.apps.length === 0) return
                        const cur = root.apps.findIndex(a => a.id === root.chosen)
                        const next = cur < 0 || cur >= root.apps.length - 1 ? 0 : cur + 1
                        root.chosen = root.apps[next].id
                        appList.positionViewAtIndex(next, ListView.Contain)
                        event.accepted = true
                    }
                }
                ListView {
                    id: appList
                    objectName: "appList"
                    width: parent.width
                    height: 340
                    clip: true
                    boundsBehavior: Flickable.StopAtBounds
                    WheelScroll {}
                    C.ScrollBar.vertical: C.ScrollBar { policy: C.ScrollBar.AsNeeded }
                    spacing: 2
                    model: root.apps
                    section.property: "group"
                    section.delegate: Section {
                        required property string section
                        text: section === "suggested" ? qsTr("Suggested apps") : qsTr("Other apps")
                        bottomPadding: 6
                    }
                    delegate: Choice {
                        required property var modelData
                        objectName: "app:" + modelData.id
                        width: ListView.view ? ListView.view.width : 0
                        icon.name: modelData.icon
                        text: modelData.name
                        checked: root.chosen === modelData.id
                        onClicked: root.chosen = modelData.id
                        onDoubleClicked: { root.chosen = modelData.id; root.launchChosen(false) }
                    }
                    Note {
                        visible: appList.count === 0
                        y: 8
                        text: qsTr("No apps match your search.")
                    }
                }
                Row {
                    anchors.right: parent.right
                    spacing: 8
                    Button { text: qsTr("Always"); accent: true; usable: root.chosen !== ""; onClicked: root.launchChosen(true) }
                    Button { text: qsTr("Just once"); usable: root.chosen !== ""; onClicked: root.launchChosen(false) }
                }
            }

            // ------------------------------------------------ New shortcut --
            Column {
                id: shortcut
                visible: root.mode === "shortcut"
                x: 24
                y: 24
                width: parent.width - 48
                spacing: 10

                Title {
                    width: parent.width - 32
                    text: root.step === 0 ? qsTr("What item would you like to create a shortcut for?") : qsTr("What would you like to name the shortcut?")
                }
                Note {
                    visible: root.step === 0
                    text: qsTr("You can create shortcuts to files, folders and programs, on this computer or on a network, and to Internet addresses.")
                }
                Text {
                    text: root.step === 0 ? qsTr("Type the location of the item:") : qsTr("Type a name for this shortcut:")
                    color: Theme.text
                    font.pixelSize: Theme.fontBody
                }
                MenuTextBox {
                    id: targetField
                    visible: root.step === 0
                    width: parent.width
                    mapToScreen: (x, y) => root.screenPoint(targetField, x, y)
                    onAccepted: root.shortcutNext()
                }
                MenuTextBox {
                    id: nameField
                    visible: root.step === 1
                    width: parent.width
                    mapToScreen: (x, y) => root.screenPoint(nameField, x, y)
                    onAccepted: root.shortcutNext()
                }
                Text {
                    visible: root.error !== ""
                    width: parent.width
                    text: root.error
                    color: Theme.light ? "#c42b1c" : "#ff99a4"
                    font.pixelSize: Theme.fontCaption
                    wrapMode: Text.WordWrap
                }
                Item { width: 1; height: 8 }
                Row {
                    anchors.right: parent.right
                    spacing: 8
                    Button {
                        text: root.step === 0 ? qsTr("Next") : qsTr("Finish")
                        accent: true
                        usable: (root.step === 0 ? targetField.text : nameField.text).trim() !== ""
                        onClicked: root.shortcutNext()
                    }
                    Button {
                        text: root.step === 0 ? qsTr("Cancel") : qsTr("Back")
                        onClicked: {
                            if (root.step === 0) {
                                root.close()
                            } else {
                                root.step = 0
                                targetField.forceActiveFocus()
                            }
                        }
                    }
                }
            }
        }
    }
}
