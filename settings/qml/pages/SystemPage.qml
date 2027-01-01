// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls
import Vela.Updates

Page {
    CardGroup {
        id: systemCards
        readonly property var preferences: Prefs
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
            title: root.pages.power.title
            description: Status.batteryPresent ? qsTr("Screen, sleep and battery notifications") : qsTr("Screen and sleep, power mode")
            onClicked: root.navigate("power")
        }
        LinkCard {
            icon: "edit-paste"
            title: qsTr("Clipboard")
            description: qsTr("Clipboard history (Win+V), clear")
            onClicked: root.navigate("clipboard")
        }
        Card {
            id: secretsCard
            objectName: "velaSecrets"
            visible: systemCards.preferences.secretsPrototype
            icon: visible ? "dialog-password" : ""
            title: qsTr("Vela Secrets (prototype)")
            property bool launchFailed: false
            readonly property string status: visible ? systemCards.preferences.credentialStatus : ""
            description: launchFailed
                ? qsTr("Could not open Vela Secrets. Check that the prototype is installed.")
                : status === "conflict"
                ? qsTr("Another password manager or session is active. Vela Secrets needs its own oo7 service.")
                : status !== "ok"
                ? qsTr("Vela could not verify oo7 at sign-in. Check the session log.")
                : qsTr("Manage passwords stored by apps with oo7.")
            trailing: Button {
                objectName: "openSecrets"
                text: qsTr("Open")
                Accessible.name: qsTr("Open Vela Secrets")
                onClicked: secretsCard.launchFailed = !systemCards.preferences.openSecrets()
            }
        }
        Card {
            id: credentialsCard
            objectName: "temporaryCredentials"
            visible: !systemCards.preferences.secretsPrototype
            icon: "dialog-password"
            title: qsTr("Password manager (temporary)")
            readonly property var preferences: systemCards.preferences
            readonly property bool configured: preferences.secretBackendConfigured
            readonly property var installed: preferences.installedSecretBackends
            readonly property bool missingChoice: configured && !installed.includes(selected)
            readonly property string selected: preferences.secretBackend
            readonly property string active: preferences.activeSecretBackend
            readonly property string status: visible ? preferences.credentialStatus : ""
            function managerName(backend) {
                return backend === "gnome" ? qsTr("GNOME (Keyring/oo7)") : qsTr("KWallet (KDE)")
            }
            description: installed.length === 0 && configured
                ? qsTr("No supported password manager is installed. Reinstall %1 to keep your saved choice, then sign out and back in.").arg(managerName(selected))
                : installed.length === 0
                ? qsTr("No supported password manager is installed. Install KWallet, GNOME Keyring or oo7, then sign out and back in.")
                : preferences.secretBackendChoiceNeeded
                ? qsTr("Both KWallet and GNOME's password manager are installed. Until you choose, Vela uses one provisionally and leaves the other running, so apps may save passwords in different places. No passwords are transferred; the choice applies from the next login.")
                : missingChoice
                ? qsTr("The selected password manager is not installed. Install it or choose the other provider, then sign out and back in.")
                : (configured ? selected : installed[0]) !== active
                ? qsTr("This password manager will be used after signing out and back in. The running session still uses the previous choice.")
                : status === "conflict"
                ? qsTr("Another password manager owns Secret Service. Your choice is not active; check the Vela session log. No passwords were migrated.")
                : status === "limited"
                ? qsTr("KWallet's native API is available, but Secret Service is not. Some KDE/Chromium apps may work, but libsecret clients may fail. Enable KWallet's Secret Service support and sign in again.")
                : status === "missing" || status === "unverified" || status === "failed"
                ? qsTr("The selected password manager could not be verified or started. Check the session log. Changing the choice requires a new login.")
                : installed.length === 1
                ? qsTr("Vela uses the only password manager installed. No passwords are transferred.")
                : qsTr("Use this existing password store for apps. No passwords are transferred. Changes take effect after signing out and back in.")
            // With a single provider, ask only to replace a missing saved
            // choice. Switching stores always requires an explicit selection.
            trailing: [
                Text {
                    objectName: "onlySecretBackend"
                    visible: backendChoice.count === 1 && !credentialsCard.missingChoice
                    text: backendChoice.currentText
                    color: Theme.text
                    font.pixelSize: Theme.fontBody
                },
                Choice {
                    id: backendChoice
                    objectName: "secretBackend"
                    visible: count > 1 || (count === 1 && credentialsCard.missingChoice)
                    model: credentialsCard.installed.map(backend => credentialsCard.managerName(backend))
                    currentIndex: credentialsCard.configured ? credentialsCard.installed.indexOf(credentialsCard.selected)
                        : credentialsCard.installed.length === 1 ? 0 : -1
                    displayText: currentIndex < 0 ? qsTr("Select password manager") : currentText
                    Accessible.name: qsTr("Select password manager")
                    onChosen: index => credentialsCard.preferences.secretBackend = credentialsCard.installed[index]
                }
            ]
        }
        LinkCard {
            icon: "system-software-update"
            title: qsTr("Updates")
            description: Updates.managedBySystem ? qsTr("Managed by your system")
                : qsTr("Check for updates, what's new, update channel")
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
