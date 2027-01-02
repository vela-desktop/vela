// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

// A panel may request its photos before it is visible. Its opening, rather
// than the lifetime of the shell window, owns the frames and pending work.
QtObject {
    id: root
    property var session: null
    signal screensReady()

    function start(ids, screens = []) {
        close()
        session = Capture.previews(root, ids, screens)
    }
    function close() {
        if (session) {
            const previous = session
            session = null
            previous.close()
        }
    }

    readonly property Connections completion: Connections {
        target: root.session
        function onScreensReady() { root.screensReady() }
    }
}
