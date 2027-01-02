// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound

import QtQuick
import Vela.Controls

// Details rows and grid cells own the same file, selection and drag
// interaction. Each view places the icon and name and locates the rename field.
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
    required property string modifiedText
    required property string type
    required property string sizeText
    required property string location
    property bool pooled: false
    readonly property bool gridCell: folder.itemWidth > 0
    property alias animated: fill.animated
    property alias icon: picture
    readonly property bool editing: !folder.chooser && folder.tab.renamingPath === file.path
    onEditingChanged: {
        if (editing) folder.renameTarget = file
        else if (folder.renameTarget === file) folder.renameTarget = null
    }
    height: folder.itemHeight
    Accessible.role: Accessible.ListItem
    Accessible.name: file.name
    Accessible.ignored: pooled
    Accessible.description: [type, sizeText, modifiedText, folder.model.search ? location : ""].filter(Boolean).join(", ")
    Accessible.selectable: true
    Accessible.selected: selected
    Accessible.focusable: true
    Accessible.focused: !pooled && !!folder.tab.viewFocused && folder.model.currentIndex === index
    Accessible.onPressAction: {
        if (!pooled && enabled && visible && index >= 0 && folder.model.pathAt(index) === path
                && !folder.hostWindow?.inputBlocked) folder.tab.activate(index)
    }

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

    FileItemArea {
        id: area
        anchors.fill: parent
        anchors.margins: file.gridCell ? 2 : 0
        tab: file.folder.tab
        entry: file
        scroll: file.folder.scroll
        chooser: file.folder.chooser
        dragIconSize: file.gridCell ? 48 : 32
    }
    FileDrop {
        id: drop
        operations: file.folder.operations
        enabled: !file.folder.chooser && !!operations && file.isDir
        destination: file.path
        excludeUrl: file.url
    }
}
