// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound

import QtQuick
import Vela.Controls

// Details rows and grid cells own the same file, selection and drag
// interaction. Each view places the icon, name and inline editor.
Item {
    id: file
    required property FolderView folder
    required property int index
    required property string name
    required property string path
    required property string url
    required property bool isDir
    required property bool selected
    required property bool isCut
    required property bool isLink
    required property string iconName
    required property bool hasThumbnail
    required property var modified
    readonly property bool gridCell: folder.itemWidth > 0
    property alias animated: fill.animated
    property alias icon: picture
    property alias editor: rename
    property bool centered: false
    height: folder.itemHeight
    Accessible.role: Accessible.ListItem
    Accessible.name: file.name

    Fill {
        id: fill
        objectName: file.gridCell ? "cellFill" : "rowFill"
        anchors.fill: parent
        anchors.margins: file.gridCell ? 2 : 1
        anchors.leftMargin: file.gridCell ? 2 : 4
        anchors.rightMargin: file.gridCell ? 2 : 0
        radius: Theme.radius
        color: drop.containsDrag ? Theme.selectionHover
            : file.selected ? (area.containsMouse ? Theme.selectionHover : Theme.selection)
            : area.containsMouse ? Theme.hoverLayer : Theme.restLayer
        border.width: file.folder.model.currentIndex === file.index && file.folder.tab.viewFocused ? 1 : 0
        border.color: Theme.focusRing
    }

    FileIcon {
        id: picture
        path: file.path
        iconName: file.iconName
        thumbnail: file.hasThumbnail
        modified: file.modified
        cut: file.isCut
        link: file.isLink
    }
    Loader {
        id: rename
        active: file.folder.tab.renamingPath === file.path
        sourceComponent: RenameField {
            path: file.path
            name: file.name
            initialText: file.folder.tab.retryRenamePath === file.path ? file.folder.tab.retryRenameText : ""
            isDir: file.isDir
            centered: file.centered
            onDone: newName => file.folder.tab.finishRename(file.path, newName)
            onCancelled: file.folder.tab.cancelRename()
        }
    }

    FileItemArea {
        id: area
        anchors.fill: parent
        anchors.margins: file.gridCell ? 2 : 0
        tab: file.folder.tab
        entry: file
        scroll: file.folder.scroll
        dragIconSize: file.gridCell ? 48 : 32
    }
    FileDrop {
        id: drop
        enabled: file.isDir
        destination: file.path
        excludeUrl: file.url
    }
}
