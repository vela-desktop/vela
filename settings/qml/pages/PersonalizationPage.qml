// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// Personalization: the desktop preview at the top, the themes to apply with
// a click, then the sections.
Page {
    id: page

    function openSection(name) { root.navigate(name) }

    DesktopPreview {}

    CardGroup {
        title: qsTr("Select a theme to apply")
        ThemeGallery {}
    }

    CardGroup {
        LinkCard {
            icon: "preferences-desktop-wallpaper"
            title: qsTr("Background")
            description: qsTr("Desktop background picture, desktop icons")
            onClicked: page.openSection("background")
        }
        LinkCard {
            icon: "system-lock-screen"
            title: qsTranslate("SettingsCatalog", "Lock screen")
            description: qsTr("Background picture and media controls")
            onClicked: page.openSection("lock-screen")
        }
        LinkCard {
            icon: "preferences-desktop-color"
            title: qsTr("Colors")
            description: qsTr("Accent color, light or dark mode for apps")
            onClicked: page.openSection("colors")
        }
        LinkCard {
            icon: "preferences-desktop-theme"
            title: qsTr("Themes")
            description: qsTr("Installed themes, your own, the system font, icons and cursor")
            onClicked: page.openSection("themes")
        }
        LinkCard {
            icon: "start-here|start-here-kde"
            title: qsTr("Start")
            description: qsTr("The Start button's icon, pinned apps, style of the Start menu")
            onClicked: page.openSection("start")
        }
        LinkCard {
            icon: "preferences-system-windows"
            title: qsTr("Taskbar")
            description: qsTr("Taskbar items and behaviors, styles of the taskbar and quick settings")
            onClicked: page.openSection("taskbar")
        }
        LinkCard {
            icon: "application-menu"
            title: qsTr("Context menu")
            description: qsTr("The entries of the right-click menus, those apps add too")
            onClicked: page.openSection("context-menu")
        }
    }
}
