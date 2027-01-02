// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// Personalization: the desktop preview at the top, the themes to apply with
// a click, then the sections.
Page {
    DesktopPreview {}

    CardGroup {
        title: qsTr("Select a theme to apply")
        ThemeGallery {}
    }

    CardGroup {
        PageLink {
            destination: "background"
            description: qsTr("Desktop background picture, desktop icons")
        }
        PageLink {
            destination: "lock-screen"
            description: qsTr("Background picture and media controls")
        }
        PageLink {
            destination: "colors"
            description: qsTr("Accent color, light or dark mode for apps")
        }
        PageLink {
            destination: "themes"
            description: qsTr("Installed themes, your own, the system font, icons and cursor")
        }
        PageLink {
            destination: "start"
            description: qsTr("The Start button's icon, pinned apps, style of the Start menu")
        }
        PageLink {
            destination: "taskbar"
            description: qsTr("Taskbar items and behaviors, styles of the taskbar and quick settings")
        }
        PageLink {
            destination: "context-menu"
            description: qsTr("The entries of the right-click menus, those apps add too")
        }
    }
}
