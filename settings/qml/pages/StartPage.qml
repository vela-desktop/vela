// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// Personalization > Start (docs/start-menu.md §10): the Start button's icon
// and what the Start menu shows, the shortcuts beside its Power button, the
// apps hidden from it, the usage history its search learns from, then its
// style (startmenu-style= in vela.conf, over the theme), whose gallery shows
// at once.
Page {
    CardGroup {
        title: qsTr("Start")
        StartIconCard {}
        Card {
            icon: "pin"
            title: qsTr("Show pinned apps")
            description: qsTr("Above all apps. Turned off, Start opens on all apps and keeps your pins")
            trailing: Switch {
                objectName: "startPinned"
                checked: Prefs.startPinned
                onToggled: Prefs.startPinned = checked
            }
        }
    }

    // The ids of shell/src/startshortcuts.h, in their order.
    CardGroup {
        title: qsTr("Shortcuts beside Power")
        Repeater {
            model: [
                { id: "settings", icon: "preferences-system", title: qsTr("Settings") },
                { id: "files", icon: "system-file-manager", title: qsTr("Files") },
                { id: "documents", icon: "folder-documents", title: qsTr("Documents") },
                { id: "downloads", icon: "folder-download", title: qsTr("Downloads") },
                { id: "pictures", icon: "folder-pictures", title: qsTr("Pictures") },
                { id: "music", icon: "folder-music", title: qsTr("Music") },
                { id: "videos", icon: "folder-videos", title: qsTr("Videos") },
                { id: "home", icon: "user-home", title: qsTr("Home folder") },
                { id: "trash", icon: "user-trash", title: qsTr("Recycle Bin") }
            ]
            delegate: Card {
                id: shortcutCard
                required property var modelData
                icon: modelData.icon
                title: modelData.title
                trailing: Switch {
                    objectName: "startShortcut:" + shortcutCard.modelData.id
                    checked: Prefs.startShortcuts.indexOf(shortcutCard.modelData.id) >= 0
                    onToggled: Prefs.setStartShortcut(shortcutCard.modelData.id, checked)
                }
            }
        }
    }

    // "Hide from Start" in an app's menu puts it here.
    CardGroup {
        title: qsTr("Hidden apps")
        Card {
            visible: Prefs.startHidden.length === 0
            icon: "view-hidden"
            title: qsTr("No apps are hidden")
            description: qsTr("“Hide from Start” in an app's menu takes it out of Start, search included")
        }
        Repeater {
            model: Prefs.startHidden
            delegate: Card {
                id: hiddenApp
                required property string modelData
                // entry() isn't observable: again when the catalogue changes.
                readonly property var app: Apps.catalogRevision >= 0 ? Apps.entry(modelData) : ({})
                objectName: "hiddenApp:" + modelData
                icon: app.iconName || "application-x-executable"
                title: app.name || modelData
                description: app.name ? "" : qsTr("Not installed")
                trailing: Button {
                    text: qsTr("Show")
                    onClicked: Prefs.showInStart(hiddenApp.modelData)
                }
            }
        }
    }

    CardGroup {
        title: qsTr("Search")
        Card {
            icon: "view-history"
            title: qsTr("Remember which apps I use")
            description: qsTr("Among equal matches, the apps you open most come first. Kept on this computer only")
            trailing: Switch {
                objectName: "rememberAppUsage"
                checked: Prefs.rememberAppUsage
                onToggled: Prefs.rememberAppUsage = checked
            }
        }
        Card {
            icon: "edit-clear-history"
            title: qsTr("Clear the history")
            description: qsTr("Start forgets the apps you have opened until now")
            trailing: Button {
                objectName: "clearAppUsage"
                text: qsTr("Clear")
                enabled: Prefs.rememberAppUsage
                onClicked: Prefs.clearAppUsage()
            }
        }
    }

    CardGroup {
        title: qsTr("Style")
        StyleGallery {
            surface: "startmenu"
        }
    }
}
