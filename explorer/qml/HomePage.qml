// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// Explorer's Home view: Quick access folder tiles, Favorite files and
// recently used files.
Flickable {
    id: page
    property var tab
    contentHeight: column.height + 32
    clip: true
    boundsBehavior: Flickable.StopAtBounds
    WheelScroll {}
    readonly property var recent: Places.recent
    readonly property var favorites: Places.favorites
    Component.onCompleted: Places.refreshRecent()

    // A file row (Favorites and Recent): name, date, folder.
    component FileRow: PlaceTile {
        id: row
        width: column.width
        height: 32
        iconSize: 16
        iconX: 8
        BodyText {
            x: 34
            width: parent.width * 0.38
            anchors.verticalCenter: parent.verticalCenter
            text: row.modelData.name
            elide: Text.ElideRight
        }
        Text {
            x: parent.width * 0.42
            width: 150
            anchors.verticalCenter: parent.verticalCenter
            text: Qt.formatDateTime(row.modelData.modified, Dates.numericTime)
            color: Theme.textSecondary
            font.pixelSize: Theme.fontCaption + 1
        }
        Text {
            x: parent.width * 0.42 + 160
            width: parent.width - x - 8
            anchors.verticalCenter: parent.verticalCenter
            text: row.modelData.location
            color: Theme.textSecondary
            font.pixelSize: Theme.fontCaption + 1
            elide: Text.ElideMiddle
        }
        onActivated: Ops.open([row.modelData.path])
        onContextRequested: p => {
            const path = row.modelData.path
            const location = row.modelData.location
            const favorite = Places.allFavorites([path])
            page.tab.menus.open([
                { key: "file.open", get text() { return qsTr("&Open") }, icon: "document-open", action: () => Ops.open([path]) },
                { key: "file.location", get text() { return qsTr("Open file &location") }, icon: "folder-open-symbolic", action: () => page.tab.navigate(location, path) },
                { separator: true },
                favorite
                    ? { key: "file.favorite", get text() { return qsTr("Remove from &Favorites") }, icon: "starred-symbolic", action: () => Places.setFavorites([path], false) }
                    : { key: "file.favorite", get text() { return qsTr("Add to &Favorites") }, icon: "starred-symbolic", action: () => Places.setFavorites([path], true) },
                { key: "file.share", get text() { return qsTr("&Share") }, icon: "document-share", action: () => Ops.share([path]) },
                { key: "file.copyPath", get text() { return qsTr("Copy as &path") }, icon: "edit-copy-path", action: () => Ops.copyAsPath([path]) },
                { key: "file.properties", get text() { return qsTr("P&roperties") }, icon: "document-properties", action: () => Ops.showProperties([path]) }
            ], p.x, p.y)
        }
    }

    Column {
        id: column
        x: 24
        y: 16
        width: page.width - 48
        spacing: 8

        BodyText {
            text: qsTr("Quick access")
            font.weight: Font.DemiBold
            bottomPadding: 4
        }
        Flow {
            width: parent.width
            spacing: 4
            Repeater {
                model: Places.quickAccess
                delegate: PlaceTile {
                    id: tile
                    height: 64
                    Column {
                        x: 60
                        anchors.verticalCenter: parent.verticalCenter
                        width: parent.width - 66
                        BodyText {
                            width: parent.width
                            text: tile.modelData.name
                            elide: Text.ElideRight
                        }
                        CaptionText {
                            width: parent.width
                            text: qsTr("Pinned")
                        }
                    }
                    acceptedButtons: Qt.LeftButton | Qt.MiddleButton | Qt.RightButton
                    onMiddleClicked: page.tab.openInNewTab(tile.modelData.path)
                    onActivated: page.tab.navigate(tile.modelData.path)
                    onContextRequested: p => {
                        const path = tile.modelData.path
                        page.tab.menus.open([
                            { get text() { return qsTr("&Open") }, icon: "document-open", action: () => page.tab.navigate(path) },
                            { get text() { return qsTr("Open in new &tab") }, icon: "tab-new", action: () => page.tab.openInNewTab(path) },
                            { separator: true },
                            { get text() { return qsTr("&Unpin from Quick access") }, icon: "window-unpin", action: () => Places.unpin(path) },
                            { get text() { return qsTr("P&roperties") }, icon: "document-properties", action: () => Ops.showProperties([path]) }
                        ], p.x, p.y)
                    }
                    FileDrop {
                        operations: Ops
                        destination: tile.modelData.path
                    }
                }
            }
        }

        BodyText {
            text: qsTr("Favorites")
            font.weight: Font.DemiBold
            topPadding: 20
            bottomPadding: 4
        }
        BodyText {
            visible: page.favorites.length === 0
            text: qsTr("After you've added some files to Favorites, we'll show them here.")
            color: Theme.textSecondary
        }
        Repeater {
            model: page.favorites
            delegate: FileRow {}
        }

        BodyText {
            text: qsTr("Recent")
            font.weight: Font.DemiBold
            topPadding: 20
            bottomPadding: 4
        }
        BodyText {
            visible: page.recent.length === 0
            text: qsTr("Files you've opened recently will show up here.")
            color: Theme.textSecondary
        }
        Repeater {
            model: page.recent
            delegate: FileRow {}
        }
    }
}
