// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound

import QtQuick
import QtCore
import Vela.Controls

// Explorer's window: tabs at the top (Ctrl+T, Ctrl+W, middle click on a
// folder), the open tab below. Menus, dialogs and copy progress live here too.
Window {
    id: root
    width: 1180
    height: 720
    minimumWidth: 640
    minimumHeight: 420
    visible: false // main.cpp installs the scene graph check before showing the window
    // Opaque even with a see-through theme (Window Glass): as in Lowell137's
    // fork, and Qt draws the half-transparent toolbar (disabled buttons,
    // dividers) washed out over a see-through window.
    color: Qt.rgba(Theme.background.r, Theme.background.g, Theme.background.b, 1)
    title: current ? current.title + qsTr(" - File Explorer") : qsTr("File Explorer")

    onActiveChanged: Theme.windowActive = active
    onClosing: close => {
        if (inputBlocked) {
            close.accepted = false
            return
        }
        if (Ops.activeJobCount > 0) {
            close.accepted = false
            openPrompt(activeTransfersDialog.get())
        }
    }

    // --- preferences, remembered across launches ---
    Settings {
        id: settings
        property string viewModes: "{}" // folder -> view
        property bool showHidden: false
        property real navWidth: 240
        property string pane: "" // on the right: "", "preview" or "details"
        property real paneWidth: 320
        property real colNameWidth: 0
        property real colDateWidth: 160
        property real colTypeWidth: 170
        property real colSizeWidth: 100
        property real colPathWidth: 260
    }
    property alias showHidden: settings.showHidden
    property alias navWidth: settings.navWidth
    property alias pane: settings.pane
    property alias paneWidth: settings.paneWidth
    property alias colNameWidth: settings.colNameWidth
    property alias colDateWidth: settings.colDateWidth
    property alias colTypeWidth: settings.colTypeWidth
    property alias colSizeWidth: settings.colSizeWidth
    property alias colPathWidth: settings.colPathWidth
    // Alt+P and Alt+Shift+P: the preview or details pane, or nothing.
    function togglePane(mode) { pane = pane === mode ? "" : mode }
    property var viewModes: {
        try {
            const parsed = JSON.parse(settings.viewModes)
            return parsed && typeof parsed === "object" ? parsed : ({})
        } catch (e) {
            return ({})
        }
    }
    function viewModeFor(location) {
        if (viewModes[location]) return viewModes[location]
        if (Places.isMediaFolder(location)) return "large"
        return "details"
    }
    function setViewMode(location, mode) {
        const copy = Object.assign({}, viewModes)
        copy[location] = mode
        viewModes = copy
        settings.viewModes = JSON.stringify(copy)
    }

    // --- tabs ---
    property var tabs: []
    property int currentIndex: 0
    // Publishing the list and repairing the index is one operation.
    // Avoid a transient switch that would cancel the active view's request.
    property var retainedTab: null
    readonly property var current: retainedTab || tabs[currentIndex] || null

    function replaceTabs(next, active) {
        retainedTab = active
        tabs = next
        currentIndex = Math.max(0, next.indexOf(active))
        retainedTab = null
    }

    function newTab(location, select) {
        const tab = tabComponent.createObject(pages, { location: location })
        tab.navigate(location, select)
        tabs = tabs.concat([tab])
        currentIndex = tabs.length - 1
    }
    function closeTab(index) {
        if (index < 0 || index >= tabs.length) return
        const activeTab = current
        if (tabs.length === 1 && Ops.activeJobCount > 0) {
            openPrompt(activeTransfersDialog.get())
            return
        }
        const tab = tabs[index]
        const rest = tabs.slice()
        rest.splice(index, 1)
        replaceTabs(rest, activeTab !== tab ? activeTab : rest[Math.min(index, rest.length - 1)] || null)
        tab.destroy()
        if (tabs.length === 0)
            Qt.quit()
    }
    function moveTab(from, to) {
        if (from === to || from < 0 || to < 0 || from >= tabs.length || to >= tabs.length) return
        const activeTab = tabs[currentIndex]
        const next = tabs.slice()
        const moved = next.splice(from, 1)[0]
        next.splice(to, 0, moved)
        replaceTabs(next, activeTab)
    }
    // A delegate belongs to a position for only one layout. Keep both
    // endpoints until the queued move and resolve them in the live order.
    function queueTabMove(source, destination) {
        Qt.callLater(() => root.moveTab(root.tabs.indexOf(source), root.tabs.indexOf(destination)))
    }

    function tabEntries(tab) {
        const run = command => () => {
            const index = root.tabs.indexOf(tab)
            if (index >= 0)
                command(index)
        }
        return [
            { text: qsTr("&Duplicate tab"), icon: "tab-duplicate",
              action: run(() => root.newTab(tab.location, "")) },
            { text: qsTr("Move to new &window"), icon: "window-new", action: run(() => {
                if (Ops.newWindow(tab.location))
                    root.closeTab(root.tabs.indexOf(tab))
            }) },
            { separator: true },
            { text: qsTr("&Close tab"), icon: "tab-close", shortcut: "Ctrl+W",
              action: run(index => root.closeTab(index)) },
            { text: qsTr("Close &other tabs"), enabled: root.tabs.length > 1, action: run(() => {
                for (let i = root.tabs.length - 1; i >= 0; --i) {
                    if (root.tabs[i] !== tab)
                        root.closeTab(i)
                }
            }) }
        ]
    }
    onCurrentChanged: {
        if (current && !inputBlocked) current.focusView()
    }
    onCurrentIndexChanged: {
        ensureActiveTabVisible()
    }
    function ensureActiveTabVisible() {
        const x0 = currentIndex * (tabRow.tabWidth + tabRow.spacing)
        const x1 = x0 + tabRow.tabWidth
        if (x0 < tabFlick.contentX) tabFlick.contentX = x0
        else if (x1 > tabFlick.contentX + tabFlick.width) tabFlick.contentX = Math.max(0, x1 - tabFlick.width)
    }
    Component.onCompleted: {
        if (typeof StartLocations !== "undefined" && StartLocations && StartLocations.length > 0) {
            for (let i = 0; i < StartLocations.length; ++i) {
                newTab(StartLocations[i].location, StartLocations[i].select || "")
            }
            currentIndex = 0
        } else {
            newTab(StartLocation, StartSelection)
        }
    }

    Component {
        id: tabComponent
        TabPage {
            anchors.fill: parent
            menus: menuLayer
            win: root
            visible: root.current === this
        }
    }

    // Eject (from any tab): the error only once.
    Connections {
        target: Places
        function onEjected(error) { if (error !== "") root.showError(error) }
    }

    // Back and Forward: Alt+arrows, the keyboard's Back/Forward keys and the
    // mouse's side buttons (common/src/navigationbuttons.cpp), whatever has the
    // focus.
    NavigationShortcuts {
        backEnabled: !root.inputBlocked
        forwardEnabled: !root.inputBlocked
        onBack: if (root.current) root.current.back()
        onForward: if (root.current) root.current.forward()
    }
    Shortcut { enabled: !root.inputBlocked; autoRepeat: false; sequence: "Ctrl+T"; onActivated: root.newTab("home:", "") }
    Shortcut { enabled: !root.inputBlocked; autoRepeat: false; sequence: "Ctrl+W"; onActivated: root.closeTab(root.currentIndex) }
    Shortcut { enabled: !root.inputBlocked; autoRepeat: false; sequence: "Ctrl+Tab"; onActivated: root.currentIndex = (root.currentIndex + 1) % root.tabs.length }
    Shortcut { enabled: !root.inputBlocked; autoRepeat: false; sequence: "Ctrl+Shift+Tab"; onActivated: root.currentIndex = (root.currentIndex + root.tabs.length - 1) % root.tabs.length }
    Shortcut { enabled: !root.inputBlocked; autoRepeat: false; sequence: "Ctrl+N"; onActivated: Ops.newWindow(root.current ? root.current.location : "") }
    Shortcut { enabled: !root.inputBlocked; autoRepeat: false; sequences: ["Ctrl+L", "Alt+D", "F4"]; onActivated: if (root.current) root.current.focusAddress() }
    Shortcut { enabled: !root.inputBlocked; autoRepeat: false; sequences: ["Ctrl+F", "Ctrl+E", "F3"]; onActivated: if (root.current) root.current.focusSearch() }

    // --- the tabs, at the top ---
    Item {
        id: strip
        enabled: !root.inputBlocked
        anchors { left: parent.left; right: parent.right; top: parent.top }
        height: 40

        Flickable {
            id: tabFlick
            anchors { left: parent.left; leftMargin: 8; right: addTabButton.left; rightMargin: 4; bottom: parent.bottom }
            height: 34
            contentWidth: tabRow.width
            onWidthChanged: Qt.callLater(root.ensureActiveTabVisible)
            onContentWidthChanged: Qt.callLater(root.ensureActiveTabVisible)
            contentHeight: height
            clip: true
            interactive: contentWidth > width
            boundsBehavior: Flickable.StopAtBounds

            WheelScroll { strip: true }

            Row {
                id: tabRow
                anchors.bottom: parent.bottom
                spacing: 2
                readonly property real tabWidth: Math.max(120, Math.min(240, (tabFlick.width - Math.max(0, root.tabs.length - 1) * spacing) / Math.max(1, root.tabs.length)))

                Repeater {
                    model: root.tabs
                    delegate: Fill {
                        id: tabButton
                        objectName: "fileTab:" + index
                        required property var modelData
                        required property int index
                        readonly property bool active: root.currentIndex === index
                        width: tabRow.tabWidth
                        height: 34
                        radius: 0
                        topLeftRadius: Theme.radiusOverlay
                        topRightRadius: Theme.radiusOverlay
                        color: active ? Theme.layer : tabMouse.containsMouse ? Theme.hoverLayer : Theme.restLayer
                        // While dragged the tab only slides; the order changes
                        // once, on release: a new `tabs` array rebuilds every
                        // delegate, this MouseArea included.
                        property real dragOffset: 0
                        z: tabMouse.draggingTab ? 1 : 0
                        transform: Translate { x: tabButton.dragOffset }
                        Accessible.role: Accessible.PageTab
                        Accessible.name: tabButton.modelData.title
                        Accessible.selected: active
                        Accessible.onPressAction: {
                            const position = root.tabs.indexOf(tabButton.modelData)
                            if (position >= 0 && !root.inputBlocked)
                                root.currentIndex = position
                        }
                        Icon {
                            x: 12
                            anchors.verticalCenter: parent.verticalCenter
                            size: 16
                            source: Theme.fileIcons + encodeURIComponent(tabButton.modelData.icon)
                        }
                        Text {
                            x: 36
                            width: parent.width - 72
                            anchors.verticalCenter: parent.verticalCenter
                            text: tabButton.modelData.title
                            color: Theme.text
                            font.pixelSize: Theme.fontCaption + 1
                            elide: Text.ElideRight
                        }
                        MouseArea {
                            id: tabMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            acceptedButtons: Qt.LeftButton | Qt.MiddleButton | Qt.RightButton
                            preventStealing: true
                            // In scene coordinates: the tab moves under the pointer.
                            property real pressX: 0
                            property bool draggingTab: false
                            onPressed: mouse => {
                                pressX = mapToItem(null, mouse.x, 0).x
                                draggingTab = false
                                tabButton.dragOffset = 0
                                if (mouse.button === Qt.LeftButton) root.currentIndex = tabButton.index
                            }
                            onPositionChanged: mouse => {
                                if (!(mouse.buttons & Qt.LeftButton) || root.tabs.length <= 1) return
                                const dx = mapToItem(null, mouse.x, 0).x - pressX
                                if (!draggingTab && Math.abs(dx) < 10) return
                                draggingTab = true
                                tabButton.dragOffset = Math.max(-tabButton.x, Math.min(tabRow.width - tabButton.x - tabButton.width, dx))
                            }
                            onReleased: {
                                if (!draggingTab) return
                                // draggingTab stays true until after the click
                                // that may follow, so that click is ignored.
                                const stride = tabRow.tabWidth + tabRow.spacing
                                const from = tabButton.index
                                const to = Math.max(0, Math.min(root.tabs.length - 1, Math.round((tabButton.x + tabButton.dragOffset) / stride)))
                                tabButton.dragOffset = 0
                                if (to !== from) root.queueTabMove(tabButton.modelData, root.tabs[to])
                                else Qt.callLater(() => { tabMouse.draggingTab = false })
                            }
                            onCanceled: {
                                draggingTab = false
                                tabButton.dragOffset = 0
                            }
                            onClicked: mouse => {
                                if (draggingTab) return
                                if (mouse.button === Qt.MiddleButton) {
                                    root.closeTab(tabButton.index)
                                } else if (mouse.button === Qt.RightButton) {
                                    const p = mapToItem(null, mouse.x, mouse.y)
                                    menuLayer.open(root.tabEntries(tabButton.modelData), p.x, p.y)
                                } else {
                                    root.currentIndex = tabButton.index
                                }
                            }
                        }
                        ToolButton {
                            anchors { right: parent.right; rightMargin: 6; verticalCenter: parent.verticalCenter }
                            outerRadius: Theme.radiusOverlay // the tab's top corners
                            outerGap: 6
                            width: 24
                            height: 24
                            icon.name: "window-close"
                            tooltip: qsTr("Close tab (Ctrl+W)")
                            visible: tabMouse.containsMouse || tabButton.active || hovered
                            onClicked: root.closeTab(tabButton.index)
                        }
                        // Dragging files onto a tab opens it.
                        FileDropArea {
                            anchors.fill: parent
                            onFilesEntered: root.currentIndex = tabButton.index
                        }
                    }
                }
            }
        }

        ToolButton {
            id: addTabButton
            anchors { right: parent.right; rightMargin: 8; bottom: parent.bottom; bottomMargin: 3 }
            width: 32
            height: 28
            icon.name: "list-add"
            tooltip: qsTr("New tab (Ctrl+T)")
            onClicked: root.newTab("home:", "")
        }
    }

    Item {
        id: pages
        enabled: !root.inputBlocked
        anchors { left: parent.left; right: parent.right; top: strip.bottom; bottom: parent.bottom }
    }

    ProgressPanel {
        enabled: !root.inputBlocked
        anchors { right: parent.right; bottom: parent.bottom; margins: 16; bottomMargin: 40 }
        z: 50
        onShowDeletionResults: id => {
            const dialog = report.get()
            dialog.entries = Ops.deletionResults(id)
            root.openPrompt(dialog)
        }
    }

    // A transfer can ask a second question during the exit animation
    // or an unrelated operation can fail above a pending conflict.
    // Keep the underlying prompt disabled until the top one is gone.
    property var prompts: []
    readonly property Item activePrompt: prompts.length ? prompts[prompts.length - 1] : null
    readonly property bool inputBlocked: !!activePrompt || menuLayer.visible
    property Item renameOwner: null

    function openPrompt(dialog) {
        const others = prompts.filter(item => item !== dialog)
        dialog.z = others.length ? others[others.length - 1].z + 1 : 1000
        prompts = others.concat([dialog])
        dialog.open()
    }

    function promptClosed(dialog) {
        const wasTop = activePrompt === dialog
        prompts = prompts.filter(item => item !== dialog)
        if (!wasTop) return
        if (activePrompt && !activePrompt.closing)
            activePrompt.open()
        else if (!activePrompt && menuLayer.visible && menuLayer.panels.length)
            menuLayer.panels[menuLayer.panels.length - 1].forceActiveFocus()
    }

    // Build each prompt once. A reentrant answer must reach the same
    // instance even when the previous question has started to close.
    component Prompt: QtObject {
        default property Component source
        property Item instance

        function get() {
            if (!instance) {
                instance = source.createObject(root.contentItem)
                instance.enabled = Qt.binding(() => root.activePrompt === instance)
                instance.visibleChanged.connect(() => {
                    if (!instance.visible) root.promptClosed(instance)
                })
            }
            return instance
        }
    }

    Prompt {
        id: report
        DeletionReport {
            onShowFolder: folder => root.newTab(folder, "")
        }
    }

    property var recovered: []
    function offerRecovery() {
        if (!inputBlocked && recovered.length > 0)
            openPrompt(recovery.get())
    }
    onInputBlockedChanged: {
        if (inputBlocked) return
        const owner = renameOwner
        renameOwner = null
        if (owner && owner === current)
            owner.afterError()
        else if (current && !current.renamingPath)
            current.focusView()
        Qt.callLater(offerRecovery)
    }

    Prompt {
        id: recovery
        Dialog {
            objectName: "interruptedDeletion"
            title: qsTr("An earlier deletion was interrupted")
            text: qsTr("Review the remaining items before moving or deleting them.")
            buttons: [{ text: qsTr("Review"), accent: true, value: "review" },
                      { text: qsTr("Later"), value: "cancel" }]
            onChosen: value => {
                const folders = root.recovered
                root.recovered = []
                if (value === "review")
                    folders.forEach(folder => root.newTab(folder, ""))
            }
        }
    }

    Prompt {
        id: activeTransfersDialog
        Dialog {
            title: qsTr("File transfer in progress")
            text: qsTr("Files are still being copied or moved. Keep File Explorer open until they finish, or cancel the transfer first.")
            buttons: [{ text: qsTr("Keep copying"), accent: true, value: "ok" }]
        }
    }

    function showError(message, renameOwner) {
        const dialog = errorDialog.get()
        if (renameOwner)
            root.renameOwner = renameOwner
        dialog.text = message
        openPrompt(dialog)
    }
    property var confirmAction: null
    function confirm(title, text, yes, action) {
        const dialog = confirmDialog.get()
        dialog.title = title
        dialog.text = text
        dialog.buttons = [{ text: yes, accent: true, value: "yes" }, { text: qsTr("Cancel"), value: "cancel" }]
        confirmAction = action
        openPrompt(dialog)
    }
    Connections {
        target: Ops
        function onFailed(message) { root.showError(message) }
        function onInterruptedDeletions(folders) {
            root.recovered = folders
            root.offerRecovery()
        }
        function onConflict(count, firstName, directory) {
            const dialog = conflictDialog.get()
            dialog.title = qsTr("Replace or skip files")
            dialog.text = count === 1
                ? qsTr("The destination already has a file named \"%1\".").arg(firstName)
                : qsTr("The destination already has %1 files with the same name (\"%2\" and others).").arg(count).arg(firstName)
            root.openPrompt(dialog)
        }
    }
    Prompt {
        id: errorDialog
        Dialog {
            title: qsTr("File Explorer")
        }
    }
    Prompt {
        id: confirmDialog
        Dialog {
            onChosen: value => {
                const action = root.confirmAction
                root.confirmAction = null
                if (value === "yes" && action)
                    action()
            }
        }
    }
    Prompt {
        id: conflictDialog
        Dialog {
            objectName: "fileConflict"
            dialogWidth: 600
            buttons: [
                { text: qsTr("Replace"), accent: true, value: "replace" },
                { text: qsTr("Skip"), value: "skip" },
                { text: qsTr("Keep both"), value: "keep" },
                { text: qsTr("Cancel"), value: "cancel" }
            ]
            onChosen: value => Ops.resolveConflict(value)
        }
    }

    // The right-click menus: the shell's, inside this window.
    MenuStack {
        id: menuLayer
        enabled: !root.activePrompt
        z: 100
        anchors.fill: parent
        fill: Theme.flyout
    }
}
