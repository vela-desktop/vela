// SPDX-FileCopyrightText: 2026 Vela contributors
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

QtObject {
    signal sizeCounted(int token, real bytes, real onDisk, int files, int folders)
    property int token: 0
    property int mode: 0o700
    property string replacement: ""
    property string target: ""
    property var attempts: []

    function describe(paths) {
        const first = paths[0] === "/old"
        const info = { name: paths[0].slice(1), isDir: true, mine: true, token: ++token,
                       entryKey: first ? "original" : (replacement === "name" ? "other" : "renamed"),
                       readOnly: !(mode & 0o200), permissions: mode }
        if (target) info.linkTargetKey = !first && replacement === "target" ? "other" : target
        return info
    }

    function setAttributes(id, readOnly, permissions) {
        attempts = attempts.concat([{ id, readOnly, permissions }])
        if (attempts.length === 1) {
            if (replacement === "write") {
                mode = 0o500
                return { success: false, reloadRequired: true }
            }
            const result = { success: false, entryKey: "original" }
            if (target) result.linkTargetKey = target
            return result
        }
        if (permissions >= 0) mode = permissions
        if (readOnly >= 0) mode = readOnly ? mode & ~0o222 : mode | 0o200
        return { success: true, entryKey: "updated", permissions: mode }
    }
}
