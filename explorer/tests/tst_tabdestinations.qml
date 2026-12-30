// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest

Item {
    width: 900
    height: 600

    TabTestCase {
        name: "FilesTabDestinations"

        function test_destination_data() {
            const cases = []
            for (const command of ["folder", "file", "shortcut", "paste", "links"]) {
                for (const change of ["navigate", "switch", "close", "remove", "clipboard"]) {
                    if (change === "clipboard" && command !== "paste" && command !== "links")
                        continue
                    for (const when of ["inMenu", "queued"])
                        cases.push({ tag: [command, change, when].join("-"), command, change, when })
                }
            }
            return cases
        }

        function test_destination(data) {
            Ops.clipboardToken = "first"
            const origin = data.change === "remove" ? Ops.disposableDirectory(false) : TestFolder
            verify(origin.length > 0)
            if (origin !== TestFolder)
                c.navigate(origin)
            const menus = c.menus
            const key = c.model.directoryId
            const entries = c.backgroundEntries()
            const create = entries.find(e => e.key === "folder.new")
            const target = data.command === "paste" ? entries.find(e => e.key === "folder.paste")
                : data.command === "links" ? entries.find(e => e.key === "folder.pasteShortcut")
                : create.children[{ folder: 0, shortcut: 1, file: 3 }[data.command]]
            menus.open([target], 20, 20, { keyboard: true })
            const change = () => {
                if (data.change === "navigate") c.navigate(directory)
                if (data.change === "switch") win.currentIndex = 1
                if (data.change === "close") win.closeTab(2)
                if (data.change === "remove") compare(Ops.disposableDirectory(true), origin)
                if (data.change === "clipboard") Ops.clipboardToken = "changed"
            }
            if (data.when === "inMenu") {
                change()
                wait(10)
            }
            menus.panels[0].trigger(0, true)
            if (data.when === "queued")
                change()
            wait(20)
            if (["close", "remove", "clipboard"].includes(data.change)) {
                compare(asked.count, 0)
            } else {
                compare(asked.count, 1)
                compare(asked.signalArguments[0][0], data.command)
                compare(asked.signalArguments[0][1][0], origin)
                if (data.command === "shortcut") {
                    verify(key)
                    compare(asked.signalArguments[0][1][1], key)
                } else
                    compare(asked.signalArguments[0][1][1], "", "no selection in a different view")
            }
        }
    }
}
