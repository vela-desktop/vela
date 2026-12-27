// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

// The title follows the same live catalog as navigation and breadcrumbs.
LinkCard {
    required property string destination
    icon: root.pages[destination].icon
    title: root.pages[destination].title
    onClicked: root.navigate(destination)
}
