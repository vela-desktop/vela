// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

// Task View and the window menu capture a desktop by its session key.
// Labels and availability follow the live list. The compositor performs
// the last lookup when it executes the command.
QtObject {
    id: actions
    required property QtObject source
    signal renameRequested(string key)
    signal backgroundRequested()

    function destinations(window, current) {
        const result = []
        const desktops = source
        for (let i = 0; i < desktops.keys.length; ++i) {
            if (i === current)
                continue
            const key = desktops.keys[i]
            const label = desktops.names[i]
            result.push({
                commandId: "desktop:" + key,
                get text() {
                    const index = desktops.keys.indexOf(key)
                    return (desktops.names[index] ?? label).replace(/&/g, "&&")
                },
                get enabled() { return desktops.keys.includes(key) },
                action: () => { if (desktops.keys.includes(key)) desktops.moveWindow(window, key) }
            })
        }
        return result
    }

    function desktopMenu(key: string): var {
        const desktops = source
        const index = () => desktops.keys.indexOf(key)
        const valid = () => index() >= 0
        const left = () => index() > 0
        const right = () => valid() && index() < desktops.keys.length - 1
        const close = () => valid() && desktops.keys.length > 1
        return [
            { get text() { return qsTranslate("TaskView", "&Rename") }, icon: "edit-rename",
                get enabled() { return valid() }, action: () => { if (valid()) actions.renameRequested(key) } },
            { get text() { return qsTranslate("TaskView", "Choose &background") }, icon: "draw-brush-symbolic",
                action: () => actions.backgroundRequested() },
            { separator: true },
            { get text() { return qsTranslate("TaskView", "Move &left") }, icon: "go-previous",
                get enabled() { return left() }, action: () => { if (left()) desktops.move(key, -1) } },
            { get text() { return qsTranslate("TaskView", "Move r&ight") }, icon: "go-next",
                get enabled() { return right() }, action: () => { if (right()) desktops.move(key, 1) } },
            { separator: true },
            { get text() { return qsTranslate("TaskView", "&Close") }, icon: "window-close",
                get enabled() { return close() }, action: () => { if (close()) desktops.remove(key) } }
        ]
    }
}
