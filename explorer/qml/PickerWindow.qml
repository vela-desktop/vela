// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later


pragma ComponentBehavior: Bound

import QtQuick
import Vela.Controls

AppWindow {
    id: root
    required property var picker
    required property var locations
    objectName: "pickerWindow"
    visible: false
    minimumWidth: 604
    minimumHeight: 388
    width: Math.max(minimumWidth, Math.min(912, Screen.desktopAvailableWidth - 64))
    height: Math.max(minimumHeight, Math.min(604, Screen.desktopAvailableHeight - 80))

    readonly property var request: root.picker.options
    readonly property var model: root.picker.folder
    readonly property bool saving: request.method === "SaveFile"
    readonly property bool batch: request.method === "SaveFiles"
    readonly property bool available: !inputBlocked && !root.picker.busy
    readonly property bool hasOptions: batch || request.choices.length > 0
    readonly property string standardLabel: saving || batch ? qsTr("Save")
        : request.directory ? qsTr("Select folder") : qsTr("Open")
    readonly property string label: request.accept ? request.accept.replace(/_(_|.)/g, "$1") : standardLabel
    readonly property string mnemonic: {
        const match = /_([A-Za-z0-9])/.exec(request.accept.replace(/__/g, ""))
        return match ? "Alt+" + match[1] : ""
    }
    title: request.title || standardLabel
    onClosing: event => {
        event.accepted = false
        root.picker.cancel()
    }

    function choose() {
        if (available && accept.usable && !filename.inputMethodComposing)
            root.picker.accept()
    }
    function newFolder() {
        if (!available || !model.exists || model.search) return
        newName.text = ""
        create.open()
        newName.forceActiveFocus()
    }
    function focusName() {
        filename.forceActiveFocus()
        const dot = filename.text.lastIndexOf(".")
        filename.select(0, dot > 0 ? dot : filename.text.length)
    }
    function summary(selectionVersion) {
        if (model.selectionCount === 1) {
            const path = model.selectedPaths()[0]
            return path.slice(path.lastIndexOf("/") + 1)
        }
        if (model.selectionCount > 1)
            return qsTr("%n items selected", "", model.selectionCount)
        if (batch)
            return qsTr("Save %n files here", "", request.names.length)
        if (request.directory)
            return model.path
        return request.multiple ? qsTr("Select one or more files") : qsTr("Select a file")
    }

    PickerPage {
        id: page
        objectName: "pickerPage"
        anchors.fill: parent
        controller: root.picker
        locations: root.locations
        menus: stack
        blocked: root.inputBlocked
        onNewFolder: root.newFolder()
        onFocusAfterVisit: first => {
            // A user may already be typing a name while a slow lookup
            // completes. Keep the caret and any partial selection intact.
            if (filename.activeFocus || root.inputBlocked) return
            if (first && root.saving) root.focusName()
            else page.focusView()
        }

        footer: Column {
            width: parent.width
            spacing: 8
            topPadding: 8
            bottomPadding: 12

            RoleText {
                visible: text !== ""
                x: 16
                width: parent.width - 32
                id: errorLabel
                text: root.picker.error
                role: RoleText.Label
                Accessible.role: Accessible.AlertMessage
                Accessible.name: text
                onTextChanged: {
                    if (text && typeof errorLabel.Accessible.announce === "function")
                        errorLabel.Accessible.announce(text)
                }
                maximumLineCount: 2
                elide: Text.ElideRight
            }
            Item {
                x: 16
                width: parent.width - 32
                height: Math.max(32, root.saving ? filename.height : 0, filter.visible ? filter.height : 0)
                RoleText {
                    anchors { left: parent.left; right: filter.left; rightMargin: 12; verticalCenter: parent.verticalCenter }
                    visible: !root.saving
                    text: root.summary(root.model.selectionVersion)
                    elide: Text.ElideMiddle
                }
                TextBox {
                    id: filename
                    enabled: !root.inputBlocked
                    objectName: "pickerName"
                    anchors { left: parent.left; right: filter.left; rightMargin: filter.visible ? 12 : 0; verticalCenter: parent.verticalCenter }
                    visible: root.saving
                    placeholderText: qsTr("File name")
                    Accessible.name: placeholderText
                    text: root.picker.name
                    onTextEdited: {
                        root.model.clearSelection()
                        root.picker.name = text
                    }
                    onAccepted: root.choose()
                }
                Choice {
                    id: filter
                    enabled: !root.inputBlocked || root.inputRoute.overlay === filter
                    objectName: "pickerFilter"
                    anchors { right: parent.right; verticalCenter: parent.verticalCenter }
                    model: root.request.filters.map(entry => entry.name)
                    visible: model.length > 0
                    width: visible ? Math.max(184, Math.min(parent.width * 0.4, implicitWidth)) : 0
                    currentIndex: root.picker.filter
                    Accessible.name: qsTr("File type")
                    onChosen: index => root.picker.filter = index
                }
            }
            Item {
                x: 16
                width: parent.width - 32
                height: Math.max(cancel.height, accept.height, grant.visible ? grant.height : 0)
                // Modal overlays intercept pointers, but accessibility actions
                // can target the controls underneath, including the write grant.
                enabled: !root.inputBlocked
                Button {
                    id: more
                    objectName: "pickerOptions"
                    anchors { left: parent.left; verticalCenter: parent.verticalCenter }
                    visible: root.hasOptions
                    width: visible ? Math.min(implicitWidth, parent.width * 0.22) : 0
                    text: qsTr("Options…")
                    onClicked: options.open()
                }
                Switch {
                    id: grant
                    objectName: "allowEditing"
                    anchors { left: more.right; leftMargin: more.visible ? 16 : 0; verticalCenter: parent.verticalCenter }
                    visible: root.request.method === "OpenFile"
                    showLabel: false
                    Accessible.name: qsTr("Allow the app to edit the selection")
                    onToggled: root.picker.writable(checked)
                }
                RoleText {
                    visible: grant.visible
                    anchors { left: grant.right; leftMargin: 8; right: accept.left; rightMargin: 12; verticalCenter: parent.verticalCenter }
                    text: qsTr("Allow editing")
                    elide: Text.ElideRight
                    Accessible.ignored: true
                    TapHandler { onTapped: grant.requestToggle() }
                }
                Button {
                    id: accept
                    objectName: "acceptFile"
                    anchors { right: cancel.left; rightMargin: 8; verticalCenter: parent.verticalCenter }
                    width: Math.min(implicitWidth, parent.width * (grant.visible ? 0.27 : 0.45))
                    text: root.label
                    accent: true
                    usable: !root.picker.busy && root.model.exists
                        && (root.saving ? filename.text.length > 0 : root.request.directory || root.model.selectionCount > 0)
                    onClicked: root.choose()
                }
                Button {
                    id: cancel
                    objectName: "cancelFile"
                    anchors { right: parent.right; verticalCenter: parent.verticalCenter }
                    text: qsTr("Cancel")
                    onClicked: root.picker.cancel()
                }
            }
        }
    }

    NavigationShortcuts {
        targetWindow: root
        scope: page
        enabled: page.canNavigate
        backEnabled: page.canGoBack
        forwardEnabled: page.canGoForward
        onBack: page.back()
        onForward: page.forward()
    }
    component Go: Shortcut {
        enabled: !root.inputBlocked && page.canNavigate
        autoRepeat: false
    }
    Go { sequence: "Ctrl+L"; onActivated: page.focusAddress() }
    Go { sequence: "Ctrl+F"; onActivated: page.focusSearch() }
    Go { sequence: "Ctrl+H"; onActivated: root.model.showHidden = !root.model.showHidden }
    Go { sequence: "Ctrl+Shift+N"; onActivated: if (root.available && root.model.exists && !root.model.search) root.newFolder() }
    Go { sequence: "Alt+Up"; onActivated: page.up() }
    Go { sequence: "F5"; onActivated: page.refresh() }
    Go { sequence: "Ctrl+Return"; onActivated: root.choose() }
    Go { sequence: root.mnemonic; onActivated: root.choose() }
    Shortcut { enabled: !root.inputBlocked; autoRepeat: false; sequence: "Ctrl+W"; onActivated: root.picker.cancel() }
    Shortcut { enabled: !root.inputBlocked; autoRepeat: false; sequence: "Escape"; onActivated: root.picker.cancel() }

    MenuStack {
        id: stack
        anchors.fill: parent
        fill: Theme.flyout
        fallbackFocus: page.focusTarget
    }
    PickerOptions {
        id: options
        activeOverlay: root.inputRoute.overlay
        controller: root.picker
        fallbackFocus: page.focusTarget
    }
    Dialog {
        id: create
        title: qsTr("New folder")
        fallbackFocus: page.focusTarget
        buttons: [{ text: qsTr("Create"), enabled: newName.text.length > 0, accent: true, value: "create" },
                  { text: qsTr("Cancel"), value: "cancel" }]
        TextBox {
            id: newName
            width: parent.width
            placeholderText: qsTr("Folder name")
            Accessible.name: placeholderText
            onAccepted: if (text.length && !inputMethodComposing) create.close("create")
        }
        onChosen: value => { if (value === "create") root.picker.makeFolder(newName.text) }
    }
    Dialog {
        id: overwrite
        property string path
        title: qsTr("Replace the existing file?")
        text: qsTr("A file already exists at %1. Saving here will replace it.").arg(path)
        fallbackFocus: filename
        // The key used to submit the name must not also approve replacement.
        buttons: [{ text: qsTr("Replace"), value: "replace" },
                  { text: qsTr("Cancel"), accent: true, value: "cancel" }]
        onChosen: value => { if (value === "replace") root.picker.replace() }
    }
    Connections {
        target: root.picker
        function onConfirmReplace(path) {
            overwrite.path = path
            overwrite.open()
        }
    }
}
