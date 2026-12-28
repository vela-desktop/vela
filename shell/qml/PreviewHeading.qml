// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

Row {
    id: heading
    property alias icon: image.name
    property alias title: caption.text
    property bool centered: false
    spacing: 8

    Icon {
        id: image
        anchors.verticalCenter: heading.centered ? heading.verticalCenter : undefined
    }
    CaptionText {
        id: caption
        width: heading.width - 24
        anchors.verticalCenter: heading.centered ? heading.verticalCenter : undefined
        color: Theme.text
        elide: Text.ElideRight
    }
}
