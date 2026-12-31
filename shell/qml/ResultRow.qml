// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// A row of Start's search results (docs/start-menu.md §4.3, §5.3): the icon
// (32) and the title in full, and a dimmed second line when there is one.
// A click activates it; the right button asks for its menu; an app's row
// can be dragged out as its launcher (onto the desktop or the taskbar),
// like a tile.
LauncherRow {
    id: row

    required property string kind
    required property string resultId
    required property string title
    required property string subtitle

    height: subtitle !== "" ? 56 : 48
    Accessible.name: title
    Accessible.description: subtitle

    contentItem: Item {
        WindowIcon {
            id: icon
            objectName: "resultIcon"
            anchors.verticalCenter: parent.verticalCenter
            forWindow: row.kind === "window"
            identifier: row.resultId
            name: row.iconName
            size: 32
            smooth: true
            mipmap: true
        }
        Column {
            anchors {
                left: icon.right
                leftMargin: 12
                right: parent.right
                verticalCenter: parent.verticalCenter
            }
            spacing: 2

            BodyText {
                objectName: "resultTitle"
                width: parent.width
                text: row.title
                color: row.expressive && row.selected ? Theme.secondaryContainerText : Theme.text
                font.weight: row.font.weight
                elide: Text.ElideRight
            }
            CaptionText {
                objectName: "resultSubtitle"
                width: parent.width
                visible: text !== ""
                text: row.subtitle
                elide: Text.ElideRight
            }
        }
    }
}
