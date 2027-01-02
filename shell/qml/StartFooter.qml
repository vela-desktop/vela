// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// The search field owns real focus and the IME. The footer tracks
// command IDs, so a change of width can never turn a shortcut into Power.
QtObject {
    id: footer
    required property TextInput editor
    required property real availableWidth
    required property var shortcuts
    property string selectedId
    signal openShortcut(string id)
    signal openMore(string initialCommand)
    signal powerRequested()

    readonly property CommandLayout layout: CommandLayout {
        availableWidth: footer.availableWidth
        commandIds: footer.shortcuts.map(s => "shortcut:" + s.id)
        itemWidth: 44
        overflowWidth: 44
    }
    readonly property int shown: layout.shown
    readonly property bool overflow: layout.overflow
    readonly property var items: {
        const out = shortcuts.slice(0, shown).map(s => ({ id: "shortcut:" + s.id, name: s.name }))
        if (overflow)
            out.push({ id: layout.overflowId, name: qsTranslate("StartMenu", "More shortcuts") })
        out.push({ id: "power", name: qsTranslate("StartMenu", "Power") })
        return out
    }
    readonly property string currentId: selectedId === "power" ? "power" : layout.placement(selectedId)
    readonly property int currentIndex: items.findIndex(item => item.id === currentId)
    readonly property string announcement: {
        const item = items[currentIndex]
        return item ? qsTranslate("StartMenu", "%1, %2, %3 of %4")
            .arg(item.name).arg(qsTranslate("StartMenu", "button")).arg(currentIndex + 1).arg(items.length) : ""
    }

    function select(index: int) {
        if (!editor.inputMethodComposing || index < 0)
            selectedId = items[index]?.id ?? ""
    }

    function activate() {
        if (editor.inputMethodComposing || currentIndex < 0)
            return
        if (currentId === "power")
            powerRequested()
        else if (currentId === layout.overflowId)
            openMore(selectedId)
        else
            openShortcut(shortcuts[currentIndex].id)
    }

    function entries() {
        return shortcuts.slice(shown).map(s => {
            const id = s.id
            const current = () => footer?.shortcuts.find(item => item.id === id)
            return {
                commandId: "shortcut:" + id,
                get text() { return (current()?.name ?? "").replace(/&/g, "&&") },
                get icon() { return current()?.icon ?? "" },
                get enabled() { return !!current() },
                action: () => { if (current()) footer.openShortcut(id) }
            }
        })
    }
}
