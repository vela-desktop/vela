// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

// System > Notifications: Do not disturb, by hand and while the screen is
// shared, and the number of notifications next to the taskbar's clock.
Page {
    CardGroup {
        Card {
            icon: "preferences-desktop-notification"
            title: qsTranslate("SettingsCatalog", "Notifications")
            description: qsTr("Alerts from apps and the system, in the bottom-right corner and in the notification center (Win+N)")
        }
        SwitchCard {
            icon: "notifications-disabled"
            title: qsTranslate("SettingsCatalog", "Do not disturb")
            description: qsTr("Notifications go straight to the notification center, without popping up")
            checked: Prefs.doNotDisturb
            onToggled: Prefs.doNotDisturb = checked
        }
        SwitchCard {
            icon: "notifications-disabled"
            title: qsTr("Turn on do not disturb automatically while my screen is shared")
            description: qsTr("While an app shares or records the screen, notifications wait in the notification center")
            switchName: "silenceWhileSharing"
            checked: Prefs.silenceWhileSharing
            onToggled: Prefs.silenceWhileSharing = checked
        }
        SwitchCard {
            icon: "preferences-desktop-notification"
            title: qsTranslate("SettingsCatalog", "Show the number of notifications")
            description: qsTr("Next to the taskbar's clock. With Do not disturb on, its bell shows anyway")
            switchName: "notificationCount"
            checked: Prefs.notificationCount
            onToggled: Prefs.notificationCount = checked
        }
    }
}
