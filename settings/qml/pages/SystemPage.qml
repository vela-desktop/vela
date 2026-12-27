// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls
import Vela.Updates

Page {
    CardGroup {
        PageLink {
            destination: "display"
            description: qsTr("Monitors, brightness, resolution, scale")
        }
        PageLink {
            destination: "sound"
            description: qsTr("Volume levels, output, input, sound devices")
        }
        PageLink {
            destination: "notifications"
            description: qsTr("Alerts from apps and the system, do not disturb, their number by the clock")
        }
        PageLink {
            destination: "power"
            description: Status.batteryPresent ? qsTr("Screen, sleep and battery notifications") : qsTr("Screen and sleep, power mode")
        }
        PageLink {
            destination: "clipboard"
            description: qsTr("Clipboard history (Win+V), clear")
        }
        Card {
            id: credentialsCard
            objectName: "temporaryCredentials"
            icon: "dialog-password"
            title: qsTr("Password manager (temporary)")
            // Without a saved choice the session picks the only installed
            // provider family, or (with both) one provisionally. Each value
            // is read from Prefs once.
            readonly property bool configured: Prefs.secretBackendConfigured
            readonly property bool choiceNeeded: Prefs.secretBackendChoiceNeeded
            readonly property bool noneInstalled: !Prefs.anySecretBackendInstalled
            readonly property bool automatic: !configured && !choiceNeeded
            readonly property string selected: Prefs.secretBackend
            readonly property string active: Prefs.activeSecretBackend
            readonly property string status: Prefs.credentialStatus
            description: noneInstalled
                ? qsTr("No supported password manager is installed. Install KWallet, GNOME Keyring or oo7, then sign out and back in.")
                : choiceNeeded
                ? qsTr("Both KWallet and GNOME's password manager are installed. Until you choose, Vela uses one provisionally and leaves the other running, so apps may save passwords in different places. No passwords are transferred; the choice applies from the next login.")
                : configured && !Prefs.secretBackendInstalled
                ? qsTr("The selected password manager is not installed. Install it or choose the other provider, then sign out and back in.")
                : configured && selected !== active
                ? qsTr("This password manager will be used after signing out and back in. The running session still uses the previous choice.")
                : status === "conflict"
                ? qsTr("Another password manager owns Secret Service. Your choice is not active; check the Vela session log. No passwords were migrated.")
                : status === "limited"
                ? qsTr("KWallet's native API is available, but Secret Service is not. Some KDE/Chromium apps may work, but libsecret clients may fail. Enable KWallet's Secret Service support and sign in again.")
                : status === "missing" || status === "unverified" || status === "failed"
                ? qsTr("The selected password manager could not be verified or started. Check the session log. Changing the choice requires a new login.")
                : automatic
                ? qsTr("Vela uses the only password manager installed. No passwords are transferred.")
                : qsTr("Use this existing password store for apps. No passwords are transferred. Changes take effect after signing out and back in.")
            trailing: Choice {
                objectName: "secretBackend"
                model: [qsTr("KWallet (KDE)"), qsTr("GNOME (Keyring/oo7)")]
                currentIndex: credentialsCard.configured ? (credentialsCard.selected === "gnome" ? 1 : 0)
                    : credentialsCard.automatic && !credentialsCard.noneInstalled ? (credentialsCard.active === "gnome" ? 1 : 0)
                    : -1
                Accessible.name: qsTr("Select password manager")
                onChosen: index => Prefs.secretBackend = ["kwallet", "gnome"][index]
            }
        }
        PageLink {
            destination: "updates"
            description: Updates.managedBySystem ? qsTr("Managed by your system")
                : qsTr("Check for updates, what's new, update channel")
        }
        PageLink {
            destination: "about"
            description: qsTr("Device specifications, rename your PC, operating system specifications")
        }
    }
}
