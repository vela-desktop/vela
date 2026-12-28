// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// The installed themes (theme= in vela.conf, themes/), the user's among them,
// as cards with their picture: a click makes one the theme in use at once,
// and Undo, for a few seconds, goes back to the one before (UndoBar). The
// picture is the desktop in that theme (themes/screenshots/themes/, made by
// scripts/theme-pictures.py); a theme without one, your own, shows the
// desktop in miniature in its colors and taskbar instead.
Grid {
    id: gallery
    readonly property var choices: { Prefs.themesRevision; return Prefs.styleGallery("") }
    // Tab's stop: the theme in use, the first when it isn't installed.
    readonly property int tabIndex: {
        let first = -1
        for (let i = 0; i < tiles.count; ++i) {
            const tile = tiles.itemAt(i) as PictureTile
            if (tile && tile.enabled) {
                if (tile.selected)
                    return i
                if (first < 0)
                    first = i
            }
        }
        return first
    }
    readonly property real tileWidth: (width - spacing * (columns - 1)) / columns

    width: parent ? parent.width : 0
    columns: Math.max(1, Math.min(3, Math.floor((width + spacing) / (200 + spacing))))
    spacing: 8

    // The arrows move between themes (PictureTile), Space applies one.
    function moveFocus(from, step) {
        for (let to = from + step; to >= 0 && to < choices.length; to += step) {
            if (tiles.itemAt(to).enabled) {
                tiles.itemAt(to).forceActiveFocus(Qt.TabFocusReason)
                break
            }
        }
    }

    function use(entry) {
        const previous = Prefs.visualTheme
        if (entry.name === previous) {
            return
        }
        const chosen = entry.name
        Prefs.visualTheme = chosen
        if (Prefs.visualTheme === chosen) {
            const valid = Prefs.resolveTheme(chosen).complete !== false
            root.offerUndo(valid ? qsTr("%1 is in use").arg(entry.text) : qsTr("Check the selected styles to use %1").arg(entry.text),
                () => { if (Prefs.visualTheme === chosen) Prefs.visualTheme = previous })
        }
    }

    Repeater {
        id: tiles
        model: gallery.choices
        PictureTile {
            id: tile
            required property var modelData
            required property int index
            tabStop: index === gallery.tabIndex
            onArrow: (dx, dy) => gallery.moveFocus(index, dx + dy * gallery.columns)
            width: gallery.tileWidth
            // 16:9, the pictures' shape (and the miniature's, unframed).
            pictureHeight: Math.round((width - 12) * 9 / 16)
            // As the shell would take it, the chosen styles over it: a file
            // the reader turns down (too large, another version) can't be
            // applied, and says why instead.
            readonly property var resolved: { Prefs.themesRevision; Prefs.surfaceStyles; return Prefs.resolveTheme(modelData.name) }
            readonly property bool hasPicture: modelData.images.length > 0 && picture.status !== Image.Error
            enabled: resolved.installed && resolved.usable !== false
            text: modelData.text
            subtitle: !resolved.installed ? qsTr("Vela can't use this file: too large, or for another version")
                : resolved.usable === false ? qsTr("Check this theme and its parent files")
                : modelData.author !== "" ? qsTr("Original author: %1").arg(modelData.author) : ""
            selected: modelData.name === Prefs.visualTheme
            onClicked: gallery.use(modelData)

            // Its picture; the miniature without one, or when it can't be read.
            Image {
                id: picture
                objectName: "picture"
                visible: tile.hasPicture
                anchors.fill: parent
                source: tile.modelData.images.length > 0 ? tile.modelData.images[0] : ""
                sourceSize.width: width * 2
                fillMode: Image.PreserveAspectCrop
                asynchronous: true
                smooth: true
            }
            DesktopPreview {
                visible: !tile.hasPicture
                framed: false
                themeTokens: tile.resolved.tokens
                transformOrigin: Item.TopLeft
                scale: tile.pictureHeight / height
            }
        }
    }
}
