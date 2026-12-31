// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

Page {
    id: page
    readonly property var prefs: Prefs

    CardGroup {
        LinkCard {
            icon: "view-list-details"
            title: qsTr("Installed apps")
            description: qsTr("Uninstall and search apps")
            onClicked: root.navigate("installed-apps")
        }
        LinkCard {
            icon: "preferences-desktop-default-applications"
            title: qsTr("Default apps")
            description: qsTr("The apps that open web pages, mail, music, photos and other files")
            onClicked: root.navigate("default-apps")
        }
    }

    CardGroup {
        Card {
            icon: "application-menu"
            title: qsTr("App menus in the title bar")
            description: page.prefs.titleBarMenus
                ? qsTr("File, Edit and the other menus sit beside the window's title, in apps that allow it. Apps already open need to be reopened.")
                : qsTr("Apps keep their menus in the window from your next sign-in")
            trailing: Switch {
                checked: page.prefs.titleBarMenus
                onToggled: page.prefs.titleBarMenus = checked
            }
        }
    }
}
