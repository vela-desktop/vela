// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Shapes
import QtQuick.Effects
import Vela.Controls
import "tiles.js" as Tiles

// The Start menu: search at the top, all apps below, user at the bottom. It
// opens rising from behind the taskbar and leaves the same way; it closes on
// a click outside or with Esc.
Window {
    id: root

    visible: false
    // The panel with room for its shadow around it (docs/visual-coherence.md
    // §6.9), cut where the window meets the taskbar, and at the output's edge
    // when the taskbar is aligned left (placeStartMenu sets `atLeft`): the
    // panel rests 12 units from both.
    property bool atLeft: false
    // A Start menu style (Styles.startMenu): its size, corners and tint.
    readonly property QtObject style: Styles.startMenu
    readonly property bool expressive: style.expressive
    readonly property real gap: 12 // from the taskbar
    // With a style, the blur is rounded like the panel (the compositor makes
    // it glass from 4% alpha: the shadow in the corners must stay out).
    readonly property real blurRadius: style.chosen ? style.radius : 0
    readonly property real room: shadow.reach
    // Where main.cpp's placeStartMenu() anchors it: against the bar, centered
    // or at the left; at the top beside a vertical bar (docs/taskbar.md
    // §11.3).
    readonly property QtObject bar: Styles.taskbar
    readonly property int edges: bar.edgeAnchor | (bar.vertical ? 1 : atLeft ? 4 : 0)
    readonly property real panelWidth: style.width - 20
    width: bar.pad("left", edges, gap, room) + panelWidth + bar.pad("right", edges, gap, room)
    // On short outputs it gets shorter: the search at the top must stay
    // visible, the shadow above it is cut.
    readonly property real usableHeight: Screen.height - (bar.vertical ? 0 : bar.thickness)
    readonly property real panelHeight: Math.min(style.height - 32, usableHeight - 44)
    height: Math.min(bar.pad("top", edges, gap, room) + panelHeight + bar.pad("bottom", edges, gap, room), usableHeight)
    color: "transparent"
    // Asked of logind only once: can the computer suspend?
    readonly property bool canSuspend: Shell.canSuspend()
    // Text in the search: the results replace the pins and all apps.
    readonly property bool searching: search.text.trim().length > 0

    // The apps pinned to Start that are installed and not hidden from it
    // (docs/start-menu.md §5.4). Two of the same name (the same app as a
    // package and as a Flatpak) both stay, each with the line that tells it
    // apart (§5.5).
    readonly property var pinned: {
        // entry(id) is not observable: depend explicitly on catalogue changes.
        Apps.catalogRevision
        const out = []
        for (const id of Shell.startPins) {
            const e = Apps.entry(id)
            if (e.name && !Apps.isHidden(id)) {
                out.push({ id: id, name: e.name, iconName: e.iconName, secondLine: e.secondLine })
            }
        }
        return out
    }
    // A pin dropped among the pins (§6): the drag's copy isn't a launcher
    // copied out, and Start stays open.
    property bool pinDropped: false
    function launcherCopied() {
        if (pinDropped) {
            pinDropped = false
            return
        }
        close()
    }
    // Unless Settings > Start hides them: then all apps come first.
    readonly property bool showPinned: Config.startPinned && search.text.length === 0 && pinned.length > 0

    // The keyboard's tile: a pinned one (`pinnedSelection`, its index) or the
    // grid's current app (-1). Shown once a key moves it, or at once among
    // search results.
    property int pinnedSelection: -1
    property bool selecting: false
    readonly property bool selectionShown: selecting || search.text.length > 0
    onPinnedChanged: pinnedSelection = Math.min(pinnedSelection, pinned.length - 1)
    // Pins hidden while one is selected (Settings > Start, Start open): the
    // selection moves to the first of all apps, so Enter never launches a
    // tile that isn't there.
    onShowPinnedChanged: {
        if (!showPinned && pinnedSelection >= 0) {
            if (grid.count > 0)
                select(0, 0)
            else
                pinnedSelection = -1
        }
        // Changing the header's height can leave the list at the old content
        // offset, with restored pins above the viewport. Reposition after
        // the header and delegates have completed their layout. If a keyboard
        // selection is active in all apps, keep it visible instead: otherwise
        // Enter could launch a tile outside the viewport.
        Qt.callLater(() => {
            if (selecting && pinnedSelection < 0 && grid.currentIndex >= 0)
                grid.positionViewAtIndex(grid.currentIndex, ListView.Contain)
            else
                grid.positionViewAtBeginning()
        })
    }

    // From its coordinates to the output's, for right-click menus.
    function screenPoint(item, x, y) {
        const p = item.mapToItem(null, x, y)
        const o = bar.origin(edges, root.width, root.height, Screen.width, Screen.height, 0, 0)
        return Qt.point(o.x + p.x, o.y + p.y)
    }

    // An app's menu (docs/renderer.md §14.7): recent files and tasks at the
    // top, like the jump list; then the Start entries.
    function appMenu(id, pinnedTile) {
        const entries = []
        const recent = Jumps.recent(id, 5)
        if (recent.length > 0) {
            entries.push({ key: "start.recent", header: qsTr("Recent") })
            recent.forEach(f => entries.push({ key: "start.recent", text: f.name.replace(/&/g, "&&"), icon: f.icon, action: () => { Apps.launchWithFile(id, f.url); root.close() } }))
        }
        const actions = Apps.actions(id)
        if (actions.length > 0) {
            entries.push({ key: "start.tasks", header: qsTr("Tasks") })
            actions.forEach(a => entries.push({ key: "start.tasks", text: a.name.replace(/&/g, "&&"), icon: a.icon, action: () => { Apps.launchAction(id, a.id); root.close() } }))
        }
        if (entries.length > 0) {
            entries.push({ separator: true })
        }
        const inStart = Shell.startPins.indexOf(id) >= 0
        const taskbar = Tasks.isPinned(id)
            ? { key: "start.taskbar", text: qsTr("Unpin from &taskbar"), icon: "window-unpin", action: () => Tasks.unpin(id) }
            : { key: "start.taskbar", text: qsTr("Pin to &taskbar"), icon: "window-pin", action: () => Tasks.pin(id) }
        const desktop = { key: "start.desktop", text: qsTr("Add to &desktop"), icon: "user-desktop-symbolic", action: () => root.addToDesktop(id) }
        const launcher = Apps.desktopFile(id)
        const folder = { key: "start.location", text: qsTr("Open file &location"), icon: "document-open-folder", action: () => { System.showInFolder(launcher); root.close() } }
        const uninstall = { key: "start.uninstall", text: qsTr("&Uninstall"), icon: "edit-delete", enabled: System.canUninstall(launcher), action: () => { System.uninstall(launcher); root.close() } }
        // The same flat menu for a pinned tile and for all apps; a pinned
        // tile can also move to the front.
        entries.push(inStart
            ? { key: "start.pin", text: qsTr("&Unpin from Start"), icon: "window-unpin", action: () => Shell.unpinFromStart(id) }
            : { key: "start.pin", text: qsTr("&Pin to Start"), icon: "window-pin", action: () => Shell.pinToStart(id) })
        if (pinnedTile) {
            entries.push({ key: "start.front", text: qsTr("Move to &front"), icon: "go-top", enabled: Shell.startPins.indexOf(id) > 0, action: () => Shell.moveStartPinToFront(id) })
        }
        // Out of Start altogether, search included (§5.4); Settings > Start
        // brings it back.
        const hide = { key: "start.hide", text: qsTr("&Hide from Start"), icon: "view-hidden", action: () => Config.setStartHidden(id, true) }
        entries.push(taskbar, desktop, hide, { separator: true }, folder, uninstall)
        return entries
    }

    function openAppMenu(item, x, y, id, pinnedTile) {
        const p = screenPoint(item, x, y)
        Menus.open(appMenu(id, pinnedTile), p.x, p.y, { screen: root.screen ? root.screen.name : Shell.primaryScreen })
    }

    // The calculator's row (docs/start-menu.md §4.6): the answer, or what
    // was typed, to the clipboard.
    function openCalculatorMenu(item, x, y, row) {
        const p = screenPoint(item, x, y)
        Menus.open([
            { key: "start.calculator", text: qsTr("&Copy"), icon: "edit-copy", action: () => root.activateResult(row) },
            { key: "start.calculator", text: qsTr("Copy &expression"), icon: "edit-copy", action: () => { if (Results.copyExpression(row)) root.close() } }
        ], p.x, p.y, { screen: root.screen ? root.screen.name : Shell.primaryScreen })
    }

    // A shortcut to the app's launcher on the desktop. Start closes once it
    // is there; a failure is said here, and Start stays.
    function addToDesktop(id) {
        const launcher = Apps.desktopFile(id)
        const error = launcher === "" ? qsTr("Couldn't find this application's launcher.")
            : FileActions.createShortcut(Desktop.directory, launcher, "")
        if (error !== "") {
            notice.show(error)
            return
        }
        Desktop.refresh()
        close()
    }

    // An entry of the power menu.
    // `icon.name` from the theme; without one, the symbol drawn inside.
    component PowerEntry: ListItem {
        id: entry
        default property alias glyph: glyphSlot.data
        width: parent ? parent.width : 0
        height: 36
        outerRadius: Theme.radiusOverlay // 4 inside the power menu
        outerGap: 4

        Icon {
            x: 10
            anchors.verticalCenter: parent.verticalCenter
            name: entry.icon.name
        }
        Item {
            id: glyphSlot
            x: 10
            anchors.verticalCenter: parent.verticalCenter
            width: 16
            height: 16
        }
        Text {
            x: 36
            anchors.verticalCenter: parent.verticalCenter
            text: entry.text
            color: Theme.text
            font.pixelSize: Theme.fontBody
        }
    }

    function open() {
        // A second Super can reopen the menu while it is still closing: it
        // turns back from where it is, as it was.
        if (!motion.closing) {
            powerButton.menuOpen = false
            Results.query = ""
            search.text = ""
            notice.hide()
            resetSelection()
            Menus.placeOnTargetScreen(root) // the output of the taskbar it opens from
            Apps.startOpened() // "New" lasts a few openings (§5.6)
        }
        visible = true
        Shell.startMenuOpen = true
        motion.open()
        search.forceActiveFocus()
        Effects.setBlur(root, [motion.visibleArea], root.blurRadius)
    }

    function close() {
        if (!motion.opened) {
            return
        }
        Shell.startMenuOpen = false
        motion.close()
    }

    function launch(row) {
        if (row >= 0 && row < grid.count && Apps.launch(row)) {
            close()
        }
    }

    // A search result: what it says (SearchResults::activate).
    function activateResult(row) {
        if (Results.activate(row)) {
            close()
        }
    }

    // ---------------------------------------------------- keyboard selection --
    // The keys go through sections of tiles in rows of six: the pinned ones
    // (when shown), then all apps (tiles.js).

    function resetSelection() {
        pinnedSelection = -1
        selecting = false
        grid.currentIndex = 0
        grid.positionViewAtBeginning()
        results.currentIndex = 0
        results.positionViewAtBeginning()
    }

    function sections() {
        return showPinned ? [pinned.length, grid.count] : [grid.count]
    }

    function select(section, index) {
        if (showPinned && section === 0) {
            pinnedSelection = index
            const tile = grid.headerItem ? grid.headerItem.tileAt(index) : null
            if (tile) {
                const top = tile.mapToItem(grid.contentItem, 0, 0).y
                if (top < grid.contentY) {
                    grid.contentY = top
                } else if (top + tile.height > grid.contentY + grid.height) {
                    grid.contentY = top + tile.height - grid.height
                }
            }
        } else {
            pinnedSelection = -1
            grid.currentIndex = index
            grid.positionViewAtIndex(index, ListView.Contain)
        }
    }

    function move(direction) {
        // The results are one list: up and down (left and right stay in
        // the text).
        if (searching) {
            if (results.count === 0) {
                return
            }
            selecting = true
            const step = direction === "up" || direction === "left" ? -1 : 1
            results.currentIndex = Math.max(0, Math.min(results.count - 1, results.currentIndex + step))
            if (results.currentIndex === 0) {
                results.positionViewAtBeginning() // with its group's heading
            } else {
                results.positionViewAtIndex(results.currentIndex, ListView.Contain)
            }
            return
        }
        const counts = sections()
        if (counts.every(n => n === 0)) {
            return
        }
        // The first key shows where the selection is, on the first tile.
        if (!selectionShown) {
            selecting = true
            select(counts.findIndex(n => n > 0), 0)
            return
        }
        const section = pinnedSelection >= 0 ? 0 : counts.length - 1
        const index = pinnedSelection >= 0 ? pinnedSelection : Math.max(0, grid.currentIndex)
        selecting = true
        const to = Tiles.next(counts, section, index, direction, showPinned ? [6, 1] : [1])
        select(to.section, to.index)
    }

    function launchSelection() {
        if (!selectionShown) {
            return
        }
        if (searching) {
            activateResult(results.currentIndex)
        } else if (pinnedSelection >= 0) {
            if (Apps.launchId(pinned[pinnedSelection].id)) {
                close()
            }
        } else {
            launch(grid.currentIndex)
        }
    }

    Connections {
        target: Shell
        function onToggleStartRequested() {
            if (motion.opened) {
                root.close()
            } else {
                root.open()
            }
        }
    }

    // A click on a window or elsewhere: the menu loses focus and closes, like
    // on Windows. A right-click menu opened from here takes the keyboard: the
    // Start menu stays open, and gets it back when the menu closes. Once the
    // menu closes, the keyboard comes back here; if it went elsewhere instead
    // (a new window, a click), this panel closes too.
    Connections {
        target: Menus
        function onIsOpenChanged() {
            if (!Menus.isOpen && root.visible) {
                focusCheck.restart()
            }
        }
    }
    Timer {
        id: focusCheck
        interval: 200
        onTriggered: {
            if (!root.active && root.visible && !Menus.isOpen) {
                root.close()
            }
        }
    }

    onActiveChanged: {
        if (!active && visible && !Menus.isOpen) {
            close()
        }
    }

    ShadowRoom {
        panels: [panel]
        onOutside: root.close()
    }

    // It comes 140 units from behind the taskbar, where the window cuts it,
    // and leaves the same way.
    PanelMotion {
        id: motion
        x: root.bar.pad("left", root.edges, root.gap, root.room)
        y: (root.edges & 1) ? root.bar.pad("top", root.edges, root.gap, root.room) : root.height - root.gap - height
        width: root.panelWidth
        height: root.panelHeight
        offset: root.bar.towards(140)
        onClosed: root.visible = false
        onVisibleAreaChanged: Effects.setBlur(root, [visibleArea], root.blurRadius) // the travel while it moves, the panel at rest

        Shadow {
            id: shadow
            target: panel
        }

        Rectangle {
            id: panel

            anchors.fill: parent
            radius: root.style.radius
            color: root.style.surface
            border.width: root.expressive ? 0 : 1 // M3's surfaces have no outline
            border.color: Theme.stroke

            // --- search ---
            // Expressive: M3's search bar, a 56 pill on surface container
            // high without an outline (the keyboard is always there); the
            // text 24 from its ends, Vela's choice.
            Rectangle {
                id: searchBox
                readonly property int textMargin: root.expressive ? 24 : 18
                anchors { top: parent.top; left: parent.left; right: parent.right; margins: 24 }
                height: root.expressive ? 56 : 38
                radius: height / 2
                color: root.expressive ? Theme.surfaceContainerHigh : Theme.control
                border.width: search.activeFocus && !root.expressive ? 1 : 0
                border.color: Theme.accent

                Text {
                    anchors { left: parent.left; leftMargin: searchBox.textMargin; verticalCenter: parent.verticalCenter }
                    visible: search.text.length === 0
                    text: Results.searchesSettings ? qsTr("Search apps, settings and windows") : qsTr("Search apps and windows")
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fontBody
                }

                MenuTextField {
                    id: search
                    anchors { left: parent.left; right: parent.right; leftMargin: searchBox.textMargin; rightMargin: searchBox.textMargin; verticalCenter: parent.verticalCenter }
                    mapToScreen: (x, y) => root.screenPoint(search, x, y)

                    onTextChanged: {
                        Results.query = text
                        root.resetSelection()
                    }

                    // The keyboard stays in the search; the arrows move the
                    // selection, left and right only while there is no text
                    // to move through.
                    Keys.onEscapePressed: root.close()
                    Keys.onReturnPressed: root.launchSelection()
                    Keys.onEnterPressed: root.launchSelection()
                    Keys.onDownPressed: root.move("down")
                    Keys.onUpPressed: root.move("up")
                    Keys.onTabPressed: root.move("right")
                    Keys.onBacktabPressed: root.move("left")
                    Keys.onLeftPressed: event => text.length > 0 ? event.accepted = false : root.move("left")
                    Keys.onRightPressed: event => text.length > 0 ? event.accepted = false : root.move("right")
                }
            }

            Text {
                id: sectionTitle
                anchors { top: searchBox.bottom; left: parent.left; topMargin: 20; leftMargin: 32 }
                visible: !root.searching
                // "All apps" once the pinned apps have scrolled away.
                text: root.showPinned && (!grid.headerItem || grid.contentY < grid.headerItem.y + grid.headerItem.height - 40)
                    ? qsTr("Pinned") : qsTr("All apps")
                color: Theme.text
                font.pixelSize: Theme.fontBody
                font.weight: root.expressive ? Theme.weightEmphasis : Font.DemiBold
            }

            // --- all apps ---
            // A list with an alphabet along its side (docs/start-menu.md
            // §5.3), the pinned apps above it in a group that scrolls away
            // with it.
            ListView {
                id: grid
                objectName: "allApps"
                anchors {
                    top: sectionTitle.bottom; bottom: footer.top
                    left: parent.left; right: alphabet.left
                    topMargin: 10; leftMargin: 20; rightMargin: 4; bottomMargin: 8
                }
                clip: true
                // Detached while searching: hidden, it would still follow
                // every key.
                model: root.searching ? null : Apps
                visible: !root.searching
                boundsBehavior: Flickable.StopAtBounds
                highlightFollowsCurrentItem: false
                // A pin dragged here goes back where it was (§6): nothing to
                // take.

                delegate: AppRow {
                    id: appRow
                    width: ListView.view.width
                    styleVariant: root.expressive ? "expressive" : ""
                    current: root.selectionShown && root.pinnedSelection < 0 && index === grid.currentIndex
                    launcherUrl: Apps.desktopUrl(appRow.appId)
                    onLauncherDropped: root.launcherCopied()
                    onClicked: root.launch(index)
                    onContextRequested: (x, y) => root.openAppMenu(appRow, x, y, appRow.appId, false)
                }

                // Above all apps, those pinned to Start.
                header: Item {
                    width: grid.width
                    height: root.showPinned ? pinnedArea.height + allTitle.height + 24 : 0
                    visible: root.showPinned
                    function tileAt(index) {
                        return pinnedTiles.itemAt(index)
                    }

                    // Expressive: the pinned apps in a tonal container, in
                    // M3's extra large corners (28): a tile's highlight, 3
                    // inside it, is that less 3 (Theme.nested). Vela's
                    // choices.
                    TonalSurface {
                        objectName: "pinnedContainer"
                        visible: root.expressive
                        anchors.fill: pinnedArea
                        level: "high"
                        radius: Theme.shapeExtraLarge
                    }

                    // Six columns. While a pin or an app from the list is
                    // dragged over them (§6), the tiles make room where it
                    // would land, sliding with the theme's motion.
                    Item {
                        id: pinnedArea
                        objectName: "pinnedGrid"
                        readonly property real cellWidth: Math.floor(grid.width / 6)
                        readonly property real cellHeight: root.style.cellHeight
                        // Where the dragged app would land, and the pin it
                        // comes from (-1 for an app from the list).
                        property int dropSlot: -1
                        property int dragFrom: -1
                        readonly property int slots: root.pinned.length + (dropSlot >= 0 && dragFrom < 0 ? 1 : 0)
                        width: cellWidth * 6
                        height: Math.ceil(Math.max(1, slots) / 6) * cellHeight

                        function slotOf(index) {
                            if (dropSlot < 0) {
                                return index
                            }
                            if (dragFrom >= 0) {
                                if (index === dragFrom) {
                                    return dropSlot
                                }
                                const s = index > dragFrom ? index - 1 : index
                                return s >= dropSlot ? s + 1 : s
                            }
                            return index >= dropSlot ? index + 1 : index
                        }
                        function slotAt(x, y) {
                            const last = root.pinned.length - (dragFrom >= 0 ? 1 : 0)
                            const column = Math.max(0, Math.min(5, Math.floor(x / cellWidth)))
                            const row = Math.max(0, Math.floor(y / cellHeight))
                            return Math.min(row * 6 + column, last)
                        }

                        Repeater {
                            id: pinnedTiles
                            model: root.pinned

                            delegate: AppTile {
                                id: pinnedTile
                                required property var modelData
                                readonly property int slot: pinnedArea.slotOf(index)
                                x: (slot % 6) * pinnedArea.cellWidth
                                y: Math.floor(slot / 6) * pinnedArea.cellHeight
                                width: pinnedArea.cellWidth
                                height: pinnedArea.cellHeight
                                Behavior on x { enabled: pinnedArea.dropSlot >= 0; Eased {} }
                                Behavior on y { enabled: pinnedArea.dropSlot >= 0; Eased {} }
                                name: modelData.name
                                iconName: modelData.iconName
                                comment: ""
                                secondLine: modelData.secondLine
                                pinId: modelData.id
                                opacity: dragging ? 0.5 : 1
                                current: root.selectionShown && root.pinnedSelection === index
                                containerRadius: root.expressive ? Theme.shapeExtraLarge : 0
                                expressive: root.expressive
                                launcherUrl: Apps.desktopUrl(modelData.id)
                                onLauncherDropped: root.launcherCopied()
                                onActivated: {
                                    if (Apps.launchId(modelData.id)) {
                                        root.close()
                                    }
                                }
                                onContextRequested: (x, y) => root.openAppMenu(pinnedTile, x, y, modelData.id, true)
                            }
                        }

                        // Only a drag of this Start menu's own tiles and rows
                        // (drag.source is set inside the shell only): another
                        // app offering the same type pins nothing.
                        DropArea {
                            objectName: "pinDropArea"
                            anchors.fill: parent
                            keys: ["application/x-vela-start-pin"]
                            function own(drag) {
                                return drag.source !== null && drag.source.Window.window === root
                                    && (drag.source.pinId !== undefined || drag.source.appId !== undefined)
                            }
                            function draggedId(drag) {
                                return drag.source.pinId !== undefined && drag.source.pinId !== "" ? drag.source.pinId : drag.source.appId
                            }
                            function follow(drag) {
                                const id = draggedId(drag)
                                pinnedArea.dragFrom = root.pinned.findIndex(p => p.id === id)
                                pinnedArea.dropSlot = pinnedArea.slotAt(drag.x, drag.y)
                            }
                            onEntered: drag => {
                                if (!own(drag)) {
                                    drag.accepted = false
                                    return
                                }
                                follow(drag)
                            }
                            onPositionChanged: drag => follow(drag)
                            onExited: {
                                pinnedArea.dropSlot = -1
                                pinnedArea.dragFrom = -1
                            }
                            onDropped: drop => {
                                const slot = pinnedArea.dropSlot
                                pinnedArea.dropSlot = -1
                                pinnedArea.dragFrom = -1
                                if (!own(drop)) {
                                    return
                                }
                                const id = draggedId(drop)
                                // Uninstalled while dragged: nothing to pin.
                                if (Apps.entry(id).name === undefined) {
                                    return
                                }
                                const others = root.pinned.map(p => p.id).filter(p => p !== id)
                                root.pinDropped = true
                                Shell.moveStartPin(id, slot >= 0 && slot < others.length ? others[slot] : "")
                                drop.accept(Qt.CopyAction)
                            }
                        }
                    }
                    Text {
                        id: allTitle
                        anchors { top: pinnedArea.bottom; topMargin: 16; left: parent.left; leftMargin: 12 }
                        text: qsTr("All apps")
                        color: Theme.text
                        font.pixelSize: Theme.fontBody
                        font.weight: root.expressive ? Theme.weightEmphasis : Font.DemiBold
                    }
                }

                Text {
                    anchors.centerIn: parent
                    visible: grid.count === 0
                    text: qsTr("No apps found")
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fontBody
                }
            }

            // Hovering it scrolls the list to a letter; leaving without a
            // click puts the list back where it was.
            Alphabet {
                id: alphabet
                objectName: "alphabet"
                anchors { top: grid.top; bottom: grid.bottom; right: parent.right; rightMargin: 12 }
                width: implicitWidth
                visible: !root.searching && grid.count > 0
                letters: root.searching ? [] : Apps.letters
                property real savedY: NaN
                onRowRequested: row => {
                    if (isNaN(savedY)) {
                        savedY = grid.contentY
                    }
                    grid.positionViewAtIndex(row, ListView.Beginning)
                    if (kept) {
                        savedY = NaN
                    }
                }
                onReleased: {
                    if (!isNaN(savedY)) {
                        grid.contentY = savedY
                    }
                    savedY = NaN
                }
            }

            // --- search results ---
            // In groups (docs/start-menu.md §4.3), each under its heading.
            ListView {
                id: results
                objectName: "searchResults"
                anchors {
                    top: searchBox.bottom; bottom: footer.top
                    left: parent.left; right: parent.right
                    topMargin: 12; leftMargin: 20; rightMargin: 20; bottomMargin: 8
                }
                visible: root.searching
                clip: true
                model: Results
                boundsBehavior: Flickable.StopAtBounds
                highlightFollowsCurrentItem: false
                section.property: "group"
                section.criteria: ViewSection.FullString
                section.delegate: Text {
                    required property string section
                    width: ListView.view ? ListView.view.width : 0
                    height: implicitHeight + 16
                    leftPadding: 12
                    topPadding: 8
                    text: section === "app" ? qsTr("Apps")
                        : section === "window" ? qsTr("Windows")
                        : section === "setting" ? qsTr("Settings")
                        : qsTr("Calculator")
                    color: Theme.text
                    font.pixelSize: Theme.fontBody
                    font.weight: root.expressive ? Theme.weightEmphasis : Font.DemiBold
                }

                delegate: ResultRow {
                    id: resultRow
                    width: ListView.view.width
                    styleVariant: root.expressive ? "expressive" : ""
                    current: root.selectionShown && ListView.isCurrentItem
                    launcherUrl: kind === "app" ? Apps.desktopUrl(resultId) : ""
                    onClicked: root.activateResult(index)
                    onLauncherDropped: root.close()
                    onContextRequested: (x, y) => {
                        if (kind === "app") {
                            root.openAppMenu(resultRow, x, y, resultId, false)
                        } else if (kind === "calculator") {
                            root.openCalculatorMenu(resultRow, x, y, index)
                        }
                    }
                }

                Text {
                    anchors.centerIn: parent
                    visible: results.count === 0
                    text: qsTr("No results")
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fontBody
                }
            }

            // What went wrong, said where it was asked for (Add to desktop),
            // for a few seconds.
            Rectangle {
                id: notice
                property string text
                function show(message) {
                    text = message
                    hideTimer.restart()
                }
                function hide() {
                    text = ""
                    hideTimer.stop()
                }
                visible: text !== ""
                z: 1
                anchors { left: parent.left; right: parent.right; bottom: footer.top; leftMargin: 24; rightMargin: 24; bottomMargin: 8 }
                height: noticeText.implicitHeight + 24
                radius: Theme.radius
                color: Theme.popup
                border.width: 1
                border.color: Theme.stroke
                Text {
                    id: noticeText
                    anchors { fill: parent; margins: 12 }
                    text: notice.text
                    color: Theme.text
                    font.pixelSize: Theme.fontBody
                    wrapMode: Text.Wrap
                    verticalAlignment: Text.AlignVCenter
                }
                Timer {
                    id: hideTimer
                    interval: 7000
                    onTriggered: notice.text = ""
                }
            }

            // --- footer: user ---
            Rectangle {
                id: footer
                anchors { left: parent.left; right: parent.right; bottom: parent.bottom }
                height: 60
                color: "transparent"

                Rectangle {
                    anchors { left: parent.left; right: parent.right; top: parent.top }
                    height: 1
                    color: Theme.stroke
                }

                Row {
                    anchors { left: parent.left; leftMargin: 32; verticalCenter: parent.verticalCenter }
                    spacing: 12

                    Rectangle {
                        width: 32
                        height: 32
                        radius: 16
                        // Expressive: M3's avatar in primary container.
                        color: root.expressive ? Theme.primaryContainer : Theme.accent
                        Text {
                            anchors.centerIn: parent
                            text: Shell.userInitial
                            color: root.expressive ? Theme.primaryContainerText : "white"
                            font.pixelSize: Theme.fontBody
                            font.weight: Font.DemiBold
                        }
                    }
                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        text: Shell.userName
                        color: Theme.text
                        font.pixelSize: Theme.fontBody
                    }
                }

                // Power, where Windows has its button: sleep, sign out (closes
                // Vela, not the computer), restart, shut down.
                Button {
                    id: powerButton
                    anchors { right: parent.right; rightMargin: 24; verticalCenter: parent.verticalCenter }
                    // In the panel's corner, 24 from its side (10 from below).
                    outerRadius: panel.radius
                    outerGap: 24
                    width: 40
                    height: 40
                    padding: 0
                    subtle: true
                    checked: menuOpen
                    property bool menuOpen: false
                    Accessible.name: qsTr("Power")
                    onClicked: menuOpen = !menuOpen

                    // The power symbol: a circle open at the top and a bar.
                    contentItem: Item {
                        Shape {
                            anchors.centerIn: parent
                            width: 20
                            height: 20
                            preferredRendererType: Shape.CurveRenderer
                            scale: powerButton.down ? 1 - 0.1 * Theme.motion : 1
                            Behavior on scale { Eased {} }
                            ShapePath {
                                strokeColor: Theme.text
                                strokeWidth: 1.5
                                fillColor: "transparent"
                                capStyle: ShapePath.RoundCap
                                PathAngleArc { centerX: 10; centerY: 11; radiusX: 6.5; radiusY: 6.5; startAngle: -50; sweepAngle: 280 }
                            }
                            ShapePath {
                                strokeColor: Theme.text
                                strokeWidth: 1.5
                                fillColor: "transparent"
                                capStyle: ShapePath.RoundCap
                                startX: 10; startY: 3
                                PathLine { x: 10; y: 10 }
                            }
                        }
                    }

                    Rectangle {
                        id: powerMenu
                        anchors { right: parent.right; bottom: parent.top; bottomMargin: 8 }
                        width: 200
                        height: powerEntries.implicitHeight + 8
                        radius: Theme.radiusOverlay
                        color: Theme.popup
                        border.width: 1
                        border.color: Theme.stroke
                        opacity: powerButton.menuOpen ? 1 : 0
                        visible: opacity > 0
                        Behavior on opacity { Eased { duration: Theme.fast } }

                        Column {
                            id: powerEntries
                            x: 4
                            y: 4
                            width: parent.width - 8

                            PowerEntry {
                                icon.name: "system-suspend"
                                text: qsTr("Sleep")
                                visible: root.canSuspend
                                onClicked: { root.close(); Shell.suspend() }
                            }
                            PowerEntry {
                                text: qsTr("Sign out")
                                onClicked: Shell.logout()

                                // An open door and an arrow going out.
                                Shape {
                                    anchors.fill: parent
                                    preferredRendererType: Shape.CurveRenderer
                                    ShapePath {
                                        strokeColor: Theme.text
                                        strokeWidth: 1.2
                                        fillColor: "transparent"
                                        capStyle: ShapePath.RoundCap
                                        joinStyle: ShapePath.RoundJoin
                                        startX: 8.5; startY: 2.5
                                        PathLine { x: 3; y: 2.5 }
                                        PathLine { x: 3; y: 13.5 }
                                        PathLine { x: 8.5; y: 13.5 }
                                    }
                                    ShapePath {
                                        strokeColor: Theme.text
                                        strokeWidth: 1.2
                                        fillColor: "transparent"
                                        capStyle: ShapePath.RoundCap
                                        joinStyle: ShapePath.RoundJoin
                                        startX: 6.5; startY: 8
                                        PathLine { x: 13.5; y: 8 }
                                        PathMove { x: 10.8; y: 5.3 }
                                        PathLine { x: 13.5; y: 8 }
                                        PathLine { x: 10.8; y: 10.7 }
                                    }
                                }
                            }
                            PowerEntry {
                                icon.name: "system-reboot"
                                text: qsTr("Restart")
                                onClicked: Shell.reboot()
                            }
                            PowerEntry {
                                icon.name: "system-shutdown"
                                text: qsTr("Shut down")
                                onClicked: Shell.powerOff()
                            }
                        }
                    }
                }
            }
        }
    }
}
