// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

DialogWindow {
    id: root
    form: Qt.resolvedUrl("PropertiesDialog.qml")

    Connections {
        target: Menus
        function onPropertiesRequested(paths, screen) {
            root.dialog()?.openProperties(paths, screen)
        }
    }
    // From Explorer too (vela-files), through the shell's socket.
    Connections {
        target: Shell
        function onPropertiesRequested(paths) { Menus.showProperties(paths, Shell.primaryScreen) }
        function onPropertiesOnScreenRequested(paths, screen) { Menus.showProperties(paths, screen) }
    }
}
