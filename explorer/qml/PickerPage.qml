// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later


pragma ComponentBehavior: Bound

import QtQuick
import Vela.Controls
import "viewkeys.js" as ViewKeys

// The navigation surface is shared with Files. Input ends in the picker
// controller, including double-click, touch and keyboard activation.
PageLayout {
    id: page
    required property var controller
    required property var locations
    readonly property var activeView: contentView.item
    required property MenuStack menus
    required property bool blocked
    readonly property var model: controller.folder
    readonly property string location: model.path
    readonly property bool isFolder: location.startsWith("/")
    readonly property bool isTrash: false
    readonly property var win: null // Column widths belong to this dialog.
    readonly property bool showHidden: model.showHidden
    readonly property string title: isFolder ? locations.displayName(location) : ""
    readonly property bool viewFocused: keys.activeFocus
    readonly property Item focusTarget: keys
    readonly property bool canGoBack: history.canGoBack
    readonly property bool canGoForward: history.canGoForward
    readonly property bool canGoUp: isFolder && location !== "/"
    property string viewMode: "details"
    property bool firstVisit: true
    property bool draftingLocation: false
    property int traversal: 0
    readonly property bool canNavigate: !blocked && (!controller.busy || controller.visiting)
    signal newFolder()
    signal focusAfterVisit(bool first)

    function focusView() { if (!blocked) keys.forceActiveFocus() }
    function navigate(path, direction = 0) {
        if (!canNavigate) return
        draftingLocation = false
        traversal = direction
        controller.go(path)
    }
    function enterAddress(text) { navigate(text) }
    function back() { if (canGoBack) navigate(history.previous, -1) }
    function forward() { if (canGoForward) navigate(history.next, 1) }
    function up() { if (canGoUp) navigate(location.substring(0, location.lastIndexOf("/")) || "/") }
    function refresh() { model.reload() }
    function search(text) { model.search = text }
    function focusAddress() { address.focusAddress() }
    function focusSearch() { address.focusSearch() }
    function pressItem(row, button, modifiers) { selection.pressItem(row, button, modifiers) }
    function releaseItem(row, button, modifiers) { selection.releaseItem(row, button, modifiers) }
    function activate(row) {
        // A double-click delivers its final release after activation.
        // Do not turn that release into a second selection while the
        // controller validates the first one on a worker.
        selection.pendingSingle = ""
        if (row < 0 || row >= model.count || blocked || !canNavigate) return
        if (model.isDirAt(row)) {
            navigate(model.pathAt(row))
        } else if (!controller.busy) {
            if (!model.isSelected(row)) model.select(row)
            controller.accept()
        }
    }
    function zoom(delta) {
        const modes = ["details", "small", "medium", "large"]
        viewMode = modes[Math.max(0, Math.min(modes.length - 1, modes.indexOf(viewMode) + (delta > 0 ? 1 : -1)))]
    }
    onViewModeChanged: {
        focusView()
        Qt.callLater(() => { if (page.activeView && model.currentIndex >= 0) page.activeView.ensureVisible(model.currentIndex) })
    }

    LocationHistory { id: history }
    Connections {
        target: page.model
        function onPathAppeared(row, rename) { page.activeView?.ensureVisible(row) }
    }
    Connections {
        target: page.controller
        function onErrorChanged() {
            if (page.controller.error) page.traversal = 0
        }
        function onEntered(path) {
            if (page.traversal < 0 && history.previous === path)
                history.back()
            else if (page.traversal > 0 && history.next === path)
                history.forward()
            else
                history.visit(path)
            page.traversal = 0
            const keepAddress = page.draftingLocation && address.editing
            if (!keepAddress) address.editing = false
            address.resetSearch()
            selection.typed = ""
            selection.pendingSingle = ""
            const first = page.firstVisit
            page.firstVisit = false
            if (!keepAddress) page.focusAfterVisit(first)
        }
    }
    FolderSelection {
        id: selection
        folder: page.model
        view: page.activeView
        onFocusRequested: page.focusView()
    }

    header: AddressBar {
        id: address
        enabled: !page.blocked
        onLocationEdited: {
            if (!page.controller.visiting) return
            page.traversal = 0
            page.controller.cancelVisit()
            page.draftingLocation = page.controller.visiting
        }
        places: page.locations
        tab: page
        chooser: true
        width: parent.width
    }
    commands: Item {
        enabled: !page.blocked
        width: parent.width
        height: 44
        Row {
            id: leftCommands
            spacing: 4
            anchors { left: parent.left; leftMargin: 12; verticalCenter: parent.verticalCenter }
            ToolButton {
                icon.name: "folder-new"
                text: qsTr("New folder")
                usable: !page.controller.busy && page.model.exists && !page.model.search
                onClicked: page.newFolder()
            }
        }
        RoleText {
            anchors { left: leftCommands.right; leftMargin: 12; right: rightCommands.left; rightMargin: 12; verticalCenter: parent.verticalCenter }
            role: RoleText.Detail
            horizontalAlignment: Text.AlignHCenter
            elide: Text.ElideMiddle
            text: page.controller.busy && waiting.elapsed ? qsTr("Loading…") : page.controller.options.app
            Accessible.role: Accessible.StaticText
            Accessible.name: text
            Timer {
                id: waiting
                property bool elapsed: false
                interval: 180
                running: page.controller.busy
                onRunningChanged: if (running) elapsed = false
                onTriggered: elapsed = true
            }
        }
        Row {
            id: rightCommands
            spacing: 4
            anchors { right: parent.right; rightMargin: 12; verticalCenter: parent.verticalCenter }
            ToolButton {
                icon.name: "view-hidden"
                usable: page.canNavigate
                checked: page.model.showHidden
                tooltip: qsTr("Show hidden files (Ctrl+H)")
                onClicked: page.model.showHidden = !page.model.showHidden
            }
            ToolButton {
                icon.name: "view-list-details"
                checked: page.viewMode === "details"
                tooltip: qsTr("Details")
                onClicked: page.viewMode = "details"
            }
            ToolButton {
                icon.name: "view-list-icons"
                checked: page.viewMode !== "details"
                tooltip: qsTr("Icons")
                onClicked: page.viewMode = "medium"
            }
        }
    }
    body: FilesLayer {
        anchors.fill: parent
        NavPane {
            id: nav
            // An accessibility action can reach a row under a modal prompt.
            // Keep the destination of New folder fixed until it closes.
            enabled: !page.blocked
            places: page.locations
            chooser: true
            current: page.location
            anchors { top: parent.top; bottom: parent.bottom; left: parent.left }
            width: Math.min(216, Math.max(164, parent.width * 0.235))
            onNavigate: path => page.navigate(path)
            onOpenVolume: volume => {
                if (page.canNavigate) {
                    page.traversal = 0
                    page.draftingLocation = false
                    page.controller.openVolume(volume)
                }
            }
        }
        Rectangle {
            anchors { left: nav.right; top: parent.top; bottom: parent.bottom }
            width: 1
            color: Theme.divider
        }
        Loader {
            id: contentView
            // These rows belong to the previous destination until the
            // visit completes. Keep the address and sidebar available.
            enabled: !page.blocked && !page.controller.busy
            anchors { left: nav.right; leftMargin: 1; right: parent.right; top: parent.top; bottom: parent.bottom }
            sourceComponent: page.viewMode === "details" ? details : icons
        }
        Component { id: details; DetailsView { tab: page; model: page.model; chooser: true } }
        Component { id: icons; IconView { tab: page; model: page.model; chooser: true; mode: page.viewMode } }
        Item {
            id: keys
            objectName: "pickerKeys"
            activeFocusOnTab: true
            Accessible.role: Accessible.List
            Accessible.name: page.title
            Keys.onPressed: event => {
                if (page.blocked || page.controller.busy) return
                event.accepted = true
                const ctrl = event.modifiers & Qt.ControlModifier
                if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) {
                    if (event.isAutoRepeat) return
                    // Ctrl+arrow can move focus without selecting. Space can
                    // leave the cursor on a file the user just deselected.
                    // Enter follows the summary. Only a selected folder
                    // uses Enter for navigation instead of acceptance.
                    const row = page.model.currentIndex
                    if (page.model.selectionCount === 1 && page.model.isSelected(row) && page.model.isDirAt(row))
                        page.navigate(page.model.pathAt(row))
                    else
                        page.controller.accept()
                } else if (ctrl && (event.modifiers & Qt.ShiftModifier)
                           && ViewKeys.viewModeFor(event.key, event.nativeScanCode) !== "") {
                    page.viewMode = ViewKeys.viewModeFor(event.key, event.nativeScanCode)
                } else if (event.key === Qt.Key_Space && page.model.currentIndex >= 0) {
                    if (!event.isAutoRepeat) page.model.toggle(page.model.currentIndex)
                } else if (ctrl && event.key === Qt.Key_A && page.controller.options.multiple) {
                    page.model.selectAll()
                } else if (event.key === Qt.Key_Backspace) {
                    page.up()
                } else {
                    selection.navigation(event)
                }
            }
        }
    }
}
