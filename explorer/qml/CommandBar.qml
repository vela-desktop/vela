// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound

import QtQuick
import Vela.Controls

// The same buttons determine both placements. Measure their real labels
// after a language, theme or font change, including the group dividers.
Item {
    id: bar
    objectName: "fileCommands"
    required property var tab
    height: 48

    readonly property bool hasSelection: tab.model && tab.model.selectionCount > 0
    readonly property bool writable: tab.isFolder && !tab.isTrash
    readonly property var commands: tab.isTrash
        ? [empty, restore, sort, view] : [add, cut, copy, paste, rename, share, remove, sort, view]
    property var displaced: null

    CommandLayout {
        id: layout
        availableWidth: details.x - row.x - 8
        commandIds: bar.commands.map(b => b.commandId)
        widths: bar.commands.map(b => b.implicitWidth + b.before)
        alwaysOverflow: true
        overflowWidth: more.implicitWidth + 13
        onShownChanged: bar.relocate()
    }

    function relocate() {
        if (!visible || !tab.currentView || tab.win.inputBlocked)
            return
        const current = commands.find(b => b.activeFocus || b.focus)
        if (current && !layout.direct(current.commandId)) {
            displaced = current
            more.forceActiveFocus(Qt.TabFocusReason)
        } else if (more.activeFocus && displaced && layout.direct(displaced.commandId)) {
            const target = displaced
            displaced = null
            if (target.enabled)
                target.forceActiveFocus(Qt.TabFocusReason)
        }
    }

    function openMenu(entries, item) {
        const p = item.mapToItem(null, 0, item.height)
        tab.menus.open(entries, p.x, p.y + 2, {
            keyboard: item.visualFocus, initialCommand: item === more ? displaced?.commandId : ""
        })
    }

    // Capture paths before dismissal. The action may run after a new
    // selection, navigation or a tab change. The visibility preferences
    // for a file's context menu do not remove toolbar commands.
    function overflowEntries() {
        const paths = tab.model?.selectedPaths() ?? []
        const entries = commands.slice(layout.shown).map(b => b.entry(paths))
        if (entries.length)
            entries.push({ separator: true })
        return entries.concat(tab.moreEntries())
    }

    component FileButton: ToolButton {
        id: button
        required property string commandId
        property int before: 2
        property string label: text
        property var capture
        property var submenu
        menu: !!submenu
        visible: layout.direct(commandId)
        objectName: "command:" + commandId

        function entry(paths) {
            if (button === copy)
                return bar.tab.copyEntry(paths)
            const ready = enabled
            const invoke = ready ? capture?.(paths) : null
            return {
                commandId: commandId,
                get text() { return button?.label ?? "" },
                get icon() { return button?.icon.name ?? "" },
                get enabled() { return !!button && ready },
                children: ready ? submenu?.() : undefined,
                action: invoke
            }
        }
        onClicked: {
            if (submenu)
                bar.openMenu(submenu(), button)
            else if (capture)
                capture(bar.tab.model?.selectedPaths() ?? [])()
        }
    }

    component GroupBreak: Item {
        width: 9
        height: 24
        anchors.verticalCenter: parent.verticalCenter
        Rectangle { anchors.centerIn: parent; width: 1; height: parent.height; color: Theme.divider }
    }

    Row {
        id: row
        x: 12
        anchors.verticalCenter: parent.verticalCenter
        spacing: 2
        FileButton {
            id: add
            commandId: "file.new"
            before: 0
            icon.name: "list-add"
            text: qsTr("New")
            usable: bar.writable
            submenu: () => bar.tab.newEntries()
        }
        GroupBreak { visible: cut.visible }
        FileButton {
            id: cut
            commandId: "file.cut"
            before: 13
            icon.name: "edit-cut"
            label: qsTranslate("TabPage", "Cut")
            tooltip: qsTr("Cut (Ctrl+X)")
            usable: bar.hasSelection && bar.writable
            capture: paths => () => Ops.cut(paths)
        }
        FileButton {
            id: copy
            commandId: bar.tab.copyAction.commandId
            action: bar.tab.copyAction
            text: ""
            tooltip: bar.tab.copyAction.tooltip
        }
        FileButton {
            id: paste
            commandId: "file.paste"
            icon.name: "edit-paste"
            label: qsTr("Paste")
            tooltip: qsTr("Paste (Ctrl+V)")
            usable: Ops.canPaste && bar.writable
            capture: () => bar.tab.atDestination((dir, request, id) => Ops.paste(dir, request, id), true)
        }
        FileButton {
            id: rename
            commandId: "file.rename"
            icon.name: "edit-rename"
            label: qsTranslate("TabPage", "Rename")
            tooltip: qsTr("Rename (F2)")
            usable: bar.tab.model && bar.tab.model.selectionCount === 1 && bar.writable
            capture: paths => {
                const key = bar.tab.model.listedKey(paths[0])
                return () => {
                    if (key && bar.tab.currentView && bar.tab.model?.selectedPaths()[0] === paths[0])
                        bar.tab.beginRename(paths[0], key)
                }
            }
        }
        FileButton {
            id: share
            commandId: "file.share"
            icon.name: "document-share"
            label: tooltip
            tooltip: qsTr("Share")
            usable: bar.hasSelection
            capture: paths => {
                const m = bar.tab.model
                const files = paths.filter(p => !m.isDirAt(m.indexOf(p)))
                return () => { if (files.length) Ops.share(files) }
            }
        }
        FileButton {
            id: remove
            commandId: "file.delete"
            icon.name: "edit-delete"
            label: qsTranslate("TabPage", "Delete")
            tooltip: qsTr("Delete (Del)")
            usable: bar.hasSelection && bar.writable
            capture: paths => {
                const target = bar.tab.model.deletionPlan(paths)
                return () => Ops.trash(paths, target)
            }
        }
        FileButton {
            id: empty
            commandId: "trash.empty"
            before: 0
            icon.name: "trash-empty"
            text: qsTr("Empty Recycle Bin")
            usable: bar.tab.model && bar.tab.model.count > 0
            capture: () => () => { if (bar.tab.currentView && bar.tab.isTrash) bar.tab.askEmptyTrash() }
        }
        FileButton {
            id: restore
            commandId: "trash.restore"
            icon.name: "edit-undo"
            text: qsTr("Restore the selected items")
            usable: bar.hasSelection
            capture: paths => {
                const target = bar.tab.model.deletionPlan(paths)
                return () => Ops.restoreFromTrash(paths, target)
            }
        }
        GroupBreak { visible: sort.visible }
        FileButton {
            id: sort
            commandId: "file.sort"
            before: 13
            icon.name: "view-sort"
            text: qsTr("Sort")
            usable: bar.tab.isFolder
            submenu: () => bar.tab.sortEntries()
        }
        FileButton {
            id: view
            commandId: "file.view"
            icon.name: "view-list-icons"
            text: qsTr("View")
            usable: bar.tab.isFolder
            submenu: () => bar.tab.viewEntries()
        }
        GroupBreak { visible: layout.shown > 0 }
        ToolButton {
            id: more
            objectName: "command:more"
            icon.name: "view-more-horizontal-symbolic"
            tooltip: qsTr("See more")
            usable: bar.tab.isFolder
            onActiveFocusChanged: if (!activeFocus && !bar.tab.menus?.isOpen) bar.displaced = null
            onClicked: bar.openMenu(bar.overflowEntries(), more)
        }
    }

    ToolButton {
        id: details
        objectName: "command:details"
        anchors { right: parent.right; rightMargin: 12; verticalCenter: parent.verticalCenter }
        icon.name: "help-about"
        text: qsTr("Details")
        tooltip: qsTr("Details pane (Alt+Shift+P)")
        checked: bar.tab.win.pane === "details"
        usable: bar.tab.isFolder
        onClicked: bar.tab.win.togglePane("details")
    }
}
