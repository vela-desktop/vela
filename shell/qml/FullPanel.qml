// SPDX-FileCopyrightText: 2027 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

// FullPanelWindows attaches a panel to a compatible window when it becomes
// visible. A hidden panel can stay attached while a sibling uses the window.
FocusScope {
    id: panel
    anchors.fill: parent
    visible: false
    enabled: visible
    readonly property var host: Window.window
    property string targetOutput: ""
    signal dismiss(bool hidden)

    function onScreen(screen) {
        return !screen || Screen.name === screen.name
    }

    function showOn(screen) {
        if (visible && !onScreen(screen))
            visible = false
        targetOutput = screen ? screen.name : ""
        visible = true
    }

    Connections {
        target: panel.host
        function onActiveChanged() {
            if (panel.visible && !panel.host.active)
                panel.dismiss(false)
        }
        // Display removal can hide a layer without a focus change.
        function onVisibleChanged() {
            if (panel.visible && !panel.host.visible)
                panel.dismiss(true)
        }
    }
}
