// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

DialogWindow {
    id: root
    form: Qt.resolvedUrl("FileDialogs.qml")

    Connections {
        target: Menus
        function onShareRequested(paths, screen) { root.dialog()?.openShare(paths, screen) }
        function onOpenWithRequested(path, screen) { root.dialog()?.openWith(path, screen) }
        function onNewShortcutRequested(folder, screen, directoryId) { root.dialog()?.openShortcut(folder, screen, directoryId) }
    }
    // From Explorer too.
    Connections {
        target: Shell
        function onShareRequested(paths) { root.dialog()?.openShare(paths, Shell.primaryScreen) }
        function onOpenWithRequested(path) { root.dialog()?.openWith(path, Shell.primaryScreen) }
        function onNewShortcutRequested(folder, screen, directoryId) { root.dialog()?.openShortcut(folder, screen, directoryId) }
        function onShareOnScreenRequested(paths, screen) { root.dialog()?.openShare(paths, screen) }
        function onOpenWithOnScreenRequested(path, screen) { root.dialog()?.openWith(path, screen) }
    }
}
