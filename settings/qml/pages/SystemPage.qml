// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

Page {
    CardGroup {
        LinkCard {
            icon: "video-display"
            title: qsTr("Display")
            description: qsTr("Monitors, brightness, resolution, scale")
            onClicked: root.navigate("display")
        }
        LinkCard {
            icon: "audio-speakers"
            title: qsTr("Sound")
            description: qsTr("Volume levels, output, input, sound devices")
            onClicked: root.navigate("sound")
        }
        LinkCard {
            icon: "preferences-desktop-notification"
            title: qsTr("Notifications")
            description: qsTr("Alerts from apps and the system, do not disturb, their number by the clock")
            onClicked: root.navigate("notifications")
        }
        LinkCard {
            icon: "preferences-system-power-management"
            title: qsTr("Power")
            description: Status.batteryPresent ? qsTr("Sleep, battery usage, energy saver") : qsTr("Screen and sleep, power mode")
            onClicked: root.navigate("power")
        }
        LinkCard {
            icon: "edit-paste"
            title: qsTr("Clipboard")
            description: qsTr("Clipboard history (Win+V), clear")
            onClicked: root.navigate("clipboard")
        }
        Card {
            id: credentialsCard
            objectName: "temporaryCredentials"
            icon: "dialog-password"
            title: qsTr("Password manager (temporary)")
            // Without a saved choice the session picks the only installed
            // provider family, or (with both) one provisionally.
            readonly property bool automatic: !Prefs.secretBackendConfigured && !Prefs.secretBackendChoiceNeeded
            readonly property bool noneInstalled: !Prefs.isSecretBackendInstalled("kwallet") && !Prefs.isSecretBackendInstalled("gnome")
            description: noneInstalled
                ? qsTr("No supported password manager is installed. Install KWallet, GNOME Keyring or oo7, then sign out and back in.")
                : Prefs.secretBackendChoiceNeeded
                ? qsTr("Both KWallet and GNOME's password manager are installed. Until you choose, Vela uses one provisionally and leaves the other running, so apps may save passwords in different places. No passwords are transferred; the choice applies from the next login.")
                : Prefs.secretBackendConfigured && !Prefs.secretBackendInstalled
                ? qsTr("The selected password manager is not installed. Install it or choose the other provider, then sign out and back in.")
                : Prefs.secretBackendConfigured && Prefs.secretBackend !== Prefs.activeSecretBackend
                ? qsTr("This password manager will be used after signing out and back in. The running session still uses the previous choice.")
                : Prefs.credentialStatus === "conflict"
                ? qsTr("Another password manager owns Secret Service. Your choice is not active; check the Vela session log. No passwords were migrated.")
                : Prefs.credentialStatus === "limited"
                ? qsTr("KWallet's native API is available, but Secret Service is not. Some KDE/Chromium apps may work, but libsecret clients may fail. Enable KWallet's Secret Service support and sign in again.")
                : Prefs.credentialStatus === "missing" || Prefs.credentialStatus === "unverified" || Prefs.credentialStatus === "failed"
                ? qsTr("The selected password manager could not be verified or started. Check the session log. Changing the choice requires a new login.")
                : automatic
                ? qsTr("Vela uses the only password manager installed. No passwords are transferred.")
                : qsTr("Use this existing password store for apps. No passwords are transferred. Changes take effect after signing out and back in.")
            trailing: Choice {
                objectName: "secretBackend"
                model: [qsTr("KWallet (KDE)"), qsTr("GNOME (Keyring/oo7)")]
                currentIndex: Prefs.secretBackendConfigured ? (Prefs.secretBackend === "gnome" ? 1 : 0)
                    : credentialsCard.automatic && !credentialsCard.noneInstalled ? (Prefs.activeSecretBackend === "gnome" ? 1 : 0)
                    : -1
                Accessible.name: qsTr("Select password manager")
                onChosen: index => Prefs.secretBackend = ["kwallet", "gnome"][index]
            }
        }
        LinkCard {
            icon: "system-software-update"
            title: qsTr("Updates")
            description: qsTr("Check for updates, what's new, update channel")
            onClicked: root.navigate("updates")
        }
        LinkCard {
            icon: "help-about"
            title: qsTr("About")
            description: qsTr("Device specifications, rename your PC, operating system specifications")
            onClicked: root.navigate("about")
        }
    }
}
