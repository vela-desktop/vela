// SPDX-FileCopyrightText: 2026 Vela contributors
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

QtObject {
    function canRename(path) { return true }
    function renameWithKey(path, name, key) {
        return path === "/old" && name === "new" && key === "original" ? "renamed" : ""
    }
}
