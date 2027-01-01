// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtQuick.Dialogs
import QtCore
import Vela.Controls

Page {
    id: page
    readonly property var prefs: Prefs
    readonly property bool invalidPhoto: prefs.lockWallpaperInvalid
    readonly property bool pendingPhoto: prefs.lockWallpaperPending

    Item {
        width: parent.width
        height: frame.height + 14
        Rectangle {
            id: frame
            width: Math.min(332, parent.width)
            height: (width - 12) * 9 / 16 + 12
            color: "#101010"
            border.color: Qt.rgba(1, 1, 1, 0.12)
            radius: 8
            RoundClip {
                anchors { fill: parent; margins: 6 }
                radius: 2
                Image {
                    id: preview
                    objectName: "lockPreview"
                    anchors.fill: parent
                    property int revision: 0
                    function refresh() { ++revision }
                    readonly property string clockFormat: page.prefs.timeFormat + Dates.fullDayMonth
                    onClockFormatChanged: ++revision
                    // The lock follows the shell mode even when Settings stays in the app mode.
                    // QML can run before the provider's C++ slots on the same
                    // signal. Start the loader only after the snapshot is ready.
                    Binding on source {
                        delayed: true
                        value: "image://lockpreview/" + (Style.shellLight ? "light/" : "dark/") + preview.revision
                    }
                    cache: false
                    asynchronous: true
                    Accessible.role: Accessible.Graphic
                    Accessible.name: qsTr("Lock screen preview")
                    Connections {
                        target: page.prefs
                        // The provider copies the new path from the same signal.
                        // Wait for all listeners before starting the loader thread.
                        function onLockScreenChanged() { Qt.callLater(preview.refresh) }
                        function onWallpaperChanged() {
                            if (!page.prefs.lockWallpaper) ++preview.revision
                        }
                    }
                    Connections {
                        target: Style
                        function onChanged() { ++preview.revision }
                        function onPreviewThemeChanged() { ++preview.revision }
                        function onSystemFontChanged() { ++preview.revision }
                    }
                }
            }
        }
    }

    CardGroup {
        Card {
            icon: "preferences-desktop-wallpaper"
            title: qsTranslate("SettingsCatalog", "Background")
            description: page.prefs.lockWallpaper || qsTr("Same as the desktop")
            trailing: Button {
                text: qsTranslate("BackgroundPage", "Browse photos")
                onClicked: photo.open()
            }
            contentItem: Column {
                x: 36
                width: parent.width - x
                spacing: 8
                visible: page.invalidPhoto || page.pendingPhoto || page.prefs.lockWallpaper !== ""
                Text {
                    width: parent.width
                    visible: page.invalidPhoto
                    text: qsTr("Couldn't open this picture. Choose another file.")
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fontCaption
                    wrapMode: Text.Wrap
                }
                Button {
                    objectName: "useDesktopBackground"
                    visible: page.pendingPhoto || page.prefs.lockWallpaper !== ""
                    text: qsTr("Use desktop background")
                    onClicked: page.prefs.setLockWallpaper("")
                }
            }
        }
        Card {
            icon: "media-playback-start"
            title: qsTr("Media controls")
            description: qsTr("Anyone can play, pause or skip tracks without unlocking. Track details stay hidden.")
            trailing: Switch {
                objectName: "lockMediaControls"
                checked: page.prefs.lockMediaControls
                onToggled: page.prefs.lockMediaControls = checked
            }
        }
    }

    FileDialog {
        id: photo
        objectName: "lockPhotoDialog"
        title: qsTranslate("BackgroundPage", "Choose a photo")
        currentFolder: StandardPaths.writableLocation(StandardPaths.PicturesLocation)
        nameFilters: [qsTranslate("BackgroundPage", "Images (*.jpg *.jpeg *.png *.webp *.bmp *.gif *.svg *.avif *.jxl)")]
        onAccepted: page.prefs.setLockWallpaper(selectedFile)
    }
}
