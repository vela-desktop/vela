// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Files.Backend
import Vela.Controls
import "viewkeys.js" as ViewKeys

// An Explorer tab: the address bar, the command bar, the navigation pane and
// the content (Home, This PC or a folder), with its history. Selection,
// keyboard and right-click menus live here too (docs/renderer.md §14.9, the
// same as the desktop's).
PageLayout {
    id: page
    property var menus // the window's MenuStack
    property var win // the window: tabs, dialogs, view preferences
    property string location: "home:"

    readonly property bool isFolder: location.startsWith("/")
    readonly property bool isTrash: location === Places.trash
    readonly property bool quickPeekVisible: !!peek?.visible
    readonly property bool writable: isFolder && !isTrash
    readonly property string title: location === "home:" ? qsTr("Home") : location === "thispc:" ? qsTr("This PC") : Places.displayName(location)
    readonly property string icon: location === "home:" ? "go-home" : location === "thispc:" ? "computer" : Places.iconFor(location)
    readonly property var model: isFolder ? folder : null
    readonly property bool showHidden: win.showHidden
    readonly property string viewMode: isFolder ? win.viewModeFor(location) : "details"
    property bool viewFocused: keys.activeFocus
    readonly property Item focusTarget: keys
    readonly property bool currentView: !!win && (win.current === undefined || win.current === page)
    property int viewRevision: 0

    function forgetArrival() {
        ++viewRevision
        folder.cancelArrival()
    }
    onCurrentViewChanged: if (!currentView) forgetArrival()

    // --- history ---
    LocationHistory {
        id: history
        onRevisited: key => page.navigate(key, "", true)
    }
    readonly property bool canGoBack: history.canGoBack
    readonly property bool canGoForward: history.canGoForward
    readonly property bool canGoUp: isFolder && location !== "/"

    function navigate(loc, select, fromHistory) {
        if (loc === "") return
        forgetArrival()
        if (!fromHistory) history.visit(loc)
        renamingPath = ""
        renameKey = ""
        retryRenamePath = ""
        retryRenameText = ""
        location = loc
        if (isFolder) {
            folder.path = loc
            if (select) folder.selectPath(select)
        }
        focusView()
    }
    function back() { history.back() }
    function forward() { history.forward() }
    function up() {
        if (!canGoUp) return
        const parent = location.substring(0, location.lastIndexOf("/")) || "/"
        navigate(parent, location)
    }
    function refresh() {
        if (isFolder) folder.reload()
        else if (location === "thispc:") Places.refreshDrives()
        else if (location === "home:") Places.refreshRecent()
    }
    // A drive not mounted yet: udisks mounts it (asking for the password if
    // needed), then we go there (or open it in a new tab).
    property string mountingVolume: ""
    property var newTabMounts: []
    function openVolume(volume) {
        mountingVolume = volume
        Places.mount(volume)
    }
    function openVolumeInNewTab(volume) {
        if (newTabMounts.includes(volume)) return
        newTabMounts = newTabMounts.concat([volume])
        Places.mount(volume)
    }
    Connections {
        target: Places
        function onMounted(volume, path, error) {
            const inNewTab = page.newTabMounts.includes(volume)
            const here = volume === page.mountingVolume
            if (!here && !inNewTab) return
            if (here) page.mountingVolume = ""
            if (inNewTab) page.newTabMounts = page.newTabMounts.filter(v => v !== volume)
            if (path !== "") {
                if (inNewTab) page.openInNewTab(path)
                if (here) page.navigate(path)
            } else if (error !== "") {
                page.showError(error)
            }
        }
    }
    function openInNewTab(loc) { if (loc !== "") win.newTab(loc, "") }
    function search(text) { if (isFolder) folder.search = text }
    function focusView() { if (currentView && !win.inputBlocked) keys.forceActiveFocus() }
    function focusAddress() { addressBar.focusAddress() }
    function focusSearch() { addressBar.focusSearch() }
    function showError(message) { win.showError(message) }

    FolderModel {
        id: folder
        arrivalsBlocked: !!page.win?.inputBlocked
        showHidden: page.showHidden
        onModelReset: {
            if (page.renamingPath && folder.listedKey(page.renamingPath) !== page.renameKey)
                page.cancelRename()
        }
        onEntryRetiring: path => {
            if (page.renamingPath === path || page.retryRenamePath === path)
                page.cancelRename()
        }
        onPathAppeared: (row, rename) => {
            contentLoader.item?.ensureVisible?.(row)
            if (rename && page.currentView && !win.inputBlocked && !page.renamingPath)
                page.beginRename(folder.pathAt(row))
        }
    }
    Connections {
        target: Ops
        function onCreated(path, rename, request, entryKey) {
            if (page.isFolder)
                folder.receiveArrival(path, rename, request, page.currentView && !page.renamingPath, entryKey)
        }
    }

    // --- mouse selection ---
    property string pendingSingle: ""
    function pressItem(row, button, modifiers) {
        pendingSingle = ""
        focusView()
        if (button === Qt.RightButton || button === Qt.MiddleButton) {
            if (!folder.isSelected(row)) folder.select(row)
            return
        }
        if (modifiers & Qt.ShiftModifier) {
            folder.extendSelection(row, (modifiers & Qt.ControlModifier) !== 0)
        } else if (modifiers & Qt.ControlModifier) {
            folder.toggle(row)
        } else if (!folder.isSelected(row)) {
            folder.select(row)
        } else {
            folder.currentIndex = row
            pendingSingle = folder.pathAt(row) // among several selected: on release only it stays (if not dragging)
        }
    }
    function releaseItem(row, button, modifiers) {
        if (pendingSingle && pendingSingle === folder.pathAt(row) && folder.isSelected(row)
                && button === Qt.LeftButton && !(modifiers & (Qt.ControlModifier | Qt.ShiftModifier))) {
            folder.select(row)
        }
        pendingSingle = ""
    }
    function dragUrls(row) {
        folder.selectionVersion // reread when the selection changes
        return folder.isSelected(row) ? folder.selectedUrls() : [folder.urlAt(row)]
    }

    // --- opening ---
    function activate(row) {
        const path = folder.pathAt(row)
        if (folder.isDirAt(row)) {
            navigate(path)
        } else if (!isTrash) {
            Ops.open([path])
        }
    }
    // The selection, or the items a menu was opened on: the selection may
    // change under an open menu (a file created or pasted is selected). What
    // is gone in the meantime is left out.
    function openSelection() { openItems(folder.selectedPaths()) }
    function openItems(items) {
        const paths = items.filter(p => folder.indexOf(p) >= 0)
        if (paths.length === 0) return
        const first = folder.indexOf(paths[0])
        if (paths.length === 1 && folder.isDirAt(first)) {
            navigate(paths[0])
            return
        }
        const files = paths.filter(p => !folder.isDirAt(folder.indexOf(p)))
        paths.filter(p => folder.isDirAt(folder.indexOf(p))).forEach(p => openInNewTab(p))
        if (files.length > 0 && !isTrash) Ops.open(files)
    }

    // --- operations ---
    property string renamingPath: ""
    property string renameKey: ""
    property string retryRenamePath: ""
    property string retryRenameText: ""
    readonly property alias copyAction: copyCommand
    Command {
        id: copyCommand
        commandId: "file.copy"
        text: qsTr("Copy")
        icon.name: "edit-copy"
        hint: qsTr("Ctrl+C")
        tooltip: qsTranslate("CommandBar", "Copy (Ctrl+C)")
        enabled: page.currentView && page.isFolder && folder.selectionCount > 0
        onTriggered: Ops.copy(folder.selectedPaths())
    }
    function copyEntry(paths) {
        return copyCommand.menuEntry(() => Ops.copy(paths), () => !!page && paths.length > 0)
    }
    function cutSelection() { if (folder.selectionCount > 0 && writable) Ops.cut(folder.selectedPaths()) }
    // Resolve the original destination even after navigation. A command
    // can still run there, but may only take the selection of its original
    // view. A replaced folder or clipboard, or a closed tab, cancels it.
    function atDestination(call, clipboard) {
        const owner = page
        const destination = location
        const identity = folder.directoryId
        const revision = viewRevision
        const clip = clipboard ? Ops.clipboardToken : ""
        return () => {
            if (!owner || !owner.win || (owner.win.tabs && !owner.win.tabs.includes(owner)))
                return
            if (clipboard && (!Ops.canPaste || clip !== Ops.clipboardToken))
                return
            if (!destination.startsWith("/") || destination === Places.trash
                    || !folder.matchesDirectory(destination, identity))
                return
            const current = revision === owner.viewRevision && owner.currentView && owner.location === destination
            call(destination, current ? folder.expectArrival() : "", identity)
        }
    }

    function paste() {
        if (writable)
            atDestination((directory, request, id) => Ops.paste(directory, request, id), true)()
    }
    function createFolder() {
        if (writable)
            atDestination((directory, request, id) => Ops.createFolder(directory, request, id))()
    }
    function dropHere(urls, action) {
        if (writable)
            atDestination((directory, request, id) => Ops.drop(urls, directory, action, request, id))()
    }
    function beginRename(path, key = folder.listedKey(path)) {
        // A delayed menu action cannot retarget an active draft or retry.
        if (renamingPath || win.inputBlocked || !writable || !currentView || !key || key !== folder.listedKey(path))
            return
        retryRenamePath = ""
        retryRenameText = ""
        renameKey = key
        renamingPath = path
    }
    function renameSelection() {
        if (writable && folder.selectionCount === 1)
            beginRename(folder.selectedPaths()[0])
    }
    function finishRename(path, newName) {
        if (!path || renamingPath !== path) return
        renamingPath = ""
        const key = renameKey
        if (!key || key !== folder.listedKey(path)) {
            cancelRename()
            return
        }
        const result = Ops.rename(path, newName, key)
        retryRenamePath = ""
        retryRenameText = ""
        if (result.error) {
            if (result.retry) {
                retryRenamePath = path
                retryRenameText = newName
            } else {
                renameKey = ""
                folder.reload()
            }
            win.showError(result.error, page)
            return
        }
        renameKey = ""
        if (result.path) {
            if (folder.search)
                folder.reload()
            else
                folder.receiveArrival(result.path, false, folder.expectArrival(), currentView, result.key)
        }
        focusView()
    }
    function afterError() {
        if (retryRenamePath && renameKey && folder.listedKey(retryRenamePath) === renameKey) {
            renamingPath = retryRenamePath
            return
        }
        cancelRename()
    }
    function cancelRename() {
        renamingPath = ""
        renameKey = ""
        retryRenamePath = ""
        retryRenameText = ""
        focusView()
    }
    function deleteSelection(permanent) { deleteItems(folder.selectedPaths(), permanent) }
    function deleteItems(paths, permanent, captured) {
        if (paths.length === 0 || (!writable && !isTrash)) return
        if (permanent || isTrash) {
            const title = paths.length === 1
                ? qsTr("Permanently delete \"%1\"?").arg(Places.displayName(paths[0]))
                : qsTr("Permanently delete these %n item(s)?", "", paths.length)
            const plan = captured || folder.deletionPlan(paths)
            const owner = page
            win.confirm(title, qsTr("This can't be undone."), qsTr("Delete"), () => {
                if (owner && owner.win && (!owner.win.tabs || owner.win.tabs.includes(owner)))
                    Ops.deletePermanently(plan)
            })
        } else {
            Ops.trash(paths, captured || folder.deletionPlan(paths))
        }
    }
    property string emptyRequest: ""
    function askEmptyTrash() {
        emptyRequest = Ops.trashSelection.request()
    }
    Connections {
        target: Ops.trashSelection
        function onReady(id, plan, count) {
            if (page.emptyRequest !== id) return
            page.emptyRequest = ""
            if (!page.currentView || win.inputBlocked || !count) return
            win.confirm(qsTr("Empty the Recycle Bin?"), qsTr("All the items in the Recycle Bin will be permanently deleted."),
                qsTr("Empty"), () => Ops.deletePermanently(plan))
        }
    }
    function zoom(delta) {
        const modes = ["details", "small", "medium", "large"]
        const i = Math.max(0, Math.min(modes.length - 1, modes.indexOf(viewMode) + delta))
        win.setViewMode(location, modes[i])
    }

    // --- menus (docs/renderer.md §14.9) ---
    function openMenu(entries, x, y, keyboard) {
        menus.open(entries, x, y, { keyboard: !!keyboard })
    }

    // The entries apps add for these files (KDE service menus), in their
    // submenus: a group of their own in the menu, before Properties.
    function serviceEntries(paths) {
        const out = []
        const submenus = Object.create(null) // a submenu may be called "constructor"
        for (const a of ServiceMenus.actionsFor(paths)) {
            const entry = { key: a.key, text: a.text, icon: a.icon, action: () => ServiceMenus.run(a.id, paths) }
            if (a.submenu) {
                if (!submenus[a.submenu]) {
                    submenus[a.submenu] = { text: a.submenu, children: [] }
                    out.push(submenus[a.submenu])
                }
                submenus[a.submenu].children.push(entry)
            } else {
                out.push(entry)
            }
        }
        return out
    }
    function newEntries() {
        const entries = [
            { get text() { return qsTr("&Folder") }, icon: "folder-new", get shortcut() { return qsTr("Ctrl+Shift+N") }, action: atDestination((dir, request, id) => Ops.createFolder(dir, request, id)) },
            { get text() { return qsTr("&Shortcut") }, icon: "insert-link", action: atDestination((dir, request, id) => Ops.newShortcut(dir, id)) },
            { separator: true },
            { get text() { return qsTr("&Text Document") }, icon: "text-plain", action: atDestination((dir, request, id) => Ops.createFile(dir, "", request, id)) }
        ]
        Ops.templates().forEach(t => entries.push({ text: t.name.replace(/&/g, "&&"), icon: t.icon, action: atDestination((dir, request, id) => Ops.createFile(dir, t.path, request, id, t.key)) }))
        return entries
    }
    function sortEntries() {
        const sort = (text, column) => ({ get text() { return text() }, radio: true, checked: folder.sortColumn === column, action: () => folder.sortBy(column, folder.sortDescending) })
        return [
            sort(() => qsTr("&Name"), 0), sort(() => qsTr("&Date modified"), 1), sort(() => qsTr("&Type"), 2), sort(() => qsTr("Si&ze"), 3),
            { separator: true },
            { get text() { return qsTr("&Ascending") }, radio: true, checked: !folder.sortDescending, action: () => folder.sortBy(folder.sortColumn, false) },
            { get text() { return qsTr("D&escending") }, radio: true, checked: folder.sortDescending, action: () => folder.sortBy(folder.sortColumn, true) }
        ]
    }
    function viewEntries() {
        const directory = page.location
        const mode = (text, value, shortcut, icon) => ({ get text() { return text() }, icon: icon, radio: true, checked: viewMode === value, get shortcut() { return shortcut() }, action: () => win.setViewMode(directory, value) })
        return [
            mode(() => qsTr("&Large icons"), "large", () => qsTr("Ctrl+Shift+2"), "view-list-icons"),
            mode(() => qsTr("&Medium icons"), "medium", () => qsTr("Ctrl+Shift+3"), "view-list-icons"),
            mode(() => qsTr("&Small icons"), "small", () => qsTr("Ctrl+Shift+4"), "view-list-text"),
            mode(() => qsTr("&Details"), "details", () => qsTr("Ctrl+Shift+6"), "view-list-details"),
            { separator: true },
            { get text() { return qsTr("S&how") }, icon: "view-visible", children: [
                { get text() { return qsTr("&Preview pane") }, checked: win.pane === "preview", shortcut: "Alt+P", action: () => win.togglePane("preview") },
                { get text() { return qsTr("&Details pane") }, checked: win.pane === "details", get shortcut() { return qsTr("Alt+Shift+P") }, action: () => win.togglePane("details") },
                { separator: true },
                { get text() { return qsTr("&Hidden items") }, checked: page.showHidden, shortcut: "Ctrl+H", action: () => win.showHidden = !win.showHidden }
            ] }
        ]
    }
    function moreEntries() {
        const directory = page.location
        const propertyTargets = folder.selectionCount > 0 ? folder.selectedPaths() : [page.location]
        return [
            { get text() { return qsTr("Select &all") }, icon: "edit-select-all", shortcut: "Ctrl+A", action: () => folder.selectAll() },
            { get text() { return qsTr("Select &none") }, icon: "edit-select-none", action: () => folder.clearSelection() },
            { get text() { return qsTr("&Invert selection") }, icon: "edit-select-invert", action: () => folder.invertSelection() },
            { separator: true },
            { get text() { return qsTr("Open in &Terminal") }, icon: "utilities-terminal-symbolic", enabled: page.isFolder, action: () => System.openTerminal(directory) },
            { get text() { return qsTr("P&roperties") }, icon: "document-properties", get shortcut() { return qsTr("Alt+Enter") },
              action: () => Ops.showProperties(propertyTargets) }
        ]
    }

    // The menu of one or more items.
    function itemMenu(row, x, y, keyboard) {
        if (!folder.isSelected(row)) folder.select(row)
        openMenu(itemEntries(folder.selectedPaths()), x, y, keyboard)
    }
    function itemEntries(paths) {
        const removal = folder.deletionPlan(paths)
        if (isTrash) {
            return [
                { get text() { return qsTr("&Restore") }, icon: "edit-undo", action: () => Ops.restoreFromTrash(paths, removal) },
                { separator: true },
                { get text() { return qsTr("Cu&t") }, icon: "edit-cut", enabled: false },
                { get text() { return qsTr("&Delete permanently") }, icon: "edit-delete", get shortcut() { return qsTr("Del") }, action: () => page.deleteItems(paths, true, removal) },
                { separator: true },
                { key: "file.properties", get text() { return qsTr("P&roperties") }, icon: "document-properties", action: () => Ops.showProperties(paths) }
            ]
        }
        const single = paths.length === 1 ? paths[0] : ""
        const listed = single ? folder.listedKey(single) : ""
        const singleDir = single !== "" && folder.isDirAt(folder.indexOf(single))
        const files = paths.filter(p => !folder.isDirAt(folder.indexOf(p)))
        const entries = [{ iconRow: [
            { key: "file.cut", icon: "edit-cut", get text() { return qsTr("Cut") }, action: () => Ops.cut(paths) },
            Object.assign(copyEntry(paths), { key: "file.copy" }),
            { key: "file.rename", icon: "edit-rename", get text() { return qsTr("Rename") }, enabled: !!listed, action: () => page.beginRename(single, listed) },
            { key: "file.share", icon: "document-share", get text() { return qsTr("Share") }, enabled: files.length > 0, action: () => Ops.share(files) },
            { key: "file.delete", icon: "edit-delete", get text() { return qsTr("Delete") }, action: () => Ops.trash(paths, removal) }
        ] }]
        entries.push({ key: "file.open", get text() { return qsTr("&Open") }, icon: "document-open", get shortcut() { return qsTr("Enter") }, action: () => page.openItems(paths) })
        if (singleDir) {
            entries.push({ key: "file.newTab", get text() { return qsTr("Open in new &tab") }, icon: "page-new", action: () => page.openInNewTab(single) })
            entries.push({ key: "file.newWindow", get text() { return qsTr("Open in new &window") }, icon: "window-new", action: () => Ops.newWindow(single) })
        }
        if (single !== "" && !singleDir) {
            const apps = Ops.appsFor(single)
            const openWith = apps.map(a => ({ text: a.name.replace(/&/g, "&&"), icon: a.icon, action: () => Ops.openWith(a.id, single) }))
            if (openWith.length > 0) openWith.push({ separator: true })
            openWith.push({ get text() { return qsTr("Choose another app") }, action: () => Ops.chooseApp(single) })
            entries.push({ key: "file.openWith", get text() { return qsTr("Open &with") }, icon: "document-open", children: openWith })
        }
        // A shortcut: where the original is.
        if (single !== "" && Ops.isLink(single)) {
            const target = Ops.linkTarget(single)
            entries.push({ key: "file.location", get text() { return qsTr("Open file &location") }, icon: "folder-open-symbolic",
                action: () => page.navigate(target.substring(0, target.lastIndexOf("/")) || "/", target) })
        }
        if (files.length > 0 && files.length === paths.length) {
            const favorite = Places.allFavorites(files)
            entries.push(favorite
                ? { key: "file.favorite", get text() { return qsTr("Remove from &Favorites") }, icon: "starred-symbolic", action: () => files.forEach(p => Places.setFavorite(p, false)) }
                : { key: "file.favorite", get text() { return qsTr("Add to &Favorites") }, icon: "starred-symbolic", action: () => files.forEach(p => Places.setFavorite(p, true)) })
        }
        if (singleDir) {
            entries.push(Places.isPinned(single)
                ? { key: "file.quickAccess", get text() { return qsTr("Unpin from &Quick access") }, icon: "window-unpin", action: () => Places.unpin(single) }
                : { key: "file.quickAccess", get text() { return qsTr("Pin to &Quick access") }, icon: "window-pin", action: () => Places.pin(single) })
            entries.push({ key: "file.terminal", get text() { return qsTr("Open in &Terminal") }, icon: "utilities-terminal-symbolic", action: () => System.openTerminal(single) })
        }
        if (single !== "" && Ops.isArchive(single)) {
            entries.push({ key: "file.extract", get text() { return qsTr("Extract &all...") }, icon: "archive-extract", action: atDestination((dir, request) => Ops.extractAll(single, request, removal)) })
        }
        entries.push(
            { key: "file.compress", get text() { return qsTr("Co&mpress to") }, icon: "archive-insert", children: [
                { get text() { return qsTr("&ZIP file") }, icon: "application-zip", action: atDestination((dir, request) => Ops.compress(paths, "zip", request, removal)) },
                { get text() { return qsTr("&7z file") }, icon: "application-x-7z-compressed", action: atDestination((dir, request) => Ops.compress(paths, "7z", request, removal)) },
                { get text() { return qsTr("&TAR file") }, icon: "application-x-tar", action: atDestination((dir, request) => Ops.compress(paths, "tar", request, removal)) }
            ] },
            { key: "file.copyPath", get text() { return qsTr("Copy as &path") }, icon: "edit-copy-path", get shortcut() { return qsTr("Ctrl+Shift+C") }, action: () => Ops.copyAsPath(paths) },
            { key: "file.createShortcut", get text() { return qsTr("Create &shortcut") }, icon: "insert-link", enabled: writable, action: atDestination((dir, request) => Ops.createLinks(paths, request, removal)) })
        const services = serviceEntries(paths)
        if (services.length > 0) entries.push({ separator: true }, ...services)
        entries.push(
            { separator: true },
            { key: "file.properties", get text() { return qsTr("P&roperties") }, icon: "document-properties", get shortcut() { return qsTr("Alt+Enter") }, action: () => Ops.showProperties(paths) })
        return entries
    }
    // The menu of the folder's empty space.
    function backgroundMenu(x, y, keyboard) {
        if (!isFolder) return
        openMenu(backgroundEntries(), x, y, keyboard)
    }
    function backgroundEntries() {
        const directory = page.location
        if (isTrash) {
            return [
                { key: "folder.view", get text() { return qsTr("&View") }, icon: "view-list-icons", children: viewEntries() },
                { key: "folder.sort", get text() { return qsTr("S&ort by") }, icon: "view-sort", children: sortEntries() },
                { key: "folder.refresh", get text() { return qsTr("R&efresh") }, icon: "view-refresh", action: () => page.refresh() },
                { separator: true },
                { get text() { return qsTr("&Empty Recycle Bin") }, icon: "trash-empty", enabled: folder.count > 0, action: () => page.askEmptyTrash() }
            ]
        }
        const entries = [
            { key: "folder.view", get text() { return qsTr("&View") }, icon: "view-list-icons", children: viewEntries() },
            { key: "folder.sort", get text() { return qsTr("S&ort by") }, icon: "view-sort", children: sortEntries() },
            { key: "folder.refresh", get text() { return qsTr("R&efresh") }, icon: "view-refresh", action: () => page.refresh() },
            { separator: true }
        ]
        if (Ops.undoText !== "") {
            const token = Ops.undoToken
            const label = Ops.undoText
            entries.push({ key: "folder.undo", commandId: "undo:" + token,
                           get text() { return qsTr("&Undo ") + label }, icon: "edit-undo", shortcut: "Ctrl+Z",
                           get enabled() { return Ops.undoToken === token },
                           action: () => Ops.undoOffered(token) })
        }
        entries.push(
            { key: "folder.paste", get text() { return qsTr("&Paste") }, icon: "edit-paste", shortcut: "Ctrl+V", enabled: Ops.canPaste, action: atDestination((dir, request, id) => Ops.paste(dir, request, id), true) })
        if (Ops.canPaste) {
            entries.push({ key: "folder.pasteShortcut", get text() { return qsTr("Paste &shortcut") }, icon: "insert-link", action: atDestination((dir, request, id) => Ops.pasteLinks(dir, request, id), true) })
        }
        entries.push(
            { separator: true },
            { key: "folder.new", get text() { return qsTr("&New") }, icon: "list-add", children: newEntries() },
            { separator: true },
            { key: "folder.terminal", get text() { return qsTr("Open in &Terminal") }, icon: "utilities-terminal-symbolic", action: () => System.openTerminal(directory) })
        const services = serviceEntries([page.location])
        if (services.length > 0) entries.push({ separator: true }, ...services)
        entries.push(
            { separator: true },
            { key: "folder.properties", get text() { return qsTr("P&roperties") }, icon: "document-properties", action: () => Ops.showProperties([directory]) })
        return entries
    }

    // --- keyboard ---
    property string typed: "" // the letters typed in a row: jump to the name
    Timer { id: typedReset; interval: 900; onTriggered: page.typed = "" }

    Item {
        id: keys
        focus: true
        Keys.onPressed: event => {
            const ctrl = event.modifiers & Qt.ControlModifier
            const shift = event.modifiers & Qt.ShiftModifier
            const alt = event.modifiers & Qt.AltModifier
            const view = contentLoader.item
            event.accepted = true
            // Quick preview: Space or Esc closes it; the arrows go on moving the selection.
            if (peek?.visible && (event.key === Qt.Key_Space || event.key === Qt.Key_Escape)) peek.hide()
            else if (peek?.visible && peek.kind === "pdf" && (event.key === Qt.Key_PageUp || event.key === Qt.Key_PageDown))
                peek.pageBy(event.key === Qt.Key_PageUp ? -1 : 1)
            else if (event.key === Qt.Key_Space && !ctrl && !alt && page.isFolder && folder.selectionCount === 1) {
                preview.active = true
                peek.show(folder.selectedPaths()[0])
            }
            // Back and Forward (Alt+arrows): Main.qml, for the whole window.
            else if (alt && event.key === Qt.Key_Up) page.up()
            else if (event.key === Qt.Key_Backspace && !page.typed) page.back()
            else if (event.key === Qt.Key_F5 || (ctrl && event.key === Qt.Key_R)) page.refresh()
            else if (alt && event.key === Qt.Key_P) win.togglePane(shift ? "details" : "preview")
            else if (!page.isFolder) event.accepted = false
            else if (ctrl && shift && event.key === Qt.Key_N) page.createFolder()
            else if (ctrl && shift && event.key === Qt.Key_C) Ops.copyAsPath(folder.selectedPaths())
            else if (ctrl && shift && ViewKeys.viewModeFor(event.key, event.nativeScanCode) !== "")
                win.setViewMode(page.location, ViewKeys.viewModeFor(event.key, event.nativeScanCode))
            else if (ctrl && event.key === Qt.Key_A) folder.selectAll()
            else if (event.modifiers === Qt.ControlModifier && event.key === Qt.Key_C) {
                if (!event.isAutoRepeat && page.currentView && !win.inputBlocked)
                    copyCommand.trigger(keys)
            }
            else if (ctrl && event.key === Qt.Key_X) page.cutSelection()
            else if (ctrl && event.key === Qt.Key_V) page.paste()
            else if (ctrl && event.key === Qt.Key_Z) Ops.undo()
            else if (ctrl && event.key === Qt.Key_H) win.showHidden = !win.showHidden
            else if (event.key === Qt.Key_Delete) page.deleteSelection(shift)
            else if (event.key === Qt.Key_F2) page.renameSelection()
            else if (alt && (event.key === Qt.Key_Return || event.key === Qt.Key_Enter))
                Ops.showProperties(folder.selectionCount > 0 ? folder.selectedPaths() : [page.location])
            else if (event.key === Qt.Key_Return || event.key === Qt.Key_Enter) page.openSelection()
            else if (event.key === Qt.Key_Menu || (shift && event.key === Qt.Key_F10)) {
                // The selection's menu, even with the current row moved off
                // it (Ctrl+arrows); the folder's only without a selection.
                const p = page.mapToItem(null, page.width / 2, page.height / 2)
                if (folder.selectionCount > 0) page.openMenu(page.itemEntries(folder.selectedPaths()), p.x, p.y, true)
                else page.backgroundMenu(p.x, p.y, true)
            }
            else if (event.key === Qt.Key_Home || event.key === Qt.Key_End) {
                const row = event.key === Qt.Key_Home ? 0 : folder.count - 1
                page.moveTo(row, shift, ctrl)
            }
            else if ([Qt.Key_Up, Qt.Key_Down, Qt.Key_Left, Qt.Key_Right, Qt.Key_PageUp, Qt.Key_PageDown].indexOf(event.key) >= 0) {
                if (folder.count === 0) return
                if (folder.currentIndex < 0) { page.moveTo(0, false, false); return }
                if (view && view.step) page.moveTo(view.step(event.key), shift, ctrl)
            }
            else if (event.text.length === 1 && event.text.charCodeAt(0) > 32 && !ctrl && !alt) {
                // Typing a name jumps to the matching item.
                page.typed += event.text
                typedReset.restart()
                const row = folder.find(page.typed, page.typed.length === 1 ? folder.currentIndex : folder.currentIndex - 1)
                if (row >= 0) page.moveTo(row, false, false)
            }
            else event.accepted = false
        }
    }
    // The peek follows the selection while it is open.
    Connections {
        target: folder
        function onSelectionVersionChanged() {
            if (!peek?.visible) return
            if (folder.selectionCount === 1) peek.path = folder.selectedPaths()[0]
            else peek.hide()
        }
    }
    onLocationChanged: peek?.hide()
    onRenamingPathChanged: {
        if (renamingPath) {
            peek?.hide()
            const view = contentLoader.item
            if (viewMode === "details" && view) view.horizontalOffset = 0
            view?.ensureVisible?.(folder.indexOf(renamingPath))
        }
    }
    function moveTo(row, shift, ctrl) {
        if (row < 0 || row >= folder.count) return
        if (shift) folder.extendSelection(row, ctrl, true)
        else if (ctrl) folder.currentIndex = row
        else folder.select(row)
        if (contentLoader.item && contentLoader.item.ensureVisible) contentLoader.item.ensureVisible(row)
    }

    // --- look ---
    header: AddressBar {
        id: addressBar
        tab: page
        anchors { left: parent.left; right: parent.right; top: parent.top }
    }
    commands: CommandBar {
        id: commandBar
        tab: page
        anchors { left: parent.left; right: parent.right; top: parent.top }
    }
    body: FilesLayer {
        anchors.fill: parent

        NavPane {
            id: nav
            anchors { left: parent.left; top: parent.top; bottom: statusBar.top }
            width: page.win.navWidth
            current: page.location
            onNavigate: location => page.navigate(location)
            onOpenInNewTab: location => page.openInNewTab(location)
            onEmptyTrashRequested: page.askEmptyTrash()
            onOpenVolume: volume => page.openVolume(volume)
            onOpenVolumeInNewTab: volume => page.openVolumeInNewTab(volume)
            onContextMenu: (entries, x, y, keyboard) => page.openMenu(entries, x, y, keyboard)
        }
        // The pane's border: drag to widen it.
        Rectangle {
            id: splitter
            anchors { left: nav.right; top: parent.top; bottom: statusBar.top }
            width: 1
            color: Theme.divider
            MouseArea {
                anchors { fill: parent; leftMargin: -4; rightMargin: -4 }
                cursorShape: Qt.SplitHCursor
                onPositionChanged: mouse => {
                    if (pressed) page.win.navWidth = Math.max(160, Math.min(420, mapToItem(nav.parent, mouse.x, 0).x))
                }
            }
        }

        Loader {
            id: contentLoader
            objectName: "folderContent"
            anchors { left: splitter.right; right: sidePane.active ? paneSplitter.left : parent.right; top: parent.top; bottom: statusBar.top }
            sourceComponent: page.location === "home:" ? homeComponent
                : page.location === "thispc:" ? thisPcComponent
                : page.viewMode === "details" ? detailsComponent : iconComponent
        }
        // Keep the text input outside the recycled rows. A scattered batch
        // can reset the view while the user is still typing. Losing focus
        // to that reset would submit an unfinished name.
        Item {
            anchors.fill: contentLoader
            anchors.topMargin: contentLoader.item?.viewport?.y ?? 0
            clip: true
            Loader {
                active: page.renamingPath !== ""
                readonly property rect box: active && contentLoader.item?.renameRect
                    ? contentLoader.item.renameRect() : Qt.rect(0, 0, 0, 0)
                x: box.x
                y: box.width > 0 ? box.y + (box.height ? (box.height - height) / 2 : 0) : -height
                width: box.width
                sourceComponent: RenameField {
                    path: page.renamingPath
                    name: path.substring(path.lastIndexOf("/") + 1)
                    initialText: page.retryRenamePath === path ? page.retryRenameText : ""
                    isDir: folder.isDirAt(folder.indexOf(path))
                    centered: page.viewMode === "large" || page.viewMode === "medium"
                    onDone: newName => page.finishRename(path, newName)
                    onCancelled: page.cancelRename()
                }
            }
        }
        // The preview or details pane, on the right (widened by dragging its
        // border). Instantiated lazily via Loader so closed panes do zero I/O.
        Rectangle {
            id: paneSplitter
            visible: sidePane.active
            anchors { right: sidePane.left; top: parent.top; bottom: statusBar.top }
            width: 1
            color: Theme.divider
            MouseArea {
                anchors { fill: parent; leftMargin: -4; rightMargin: -4 }
                cursorShape: Qt.SplitHCursor
                onPositionChanged: mouse => {
                    if (pressed) {
                        const x = mapToItem(sidePane.parent, mouse.x, 0).x
                        page.win.paneWidth = Math.max(200, Math.min(sidePane.parent.width / 2, sidePane.parent.width - x))
                    }
                }
            }
        }
        Loader {
            id: sidePane
            objectName: "sidePaneLoader"
            active: page.win.pane !== "" && page.location !== "home:" && page.location !== "thispc:"
            visible: active
            anchors { right: parent.right; top: parent.top; bottom: statusBar.top }
            width: page.win.paneWidth
            sourceComponent: PreviewPane {
                tab: page
                mode: page.win.pane || "preview"
            }
        }

        Component { id: homeComponent; HomePage { tab: page } }
        Component { id: thisPcComponent; ThisPcPage { tab: page } }
        Component { id: detailsComponent; DetailsView { tab: page; operations: Ops; model: folder } }
        Component { id: iconComponent; IconView { tab: page; operations: Ops; model: folder; mode: page.viewMode } }

        StatusBar {
            id: statusBar
            anchors { left: parent.left; right: parent.right; bottom: parent.bottom }
            model: page.model
            viewMode: page.viewMode
            message: page.location === "thispc:" ? qsTr("%n drive(s)", "", Places.drives.length) : ""
            onViewRequested: mode => page.win.setViewMode(page.location, mode)
        }
    }

    // Space builds the preview for this tab only. Keep the instance so
    // reopening a file can display its last result while Files refreshes it.
    Loader {
        id: preview
        anchors.fill: parent
        z: 100
        active: false
        sourceComponent: QuickPeek { tab: page }
    }
    readonly property QuickPeek peek: preview.item as QuickPeek

    Component.onCompleted: focusView()
}
