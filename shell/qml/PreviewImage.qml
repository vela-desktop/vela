// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

// Show the window or display icon until this revision of the capture arrives.
Image {
    id: preview
    required property string identifier
    required property int revision
    property alias forWindow: fallback.forWindow
    property alias nonWindowName: fallback.nonWindowName
    property alias iconSize: fallback.size
    anchors.fill: parent
    fillMode: Image.PreserveAspectFit
    source: revision > 0 ? "image://thumbnail/" + identifier + "/" + revision : ""
    cache: false
    smooth: true

    WindowIcon {
        id: fallback
        identifier: preview.identifier
        anchors.centerIn: parent
        visible: preview.status !== Image.Ready
        size: 48
    }
}
