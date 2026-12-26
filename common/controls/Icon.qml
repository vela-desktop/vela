// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

// A theme icon, or an explicit source (file icons, tray pixmaps, etc.).
// Layout and the provider use the logical size. Only the drawn image moves
// to the window's pixel grid, independently of sibling text and icons.
PixelAlignedItem {
    id: slot
    property string name
    property int size: Theme.iconSmall
    property bool onAccent: false
    property color accentInk: Theme.accentText
    property url source: name === "" ? "" : (onAccent ? Theme.symbols(accentInk) : Theme.icons) + encodeURIComponent(name)
    readonly property size sourceSize: Qt.size(width, height)
    property alias asynchronous: picture.asynchronous
    property alias cache: picture.cache
    property alias mipmap: picture.mipmap
    property alias fillMode: picture.fillMode

    width: size
    height: size

    Image {
        id: picture
        x: slot.pixelRect.x
        y: slot.pixelRect.y
        width: slot.pixelRect.width
        height: slot.pixelRect.height
        source: slot.source
        sourceSize: slot.sourceSize
        smooth: slot.smooth
    }
}
