// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// Keyboard: the section's pages (docs/keyboard.md §4).
Page {
    CardGroup {
        PageLink {
            objectName: "layoutsLink"
            destination: "keyboard-layouts"
            description: qsTr("The keyboard layouts you type with, and Win+Space between them")
        }
        PageLink {
            objectName: "typingLink"
            destination: "keyboard-typing"
            description: qsTr("Key repeat, Caps Lock, Compose and the keypad")
        }
        PageLink {
            objectName: "shortcutsLink"
            destination: "keyboard-shortcuts"
            description: qsTr("Your own key combinations to open apps, commands, links and files")
        }
    }
}
