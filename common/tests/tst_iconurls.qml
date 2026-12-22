// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls

// Every icon address carries the icon theme's revision and the mode: an icon
// the theme lacks is Breeze's for that mode (iconprovider.h), and an unchanged
// address would keep the other mode's.
TestCase {
    name: "IconUrls"

    readonly property string prefix: "v" + Theme.iconRevision + "/" + Style.iconMode

    function test_theme_prefixes() {
        verify(Style.iconMode === "l/" || Style.iconMode === "d/")
        compare(Theme.icons, "image://icon/" + prefix)
        compare(Theme.fileIcons, "image://fileicon/" + prefix)
    }

    function test_addresses_made_elsewhere() {
        compare(Theme.versionedIcon("image://icon/mail-unread"), "image://icon/" + prefix + "mail-unread")
        compare(Theme.versionedIcon("image://icon/%2Fopt%2Fa.png"), "image://icon/" + prefix + "%2Fopt%2Fa.png")
        compare(Theme.versionedIcon("image://fileicon/folder"), "image://fileicon/" + prefix + "folder")
        compare(Theme.versionedIcon("image://tray/1/2"), "image://tray/1/2")
        compare(Theme.versionedIcon(""), "")
    }
}
