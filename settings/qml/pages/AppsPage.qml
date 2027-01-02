// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

Page {
    CardGroup {
        PageLink {
            destination: "installed-apps"
            description: qsTr("Uninstall and search apps")
        }
        PageLink {
            destination: "default-apps"
            description: qsTr("The apps that open web pages, mail, music, photos and other files")
        }
    }
}
