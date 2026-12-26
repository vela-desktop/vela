// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound

import QtQuick

// LayerShellQt needs the window before the first map. Keep that window
// and its signal routes, but build the form only for an actual request.
// The loader takes its size from the form, including its shadow.
Window {
    id: host
    required property url form
    visible: false
    color: "transparent"
    width: body.width
    height: body.height

    function dialog() {
        if (!body.active) {
            body.setSource(form, { host })
            body.active = true
        }
        return body.item
    }
    onActiveChanged: {
        if (!active && body.item)
            body.item.deactivate()
    }

    Loader {
        id: body
        active: false
        focus: true
    }
}
