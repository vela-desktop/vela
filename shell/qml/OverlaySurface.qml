// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

Rectangle {
    property bool osd: false
    property bool expressive: osd && Theme.expressive

    anchors.fill: parent
    radius: !expressive ? Theme.radiusOverlay : osd ? height / 2 : Theme.shapeExtraLarge
    color: osd ? Theme.panel(Window.window, Theme.surface) : Theme.dialog
    border.width: expressive ? 0 : 1
    border.color: Theme.stroke
}
