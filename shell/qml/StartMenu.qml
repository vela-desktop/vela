// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Shapes
import QtQuick.Effects
import Vela.Controls
import "startkeys.js" as StartKeys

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
    readonly property bool orbit: style.orbit
    // On a very small usable area the existing app list stays reachable.
    // Choose the layout from the output, independently of the size of the
    // previous panel while a style change is being applied.
    readonly property bool overview: orbit && usableWidth >= 640 && usableHeight >= 416
    property bool browsing: false
    readonly property bool orbitHome: overview && !browsing && search.text.length === 0 && !search.inputMethodComposing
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
    readonly property real usableWidth: Screen.width - (bar.vertical ? bar.thickness : 0)
    readonly property real panelWidth: overview ? Math.min(440, Math.max(320, usableWidth * 0.375))
        : orbit ? Math.min(style.width - 20, usableWidth - 32) : style.width - 20
    readonly property int pinColumns: overview ? Math.max(3, Math.floor((panelWidth - 60) / 78)) : 6
    width: orbit ? usableWidth
        : bar.pad("left", edges, gap, room) + panelWidth + bar.pad("right", edges, gap, room)
    // On short outputs it gets shorter: the search at the top must stay
    // visible, the shadow above it is cut.
    readonly property real usableHeight: Screen.height - (bar.vertical ? 0 : bar.thickness)
    readonly property real panelHeight: overview ? Math.min(usableHeight - 116,
        searching ? Math.min(550, 76 + Math.max(74, results.contentHeight)) : 610)
        : Math.min(style.height - 32, usableHeight - 44)
    height: orbit ? usableHeight
        : Math.min(bar.pad("top", edges, gap, room) + panelHeight + bar.pad("bottom", edges, gap, room), usableHeight)
    color: "transparent"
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
    // A drag started before a style change belongs to its original pin list.
    property bool pinDragOrbit: false
    function launcherCopied() {
        if (pinDropped) {
            pinDropped = false
            return
        }
        close()
    }
    // Tells a screen reader, politely: Accessible.announce is Qt 6.8's, and
    // the shell builds with older Qt too.
    function announce(text) {
        if (typeof search.Accessible.announce === "function") {
            search.Accessible.announce(text, Accessible.Polite)
        }
    }

    // How a letter of All apps is chosen and let go (§5.3,
    // shell/src/startletters.h); the alphabet itself always works.
    readonly property bool letterByListLetter: Config.startLetterFilter.indexOf("listLetter") >= 0
    readonly property bool letterByWheel: Config.startLetterFilter.indexOf("wheel") >= 0
    readonly property bool letterBySwipe: Config.startLetterFilter.indexOf("swipe") >= 0
    readonly property bool letterByKeys: Config.startLetterFilter.indexOf("keyboard") >= 0
    readonly property bool letterChip: Config.startLetterFilter.indexOf("chip") >= 0
    readonly property bool letterClickAgain: Config.startLetterFilter.indexOf("clickAgain") >= 0
    readonly property bool letterEscape: Config.startLetterFilter.indexOf("escape") >= 0
    readonly property bool letterResetOnOpen: Config.startLetterFilter.indexOf("resetOnOpen") >= 0
    // All apps keeps only the apps of `letter`, or all of them again for "":
    // the list starts from the top of the letter; let go, it stays on that
    // letter among all apps. The keyboard's selection, in the list, follows.
    function chooseLetter(letter) {
        const before = Apps.letter
        if (letter === before) {
            return
        }
        Apps.letter = letter
        if (Apps.letter !== letter) {
            return // a letter without apps
        }
        if (letter !== "") {
            grid.positionViewAtBeginning()
            if (part === "list" && grid.count > 0) {
                select("list", 0)
            }
            announce(qsTr("Apps starting with %1").arg(letter))
            return
        }
        announce(qsTr("All apps"))
        // After the pins come back (onShowPinnedChanged's own callLater).
        const row = Apps.rowForLetter(before)
        Qt.callLater(() => {
            if (row < 0) {
                return
            }
            if (part === "list") {
                select("list", row)
            }
            grid.positionViewAtIndex(row, ListView.Beginning)
        })
    }

    // The shortcuts beside Power (§7.2) that can be opened here, in their
    // order: [{id, name, icon}]. Asked when the choice changes, not on open.
    readonly property var shortcutsAvailable: Config.startShortcuts.map(id => {
        const info = System.startShortcut(id)
        return info.name ? { id: id, name: info.name, icon: info.icon } : null
    }).filter(s => s !== null)
    // Room between the avatar and Power, for the name and the shortcuts
    // (40 each, 4 apart).
    readonly property real footerRoom: footer.width - 32 - 32 - 12 - 24 - (overview ? 0 : 40) - 8
    readonly property int shortcutsShown: {
        const n = shortcutsAvailable.length
        return n * 44 <= footerRoom ? n : Math.max(0, Math.floor((footerRoom - 44) / 44))
    }
    readonly property bool overflowShown: shortcutsShown < shortcutsAvailable.length
    readonly property real nameWidth: Math.max(0, footerRoom - (shortcutsShown + (overflowShown ? 1 : 0)) * 44 - 4)
    // The footer's items for the keyboard: the shortcuts shown, "…", Power.
    readonly property var footerItems: {
        const out = []
        for (let i = 0; i < shortcutsShown && !(overview && searching); ++i) {
            const s = shortcutsAvailable[i]
            out.push({ name: s.name, activate: () => root.openShortcut(s.id) })
        }
        if (overflowShown && !(overview && searching)) {
            out.push({ name: qsTr("More shortcuts"), activate: () => root.openMoreShortcuts() })
        }
        if (overview) out.push({ name: qsTr("Lock"), activate: () => lockButton.clicked() })
        out.push({ name: qsTr("Power"), activate: () => { powerButton.menuOpen = !powerButton.menuOpen } })
        return out
    }
    function openShortcut(id) {
        if (System.openStartShortcut(id)) {
            close()
        }
    }
    function openMoreShortcuts() {
        const p = screenPoint(moreShortcuts, 0, 0)
        Menus.open(shortcutsAvailable.slice(shortcutsShown).map(s => ({
            text: s.name.replace(/&/g, "&&"), icon: s.icon, action: () => root.openShortcut(s.id)
        })), p.x, p.y, { screen: root.screen ? root.screen.name : Shell.primaryScreen })
    }

    // The Power menu with the keyboard: the arrows through its entries,
    // Enter activates, Esc goes back to the button.
    function handlePowerMenuKey(event) {
        const entries = []
        for (let i = 0; i < powerEntries.children.length; ++i) {
            const e = powerEntries.children[i]
            if (e.available && e.text !== undefined) {
                entries.push(e)
            }
        }
        const at = entries.indexOf(powerButton.choice)
        switch (event.key) {
        case Qt.Key_Escape:
            powerButton.menuOpen = false
            if (!orbitHome) select("footer", footerItems.length - 1)
            return true
        case Qt.Key_Up:
            powerButton.choice = entries[at <= 0 ? entries.length - 1 : at - 1]
            break
        case Qt.Key_Down:
        case Qt.Key_Tab:
            powerButton.choice = entries[(at + 1) % entries.length]
            break
        case Qt.Key_Home:
            powerButton.choice = entries[0]
            break
        case Qt.Key_End:
            powerButton.choice = entries[entries.length - 1]
            break
        case Qt.Key_Return:
        case Qt.Key_Enter:
        case Qt.Key_Space:
            if (!event.isAutoRepeat && powerButton.choice && at >= 0) {
                const chosen = powerButton.choice
                powerButton.menuOpen = false
                chosen.clicked()
            }
            return true
        default:
            return false
        }
        if (powerButton.choice) {
            announce(qsTr("%1, %2 of %3").arg(powerButton.choice.text).arg(entries.indexOf(powerButton.choice) + 1).arg(entries.length))
        }
        return true
    }

    // Unless Settings > Start hides them: then all apps come first.
    // A letter chosen (§5.3) keeps only its apps: no pins either.
    readonly property bool showPinned: Config.startPinned && search.text.length === 0 && pinned.length > 0 && Apps.letter === ""

    // The keyboard's selection (docs/start-menu.md §8): the part it is in
    // ("search", "pins", "list", "results", "footer", startkeys.js) and its
    // place there: `pinnedSelection`, the list's and the results'
    // currentIndex, `footerSelection`. In the list and the pins it shows once
    // a key moves it; among the results at once, on the first.
    property string part: "search"
    property int pinnedSelection: -1
    property int footerSelection: -1
    property bool selecting: false
    readonly property bool selectionShown: selecting || part === "results"
    onPinnedChanged: {
        pinnedSelection = Math.min(pinnedSelection, pinned.length - 1)
        if (part === "pins" && pinnedSelection < 0)
            part = "search"
    }
    // Pins hidden while one is selected (Settings > Start, Start open): the
    // selection moves to the first of all apps, so Enter never launches a
    // tile that isn't there.
    onShowPinnedChanged: {
        if (!showPinned && part === "pins") {
            if (grid.count > 0)
                select("list", 0)
            else
                select("search", 0)
        }
        // Changing the header's height can leave the list at the old content
        // offset, with restored pins above the viewport. Reposition after
        // the header and delegates have completed their layout. If a keyboard
        // selection is active in all apps, keep it visible instead: otherwise
        // Enter could launch a tile outside the viewport.
        Qt.callLater(() => {
            if (part === "list" && grid.currentIndex >= 0)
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
        // MenuStack defers the chosen action until after it closes.
        const openedInOrbit = root.orbit
        const editStart = action => () => {
            if (openedInOrbit === root.orbit) action()
        }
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
            ? { key: "start.pin", text: qsTr("&Unpin from Start"), icon: "window-unpin", action: editStart(() => Shell.unpinFromStart(id)) }
            : { key: "start.pin", text: qsTr("&Pin to Start"), icon: "window-pin", action: editStart(() => Shell.pinToStart(id)) })
        if (pinnedTile) {
            entries.push({ key: "start.front", text: qsTr("Move to &front"), icon: "go-top", enabled: Shell.startPins.indexOf(id) > 0, action: editStart(() => Shell.moveStartPinToFront(id)) })
        }
        // Out of Start altogether, search included (§5.4); Settings > Start
        // brings it back.
        const hide = { key: "start.hide", text: qsTr("&Hide from Start"), icon: "view-hidden", action: editStart(() => Config.setStartHidden(id, true)) }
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
            { text: qsTr("&Copy"), icon: "edit-copy", action: () => root.activateResult(row) },
            { text: qsTr("Copy &expression"), icon: "edit-copy", action: () => { if (Results.copyExpression(row)) root.close() } }
        ], p.x, p.y, { screen: root.screen ? root.screen.name : Shell.primaryScreen })
    }

    // A shortcut to the app's launcher on the desktop. Start closes once it
    // is there; a failure is said here, and Start stays.
    function addToDesktop(id) {
        const launcher = Apps.desktopFile(id)
        const error = launcher === "" ? qsTr("Couldn't find this application's launcher.")
            : FileActions.createShortcut(Desktop.directory, launcher, "", FileActions.directoryId(Desktop.directory))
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
        property bool available: true
        visible: available
        onAvailableChanged: if (!available && powerButton.choice === entry) powerButton.choice = null
        width: parent ? parent.width : 0
        height: 36
        highlighted: powerButton.choice === entry
        Accessible.role: Accessible.MenuItem
        Accessible.name: text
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

    // The menu owns the translated names, availability and activation.
    // Search only offers the entries which can be chosen right now.
    Binding {
        target: Results
        property: "sessionActions"
        value: {
            const actions = []
            if (root.orbit && root.visible) {
                for (const entry of powerEntries.children) {
                    if (entry.available) actions.push({ id: entry.objectName, title: entry.text, icon: entry.icon.name || "system-log-out" })
                }
            }
            return actions
        }
    }

    // Follow screen changes while open, including output removal.
    Binding {
        target: Menus
        property: "startOutput"
        value: root.screen ? root.screen.name : ""
    }

    function open(target) {
        // A second Super can reopen the menu while it is still closing: it
        // turns back from where it is, as it was.
        if (!motion.closing || !Menus.onScreen(root, target)) {
            powerButton.menuOpen = false
            browsing = false
            Results.query = ""
            search.text = ""
            notice.hide()
            if (letterResetOnOpen) {
                Apps.letter = ""
            }
            resetSelection()
            Menus.placeOnTargetScreen(root, target)
            Apps.startOpened() // "New" lasts a few openings (§5.6)
            Power.refresh() // asked again, asynchronously (§7.1)
        }
        visible = true
        Shell.startMenuOpen = true
        motion.open()
        search.forceActiveFocus()
        updateBlur()
    }

    function updateBlur() {
        if (!visible) return
        if (orbit) Effects.setBlur(root, [Qt.rect(0, 0, width, height)])
        else Effects.setBlur(root, [motion.visibleArea], root.blurRadius)
    }
    onWidthChanged: if (orbit) updateBlur()
    onHeightChanged: if (orbit) updateBlur()
    onOrbitChanged: {
        browsing = false
        if (!visible) return
        // An open Start menu still offers actions for the previous list.
        if (Menus.isOpen) Menus.close()
        powerButton.menuOpen = false
        resetSelection()
        updateBlur()
    }
    onFooterItemsChanged: if (visible && part === "footer") resetSelection()

    function close() {
        if (!motion.opened) {
            return
        }
        powerButton.menuOpen = false
        Shell.startMenuOpen = false
        motion.close(!visible)
    }

    // Track the exact desktop entry across all outputs and desktops, even
    // when several entries share one taskbar button.
    readonly property var runningApps: orbit && visible ? new Set(Tasks.runningDesktopIds) : null
    function isRunning(id) { return !!runningApps && runningApps.has(id) }
    function launchApp(id) {
        if (id && !Apps.isHidden(id) && ((orbit && Tasks.showDesktopApp(id)) || Apps.launchId(id))) close()
    }
    function launch(row) {
        if (row >= 0 && row < grid.count) launchApp(Apps.idAt(row))
    }

    function activateResult(row) {
        if (orbit) {
            const action = Results.actionAt(row)
            if (action.kind === "app") {
                launchApp(action.id)
                return
            }
            if (action.kind === "session") {
                // A search hit must never sign out or turn off the machine
                // directly. Confirm the choice in the regular Power menu.
                for (const entry of powerEntries.children) {
                    if (entry.objectName === action.id && entry.available) {
                        powerButton.menuOpen = true
                        powerButton.choice = entry
                        announce(entry.text)
                        break
                    }
                }
                return
            }
        }
        if (Results.activate(row)) close()
    }

    // ---------------------------------------------------- keyboard selection --
    // The keys through the menu's parts (startkeys.js, docs/start-menu.md §8).

    function resetSelection() {
        part = searching ? "results" : "search"
        pinnedSelection = -1
        footerSelection = -1
        selecting = false
        grid.currentIndex = 0
        grid.positionViewAtBeginning()
        results.currentIndex = 0
        results.positionViewAtBeginning()
    }

    // What startkeys.js needs to know of the menu.
    function keyState() {
        return {
            part: part,
            index: part === "pins" ? pinnedSelection : part === "list" ? grid.currentIndex
                 : part === "results" ? results.currentIndex : part === "footer" ? footerSelection : 0,
            pins: showPinned ? pinned.length : 0,
            list: searching ? 0 : grid.count,
            results: searching ? results.count : 0,
            footer: footerItems.length,
            columns: pinColumns,
            searching: searching,
            page: Math.max(1, Math.floor(grid.height / 48) - 1)
        }
    }

    // Keeps an item of the list's header (a pinned tile) in sight.
    function revealPin(index) {
        const tile = grid.headerItem ? grid.headerItem.tileAt(index) : null
        if (tile) {
            const top = tile.mapToItem(grid.contentItem, 0, 0).y
            if (top < grid.contentY) {
                grid.contentY = top
            } else if (top + tile.height > grid.contentY + grid.height) {
                grid.contentY = top + tile.height - grid.height
            }
        }
    }

    function select(to, index) {
        part = to
        selecting = to !== "search"
        pinnedSelection = to === "pins" ? index : -1
        footerSelection = to === "footer" ? index : -1
        if (to === "pins") {
            revealPin(index)
        } else if (to === "list") {
            grid.currentIndex = index
            grid.positionViewAtIndex(index, ListView.Contain)
        } else if (to === "results") {
            results.currentIndex = index
            if (index === 0) {
                results.positionViewAtBeginning() // with its group's heading
            } else {
                results.positionViewAtIndex(index, ListView.Contain)
            }
        }
        announceSelection()
    }

    // A screen reader says what the selection is on: its name, its kind and
    // its place ("Kate, app, 3 of 12"), since the keyboard's focus stays in
    // the search field.
    function announceSelection() {
        let name = ""
        let kind = ""
        let index = 0
        let count = 0
        if (part === "pins" && pinnedSelection >= 0) {
            name = pinned[pinnedSelection].name
            kind = qsTr("pinned app")
            index = pinnedSelection
            count = pinned.length
        } else if (part === "list") {
            const row = grid.itemAtIndex(grid.currentIndex)
            name = row ? row.name : ""
            kind = qsTr("app")
            index = grid.currentIndex
            count = grid.count
        } else if (part === "results") {
            const row = results.itemAtIndex(results.currentIndex)
            name = row ? row.title : ""
            kind = !row ? "" : row.kind === "window" ? qsTr("window") : row.kind === "setting" ? qsTr("setting")
                : row.kind === "calculator" ? qsTr("result") : row.kind === "session" ? qsTr("Session") : qsTr("app")
            index = results.currentIndex
            count = results.count
        } else if (part === "footer" && footerSelection >= 0) {
            name = footerItems[footerSelection].name
            kind = qsTr("button")
            index = footerSelection
            count = footerItems.length
        }
        if (name !== "") {
            announce(qsTr("%1, %2, %3 of %4").arg(name).arg(kind).arg(index + 1).arg(count))
        }
    }

    function activateSelection() {
        if (part === "pins" && pinnedSelection >= 0) {
            launchApp(pinned[pinnedSelection].id)
        } else if (part === "list") {
            launch(grid.currentIndex)
        } else if (part === "results" || (part === "search" && searching)) {
            if (results.count > 0) {
                activateResult(results.currentIndex)
            }
        } else if (part === "footer" && footerSelection >= 0) {
            footerItems[footerSelection].activate()
        }
    }

    // The menu key, Shift+F10: the selection's menu, at it.
    function openSelectionMenu() {
        if (part === "pins" && pinnedSelection >= 0) {
            const tile = grid.headerItem ? grid.headerItem.tileAt(pinnedSelection) : null
            if (tile) {
                openAppMenu(tile, tile.width / 2, tile.height / 2, pinned[pinnedSelection].id, true)
            }
        } else if (part === "list") {
            const row = grid.itemAtIndex(grid.currentIndex)
            if (row) {
                openAppMenu(row, 48, row.height / 2, row.appId, false)
            }
        } else if (part === "results") {
            const row = results.itemAtIndex(results.currentIndex)
            if (row && row.kind === "app") {
                openAppMenu(row, 48, row.height / 2, row.resultId, false)
            } else if (row && row.kind === "calculator") {
                openCalculatorMenu(row, 48, row.height / 2, results.currentIndex)
            }
        }
    }

    // Alt+Shift+arrows: the selected pin one place on (§6).
    function movePinByKey(direction) {
        const to = StartKeys.movedPin(pinnedSelection, pinned.length, pinColumns, direction)
        if (to < 0) {
            return
        }
        const ids = pinned.map(p => p.id)
        const id = ids.splice(pinnedSelection, 1)[0]
        ids.splice(to, 0, id)
        Shell.moveStartPin(id, to + 1 < ids.length ? ids[to + 1] : "")
        const actual = pinned.findIndex(p => p.id === id)
        if (actual >= 0)
            select("pins", actual)
        else
            resetSelection()
    }

    readonly property var keyNames: ({
        [Qt.Key_Up]: "up", [Qt.Key_Down]: "down", [Qt.Key_Left]: "left", [Qt.Key_Right]: "right",
        [Qt.Key_Tab]: "tab", [Qt.Key_Backtab]: "backtab", [Qt.Key_Home]: "home", [Qt.Key_End]: "end",
        [Qt.Key_PageUp]: "pageup", [Qt.Key_PageDown]: "pagedown"
    })

    // Every key the search field gets, before it: what isn't the selection's
    // stays with the text (Ctrl+A, Shift+arrows, the clipboard, undo).
    function handleKey(event) {
        // An input method composing takes every key, arrows and Enter too.
        if (search.inputMethodComposing) {
            return
        }
        const noText = search.text.length === 0
        const shift = (event.modifiers & Qt.ShiftModifier) !== 0
        const alt = (event.modifiers & Qt.AltModifier) !== 0
        const ctrl = (event.modifiers & Qt.ControlModifier) !== 0
        if (powerButton.menuOpen && handlePowerMenuKey(event)) {
            event.accepted = true
            return
        }
        if (overview && orbitLoader.item && orbitLoader.item.handleKey(event)) {
            event.accepted = true
            return
        }
        if (orbitHome) {
            // Alt+letter enters the same alphabet as All apps.
            if (!alt || ctrl || shift || event.key < Qt.Key_A || event.key > Qt.Key_Z) return
            browsing = true
        }
        switch (event.key) {
        case Qt.Key_Escape:
            // A letter chosen goes first (§5.3), then Start.
            if (overview && !noText) {
                search.clear()
            } else if (letterEscape && noText && Apps.letter !== "") {
                chooseLetter("")
            } else if (overview && browsing) {
                browsing = false
                resetSelection()
            } else {
                close()
            }
            event.accepted = true
            return
        case Qt.Key_Backspace:
            if (letterByKeys && noText && Apps.letter !== "") {
                chooseLetter("")
                event.accepted = true
            }
            return
        case Qt.Key_Return:
        case Qt.Key_Enter:
            activateSelection()
            event.accepted = true
            return
        case Qt.Key_Space:
            if (noText && part !== "search") {
                activateSelection()
                event.accepted = true
            }
            return
        case Qt.Key_Menu:
        case Qt.Key_F10:
            // The selection's menu; in the field, the text's.
            if ((event.key === Qt.Key_Menu || shift) && part !== "search") {
                openSelectionMenu()
                event.accepted = true
            }
            return
        }
        const name = keyNames[event.key]
        if (alt && shift && part === "pins" && name !== undefined) {
            movePinByKey(name)
            event.accepted = true
            return
        }
        // Alt+letter, the keyboard's alphabet: only that letter's apps
        // (§5.3), or, without, the first of them among all apps.
        if (alt && !shift && !ctrl && noText && event.key >= Qt.Key_A && event.key <= Qt.Key_Z) {
            const letter = String.fromCharCode(event.key)
            if (letterByKeys) {
                chooseLetter(letter)
                if (Apps.letter === letter && grid.count > 0) {
                    select("list", 0)
                }
            } else if (Apps.letters.some(l => l.letter === letter)) {
                chooseLetter("")
                const row = Apps.rowForLetter(letter)
                Qt.callLater(() => {
                    select("list", row)
                    grid.positionViewAtIndex(row, ListView.Beginning)
                })
            }
            event.accepted = true
            return
        }
        // Alt+Left and Alt+Right: the letter before or after, mirrored
        // right to left as the swipe.
        if (letterByKeys && alt && !shift && !ctrl && noText && (name === "left" || name === "right")) {
            alphabet.stepLetter((name === "right") !== (root.LayoutMirroring.enabled) ? 1 : -1)
            event.accepted = true
            return
        }
        if (name === undefined || ctrl || alt || (shift && name !== "backtab")) {
            return
        }
        // Left and right move through the text unless the selection is in
        // the pins or the footer; Home and End while there is text.
        if ((name === "left" || name === "right") && !noText && part !== "footer") {
            return
        }
        if ((name === "home" || name === "end") && !noText) {
            return
        }
        const to = StartKeys.next(keyState(), name)
        if (to !== null) {
            select(to.part, to.index)
        }
        // Tab never leaves the menu, even with nothing to go to.
        event.accepted = to !== null || name === "tab" || name === "backtab" || name === "up" || name === "down"
    }

    Connections {
        target: Shell
        function onToggleStartRequested() {
            const target = Menus.targetScreen()
            if (motion.opened && Menus.onScreen(root, target)) {
                root.close()
            } else {
                root.open(target)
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

    // Removing a display can hide the layer without a focus change.
    // Reset the toggle so one swipe reopens it on the remaining display.
    onVisibleChanged: if (!visible && motion.opened) close()
    onActiveChanged: {
        if (!active && visible && !Menus.isOpen) {
            close()
        }
    }

    Rectangle {
        anchors.fill: parent
        visible: root.orbit
        color: Theme.backdrop
        opacity: motion.opacity
    }
    ShadowRoom {
        panels: [panel]
        onOutside: root.close()
    }
    Loader {
        id: orbitLoader
        anchors.fill: parent
        // A hover can dismiss Start before the client receives the drop.
        // Keep its native drag source alive until Qt reports the result.
        property bool dragging: false
        active: dragging || (root.visible && root.overview)
        visible: root.overview
        enabled: motion.opened
        opacity: motion.opacity
        z: root.orbitHome ? 1 : 0
        sourceComponent: OrbitOverview {
            appModel: Apps
            workspaces: Desktops
            capture: Capture
            relay: Relay
            onSettingsRequested: if (System.openStartShortcut("settings")) root.close()
            onTaskViewRequested: Shell.taskViewRequested()
            onWindowRequested: identifier => Shell.windowAction(identifier, "activate")
            pins: Config.startPinned ? root.pinned : []
            home: root.orbitHome
            panelWidth: root.panelWidth
            matchingWindows: Results.matchingWindows
            onLaunchRequested: id => root.launchApp(id)
            onReturnToRing: {
                root.browsing = false
                search.clear()
                root.resetSelection()
            }
            onLockRequested: lockButton.clicked()
            onPowerRequested: powerButton.menuOpen = true
            away: motion.away
            query: search.text.trim()
            onDismiss: root.close()
            onDragging: active => orbitLoader.dragging = active
            onBrowse: {
                root.browsing = true
                root.resetSelection()
                search.forceActiveFocus()
            }
            onAnnounce: message => root.announce(message)
            onAppMenuRequested: (item, x, y, id, pinned) => root.openAppMenu(item, x, y, id, pinned)
        }
    }

    Item {
        id: orbitActions
        visible: root.overview
        enabled: motion.opened
        opacity: motion.opacity
        z: 2
        anchors { right: parent.right; bottom: parent.bottom; rightMargin: 14; bottomMargin: 10 }
        width: 86
        height: 40
        Button {
            id: lockButton
            objectName: "orbitLock"
            width: 40
            height: 40
            padding: 0
            subtle: true
            Accessible.name: qsTr("Lock")
            onClicked: { root.close(); Shell.lock() }
            contentItem: Item {
                OrbitGlyph {
                    anchors.centerIn: parent
                    name: "lock"
                    width: 20
                }
            }
            FocusRing {
                visible: root.orbitHome ? !!orbitLoader.item && orbitLoader.item.lockSelected
                    : root.part === "footer" && root.footerSelection === root.footerItems.length - 2
            }
        }
    }

    // It comes 140 units from behind the taskbar, where the window cuts it,
    // and leaves the same way.
    PanelMotion {
        id: motion
        x: root.orbit ? Math.round((root.width - width) / 2) : root.bar.pad("left", root.edges, root.gap, root.room)
        y: root.orbit ? Math.round((root.height - height) / 2)
            : (root.edges & 1) ? root.bar.pad("top", root.edges, root.gap, root.room) : root.height - root.gap - height
        width: root.panelWidth
        height: root.panelHeight
        offset: root.orbit ? Qt.point(0, 0) : root.bar.towards(140)
        duration: root.overview ? 420 : Theme.slow
        onClosed: root.visible = false
        onVisibleAreaChanged: if (!root.orbit) root.updateBlur()

        Shadow {
            id: shadow
            target: panel
            opacity: panel.opacity
        }

        Rectangle {
            id: panel
            // Keep the text input focused on the ring, including for IMEs.
            opacity: root.orbitHome ? 0 : 1
            scale: root.orbitHome ? 1 - 0.04 * Theme.motion : 1
            Behavior on opacity {
                enabled: root.overview && !root.orbitHome && motion.opened
                Eased { duration: Theme.fast }
            }
            Behavior on scale {
                enabled: root.overview && !root.orbitHome && motion.opened
                Eased {}
            }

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
                readonly property int textMargin: root.overview ? 42 : root.expressive ? 24 : 18
                anchors { top: parent.top; left: parent.left; right: parent.right; margins: root.overview ? 8 : 24 }
                height: root.overview ? 44 : root.expressive ? 56 : 38
                radius: height / 2
                color: root.overview ? "transparent" : root.expressive ? Theme.surfaceContainerHigh : Theme.control
                border.width: search.activeFocus && !root.expressive && !root.overview ? 1 : 0
                border.color: Theme.accent

                OrbitGlyph {
                    visible: root.overview
                    anchors { left: parent.left; leftMargin: 10; verticalCenter: parent.verticalCenter }
                    width: 21
                    name: "search"
                }
                Rectangle {
                    visible: root.overview
                    anchors { left: parent.left; right: parent.right; bottom: parent.bottom }
                    height: 1
                    color: Theme.stroke
                }
                Text {
                    anchors { left: parent.left; leftMargin: searchBox.textMargin; verticalCenter: parent.verticalCenter }
                    visible: search.text.length === 0
                    text: root.overview ? qsTr("All apps") : Results.searchesSettings ? qsTr("Search apps, settings and windows") : qsTr("Search apps and windows")
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fontBody
                }

                MenuTextField {
                    id: search
                    font.pixelSize: root.overview ? Theme.fontBody + 4 : Theme.fontBody
                    anchors { left: parent.left; right: parent.right; leftMargin: searchBox.textMargin; rightMargin: searchBox.textMargin; verticalCenter: parent.verticalCenter }
                    mapToScreen: (x, y) => root.screenPoint(search, x, y)

                    onTextChanged: {
                        if (root.orbit) powerButton.menuOpen = false
                        Results.query = text
                        root.resetSelection()
                    }

                    // The keyboard stays in the search; the keys that move
                    // the selection are taken before the text gets them
                    // (handleKey, docs/start-menu.md §8).
                    activeFocusOnTab: false
                    onKeyPressed: event => root.handleKey(event)
                    Keys.onReleased: event => {
                        if (event.key === Qt.Key_Shift && orbitLoader.item) orbitLoader.item.shiftHeld = false
                    }
                }
            }

            Text {
                id: sectionTitle
                anchors { top: searchBox.bottom; left: parent.left; topMargin: root.overview ? 10 : 20; leftMargin: root.overview ? 18 : 32 }
                visible: !root.searching
                // "All apps" once the pinned apps have scrolled away.
                text: root.showPinned && (!grid.headerItem || grid.contentY < grid.headerItem.y + grid.headerItem.height - 40)
                    ? qsTr("Pinned") : qsTr("All apps")
                color: Theme.text
                font.pixelSize: Theme.fontBody
                font.weight: root.expressive ? Theme.weightEmphasis : Font.DemiBold

                // With the chip, the title lets go of the letter too.
                TapHandler {
                    enabled: letterChipButton.visible
                    cursorShape: Qt.PointingHandCursor
                    onTapped: root.chooseLetter("")
                }
            }
            // The letter chosen (§5.3), "R ×": a click lets go.
            Fill {
                id: letterChipButton
                objectName: "letterChip"
                anchors { left: sectionTitle.right; leftMargin: 8; verticalCenter: sectionTitle.verticalCenter }
                visible: !root.searching && root.letterChip && Apps.letter !== ""
                height: 24
                width: chipRow.implicitWidth + 20
                radius: height / 2
                color: chipMouse.containsMouse ? Theme.accentFillHover : Theme.accentFill
                Accessible.role: Accessible.Button
                Accessible.name: qsTr("Show all apps")
                Accessible.onPressAction: root.chooseLetter("")

                Row {
                    id: chipRow
                    anchors.centerIn: parent
                    spacing: 6
                    Text {
                        anchors.verticalCenter: parent.verticalCenter
                        text: Apps.letter
                        color: Theme.accentText
                        font.pixelSize: Theme.fontCaption
                        font.weight: Font.Bold
                    }
                    Icon {
                        anchors.verticalCenter: parent.verticalCenter
                        name: "window-close"
                        size: 12
                        onAccent: true
                    }
                }
                MouseArea {
                    id: chipMouse
                    anchors.fill: parent
                    hoverEnabled: true
                    cursorShape: Qt.PointingHandCursor
                    onClicked: root.chooseLetter("")
                }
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
                    topMargin: 10; leftMargin: root.overview ? 8 : 20; rightMargin: 4; bottomMargin: 8
                }
                clip: true
                // Detached while searching: hidden, it would still follow
                // every key.
                model: root.searching || root.orbitHome ? null : Apps
                visible: !root.searching && !root.orbitHome
                boundsBehavior: Flickable.StopAtBounds
                WheelScroll { area: alphabet }
                highlightFollowsCurrentItem: false
                // A pin dragged here goes back where it was (§6): nothing to
                // take.

                delegate: AppRow {
                    id: appRow
                    width: ListView.view.width
                    styleVariant: root.expressive ? "expressive" : ""
                    current: root.selecting && root.part === "list" && index === grid.currentIndex
                    launcherUrl: Apps.desktopUrl(appRow.appId)
                    running: root.isRunning(appRow.appId)
                    Drag.onDragStarted: root.pinDragOrbit = root.orbit
                    // A click on its letter keeps only that letter's apps
                    // (§5.3); on the letter chosen, all again.
                    letterChosen: Apps.letter !== ""
                    letterClickable: root.letterByListLetter && (Apps.letter === "" || root.letterClickAgain)
                    onLetterClicked: root.chooseLetter(Apps.letter === "" ? appRow.letter : "")
                    onLauncherDropped: root.launcherCopied()
                    onActivated: root.launch(index)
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

                    // While a pin or an app from the list is
                    // dragged over them (§6), the tiles make room where it
                    // would land, sliding with the theme's motion.
                    Item {
                        id: pinnedArea
                        objectName: "pinnedGrid"
                        readonly property int columns: root.pinColumns
                        readonly property real cellWidth: Math.floor(grid.width / columns)
                        readonly property real cellHeight: root.style.cellHeight
                        // Where the dragged app would land, and the pin it
                        // comes from (-1 for an app from the list).
                        property int dropSlot: -1
                        property int dragFrom: -1
                        readonly property int slots: root.pinned.length + (dropSlot >= 0 && dragFrom < 0 ? 1 : 0)
                        width: cellWidth * columns
                        height: Math.ceil(Math.max(1, slots) / columns) * cellHeight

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
                            const column = Math.max(0, Math.min(columns - 1, Math.floor(x / cellWidth)))
                            const row = Math.max(0, Math.floor(y / cellHeight))
                            return Math.min(row * columns + column, last)
                        }

                        Repeater {
                            id: pinnedTiles
                            model: root.pinned

                            delegate: AppTile {
                                id: pinnedTile
                                required property var modelData
                                readonly property int slot: pinnedArea.slotOf(index)
                                x: (slot % pinnedArea.columns) * pinnedArea.cellWidth
                                y: Math.floor(slot / pinnedArea.columns) * pinnedArea.cellHeight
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
                                current: root.selecting && root.part === "pins" && root.pinnedSelection === index
                                containerRadius: root.expressive ? Theme.shapeExtraLarge : 0
                                expressive: root.expressive
                                launcherUrl: Apps.desktopUrl(modelData.id)
                                Drag.onDragStarted: root.pinDragOrbit = root.orbit
                                onLauncherDropped: root.launcherCopied()
                                onActivated: root.launchApp(modelData.id)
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
                                return root.pinDragOrbit === root.orbit
                                    && drag.source !== null && drag.source.Window.window === root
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
                                if (Shell.moveStartPin(id, slot >= 0 && slot < others.length ? others[slot] : "")) {
                                    root.pinDropped = true
                                    drop.accept(Qt.CopyAction)
                                }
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

            // A sideways swipe over the list, a letter chosen (§5.3): the
            // letter after (fingers to the left, with natural scrolling) or
            // before, once a swipe. Up and down go on to the list.
            MouseArea {
                id: swipe
                objectName: "letterSwipe"
                anchors.fill: grid
                acceptedButtons: Qt.NoButton
                enabled: root.letterBySwipe && Apps.letter !== "" && !root.searching && !root.orbitHome
                // The swipe's way so far, in eighths of a degree; spent once
                // it chose, until the swipe (and its glide) ends.
                property real swept: 0
                property bool spent: false
                onWheel: wheel => {
                    if (Math.abs(wheel.angleDelta.x) <= Math.abs(wheel.angleDelta.y)) {
                        wheel.accepted = false
                        return
                    }
                    swipeEnd.restart()
                    if (!spent) {
                        swept += wheel.angleDelta.x
                        // 40 pixels of a touchpad (Qt: 12 units each).
                        if (Math.abs(swept) >= 480) {
                            spent = true
                            alphabet.stepLetter((swept < 0) !== root.LayoutMirroring.enabled ? 1 : -1)
                        }
                    }
                }
                Timer {
                    id: swipeEnd
                    interval: 250
                    onTriggered: {
                        swipe.swept = 0
                        swipe.spent = false
                    }
                }
            }

            // Under the pointer it swells; a press keeps only a letter's
            // apps (chooseLetter).
            Alphabet {
                id: alphabet
                objectName: "alphabet"
                anchors { top: grid.top; bottom: grid.bottom; right: parent.right; rightMargin: 12 }
                width: implicitWidth
                visible: !root.searching && grid.count > 0
                letters: root.searching ? [] : Apps.letters
                current: Apps.letter
                clickAgain: root.letterClickAgain
                wheelSteps: root.letterByWheel
                onChosen: letter => root.chooseLetter(letter)
            }

            // --- search results ---
            // In groups (docs/start-menu.md §4.3), each under its heading.
            ListView {
                id: results
                objectName: "searchResults"
                anchors {
                    top: searchBox.bottom; bottom: footer.top
                    left: parent.left; right: parent.right
                    topMargin: root.overview ? 0 : 12; bottomMargin: 8
                    leftMargin: root.overview ? 8 : 20; rightMargin: root.overview ? 8 : 20
                }
                visible: root.searching
                clip: true
                model: Results
                boundsBehavior: Flickable.StopAtBounds
                WheelScroll {}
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
                        : section === "session" ? qsTr("Session")
                        : qsTr("Calculator")
                    color: root.overview ? Theme.textSecondary : Theme.text
                    font.pixelSize: root.overview ? Theme.fontCaption : Theme.fontBody
                    font.weight: root.expressive ? Theme.weightEmphasis : Font.DemiBold
                }

                delegate: ResultRow {
                    id: resultRow
                    width: ListView.view.width
                    styleVariant: root.expressive ? "expressive" : ""
                    current: root.part === "results" && ListView.isCurrentItem
                    launcherUrl: kind === "app" ? Apps.desktopUrl(resultId) : ""
                    running: kind === "app" && root.isRunning(resultId)
                    keyHint: !root.overview ? "" : current ? qsTr("Enter")
                        : kind === "window" && orbitLoader.item ? String(orbitLoader.item.windowNumber(resultId) || "") : ""
                    onActivated: root.activateResult(index)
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

            // --- footer: user, shortcuts, Power ---
            // The shortcuts chosen in Settings (docs/start-menu.md §7.2) sit
            // between the user's name and Power; when they don't fit the name
            // is cut first, down to the initial, then the last ones go into
            // "…".
            Rectangle {
                id: footer
                visible: !root.orbitHome && !(root.overview && root.searching)
                // Changing the bar height can uncover the ring on a short
                // display. Never keep a hidden power action on the keyboard.
                onVisibleChanged: if (!visible && powerButton) powerButton.menuOpen = false
                objectName: "startFooter"
                anchors { left: parent.left; right: parent.right; bottom: parent.bottom }
                height: root.overview && root.searching ? 0 : 60
                color: "transparent"

                Rectangle {
                    anchors { left: parent.left; right: parent.right; top: parent.top }
                    height: 1
                    color: Theme.stroke
                }

                Row {
                    id: user
                    anchors { left: parent.left; leftMargin: 32; verticalCenter: parent.verticalCenter }
                    spacing: 12

                    Rectangle {
                        width: 32
                        height: 32
                        radius: 16
                        // Expressive: M3's avatar in primary container.
                        color: root.expressive ? Theme.primaryContainer : Theme.accent
                        Accessible.role: Accessible.StaticText
                        Accessible.name: Shell.userName
                        Text {
                            anchors.centerIn: parent
                            text: Shell.userInitial
                            color: root.expressive ? Theme.primaryContainerText : "white"
                            font.pixelSize: Theme.fontBody
                            font.weight: Font.DemiBold
                        }
                    }
                    Text {
                        objectName: "startUserName"
                        anchors.verticalCenter: parent.verticalCenter
                        width: Math.min(implicitWidth, root.nameWidth)
                        visible: width >= 24
                        text: Shell.userName
                        color: Theme.text
                        font.pixelSize: Theme.fontBody
                        elide: Text.ElideRight
                    }
                }

                component FooterButton: Button {
                    id: footerButton
                    property string iconName
                    property bool selected: false
                    width: 40
                    height: 40
                    padding: 0
                    subtle: true
                    Accessible.role: Accessible.Button
                    contentItem: Item {
                        Icon {
                            anchors.centerIn: parent
                            name: footerButton.iconName
                        }
                    }
                    FocusRing { visible: footerButton.selected }

                    // Its name, above it, after a moment under the pointer.
                    Rectangle {
                        objectName: "footerTip"
                        visible: tipDelay.shown && footerButton.hovered && footerButton.Accessible.name !== ""
                        anchors { horizontalCenter: parent.horizontalCenter; bottom: parent.top; bottomMargin: 6 }
                        width: tipText.implicitWidth + 16
                        height: tipText.implicitHeight + 8
                        radius: Theme.radiusOverlay
                        color: Theme.popup
                        border.width: 1
                        border.color: Theme.stroke
                        z: 2
                        Text {
                            id: tipText
                            anchors.centerIn: parent
                            text: footerButton.Accessible.name
                            color: Theme.text
                            font.pixelSize: Theme.fontCaption
                        }
                    }
                    Timer {
                        id: tipDelay
                        property bool shown: false
                        interval: 500
                        running: footerButton.hovered
                        onRunningChanged: if (!running) shown = false
                        onTriggered: shown = true
                    }
                }

                Row {
                    id: shortcuts
                    objectName: "startShortcuts"
                    anchors { right: parent.right; rightMargin: root.overview ? 24 : 68; verticalCenter: parent.verticalCenter }
                    spacing: 4
                    layoutDirection: Qt.LeftToRight

                    Repeater {
                        model: root.shortcutsShown
                        delegate: FooterButton {
                            required property int index
                            readonly property var shortcut: root.shortcutsAvailable[index]
                            objectName: "startShortcut:" + shortcut.id
                            iconName: shortcut.icon
                            selected: root.part === "footer" && root.footerSelection === index
                            Accessible.name: shortcut.name
                            onClicked: root.openShortcut(shortcut.id)
                        }
                    }
                    FooterButton {
                        id: moreShortcuts
                        objectName: "startMoreShortcuts"
                        visible: root.overflowShown
                        iconName: "overflow-menu"
                        selected: root.part === "footer" && root.footerSelection === root.shortcutsShown
                        Accessible.name: qsTr("More shortcuts")
                        onClicked: root.openMoreShortcuts()
                    }
                }

                // Power, where Windows has its button: lock, sleep,
                // hibernate, sign out (closes Vela, not the computer),
                // restart, shut down (§7.1).
                Button {
                    id: powerButton
                    objectName: "startPower"
                    parent: root.overview ? orbitActions : footer
                    anchors { right: parent.right; rightMargin: root.overview ? 0 : 24; verticalCenter: parent.verticalCenter }
                    // In the panel's corner, 24 from its side (10 from below).
                    outerRadius: panel.radius
                    outerGap: 24
                    width: 40
                    height: 40
                    padding: 0
                    subtle: true
                    checked: menuOpen
                    property bool menuOpen: false
                    // The entry the keyboard is on while the menu is open.
                    property Item choice: null
                    onMenuOpenChanged: choice = null
                    Accessible.role: Accessible.ButtonMenu
                    Accessible.name: qsTr("Power")
                    onClicked: menuOpen = !menuOpen

                    FocusRing {
                        visible: !powerButton.menuOpen && (root.orbitHome ? !!orbitLoader.item && orbitLoader.item.powerSelected
                            : root.part === "footer" && root.footerSelection === root.footerItems.length - 1)
                    }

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
                        objectName: "powerMenu"
                        anchors { right: parent.right; bottom: parent.top; bottomMargin: 8 }
                        width: 200
                        height: powerEntries.implicitHeight + 8
                        radius: Theme.radiusOverlay
                        color: Theme.popup
                        border.width: 1
                        border.color: Theme.stroke
                        enabled: powerButton.menuOpen
                        opacity: powerButton.menuOpen ? 1 : 0
                        visible: opacity > 0
                        Behavior on opacity { Eased { duration: Theme.fast } }
                        Accessible.role: Accessible.PopupMenu
                        Accessible.name: qsTr("Power")

                        Column {
                            id: powerEntries
                            x: 4
                            y: 4
                            width: parent.width - 8

                            PowerEntry {
                                objectName: "powerLock"
                                icon.name: "system-lock-screen"
                                text: qsTr("Lock")
                                onClicked: { root.close(); Shell.lock() }
                            }
                            PowerEntry {
                                objectName: "powerSleep"
                                icon.name: "system-suspend"
                                text: qsTr("Sleep")
                                available: Power.canSuspend
                                onClicked: { root.close(); Power.suspend() }
                            }
                            PowerEntry {
                                objectName: "powerHibernate"
                                icon.name: "system-suspend-hibernate"
                                text: qsTr("Hibernate")
                                available: Power.canHibernate
                                onClicked: { root.close(); Power.hibernate() }
                            }
                            PowerEntry {
                                objectName: "powerSignOut"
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
                                objectName: "powerRestart"
                                icon.name: "system-reboot"
                                text: qsTr("Restart")
                                onClicked: Shell.reboot()
                            }
                            PowerEntry {
                                objectName: "powerShutDown"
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
