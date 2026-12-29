// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// Keep the window's identity separate from the application icon. Delegates
// can outlive a capture, an icon update or a taskbar group changing focus.
Icon {
    id: icon
    required property string identifier
    property var candidates: [identifier]
    property bool forWindow: true
    property string nonWindowName
    readonly property var windowIcons: WindowIcons
    property int revision: 0
    property int appRevision: 0

    // Only the delegates showing the changed window need a new URL.
    readonly property string appId: forWindow && identifier !== "" ? lookupId(identifier, appRevision) : ""
    name: forWindow ? lookupName(appId, Apps.catalogRevision) : nonWindowName
    function lookupId(id, _revision) { return Capture.appId(id) }
    function lookupName(id, _revision) { return Apps.iconForAppId(id) }
    function iconKey(_revision) { return windowIcons.key(candidates, appId, name) }

    Connections {
        target: icon.forWindow ? Capture : null
        function onWindowAppIdChanged(identifier) {
            if (identifier === icon.identifier) icon.appRevision++
        }
    }
    Connections {
        target: icon.forWindow ? icon.windowIcons : null
        function onChanged(identifier) {
            if (icon.candidates.includes(identifier)) icon.revision++
        }
    }
    source: {
        if (!forWindow) return name === "" ? "" : Theme.icons + encodeURIComponent(name)
        return "image://windowicon/v" + Theme.iconRevision + "/" + Style.iconMode
            + iconKey(revision)
    }
}
