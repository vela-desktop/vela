// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound
import QtQuick
import Vela.Controls

// System > Power: when to turn off the screen, locking, the power saving mode
// (power-profiles-daemon), the battery and its notifications
// (docs/battery-notifications.md §6).
Page {
    id: page
    readonly property var systemStatus: Status
    readonly property var editor: PowerPanel
    readonly property var policy: page.editor.state
    readonly property bool laptop: page.policy.laptop ?? page.systemStatus.batteryPresent
    readonly property bool editable: !!page.policy.valid
    // A suspend timer this machine can use is on.
    readonly property bool suspends: (page.laptop ? ["suspend-battery", "suspend-ac"] : ["suspend"])
        .some(key => page.policy[key] > 0)
    readonly property var prefs: Prefs
    readonly property var minutes: [1, 2, 3, 5, 10, 15, 20, 25, 30, 45, 60, 120, 180, 240, 300, 0]
    function label(m) {
        if (!m) return qsTr("Never")
        if (m % 60 === 0) return qsTr("%1 h").arg(m / 60)
        return qsTr("%1 min").arg(m.toLocaleString(Qt.locale(), "g", 12))
    }
    function offer(screen, suspend) {
        return (screen ? qsTr("screen off after %1").arg(page.label(screen)) : qsTr("screen always on")) + ", "
            + (suspend ? qsTr("suspend after %1").arg(page.label(suspend)) : qsTr("no automatic suspend"))
    }
    Component.onDestruction: page.editor.clearError()
    component Duration: Choice {
        id: duration
        required property string setting
        required property string action
        property string sourceName: ""
        property bool inUse: false
        readonly property bool known: page.policy[duration.setting] !== undefined
        readonly property real value: page.policy[duration.setting] ?? 0
        readonly property var options: page.minutes.includes(duration.value) ? page.minutes
            : page.minutes.concat([duration.value]).sort((a, b) => (a || Infinity) - (b || Infinity))
        objectName: duration.setting
        Accessible.name: duration.sourceName ? duration.action + " · " + duration.sourceName : duration.action
        Accessible.description: duration.inUse ? qsTr("In use now") : ""
        usable: page.editable
        model: duration.options.map(m => page.label(m))
        currentIndex: duration.known ? duration.options.indexOf(duration.value) : -1
        displayText: duration.known ? duration.currentText : "—"
        onChosen: index => page.editor.setValue(duration.setting, duration.options[index])
    }

    // At the minimum window width the sidebar leaves about 420 logical
    // pixels. Keep one set of controls and move it below the full label.
    component PowerCard: Card {
        id: responsive
        property alias controls: controlsRow.data
        readonly property bool narrow: width < 610
        trailing: Item {
            id: beside
            width: responsive.narrow ? 0 : controlsRow.implicitWidth
            height: responsive.narrow ? 0 : controlsRow.implicitHeight
            Row {
                id: controlsRow
                parent: responsive.narrow ? below : beside
                spacing: 12
            }
        }
        contentItem: Item {
            id: below
            visible: responsive.narrow
            width: parent.width
            height: controlsRow.implicitHeight
        }
    }

    component TimerRow: PowerCard {
        id: timerRow
        required property string setting
        minimumHeight: narrow ? 48 : page.laptop ? 88 : 64
        controls: Row {
            spacing: 12
            Column {
                visible: page.laptop
                spacing: 5
                Text {
                    text: qsTr("On battery")
                    font.bold: page.policy.source === 1
                    color: page.policy.source === 1 ? Theme.accent : Theme.text
                    font.pixelSize: Theme.fontCaption
                }
                Duration {
                    setting: timerRow.setting + "-battery"
                    action: timerRow.title
                    sourceName: qsTr("On battery")
                    inUse: page.policy.source === 1
                }
            }
            Column {
                spacing: 5
                Text {
                    visible: page.laptop
                    text: qsTr("Plugged in")
                    font.bold: page.policy.source === 2
                    color: page.policy.source === 2 ? Theme.accent : Theme.text
                    font.pixelSize: Theme.fontCaption
                }
                Duration {
                    setting: timerRow.setting + (page.laptop ? "-ac" : "")
                    action: timerRow.title
                    sourceName: page.laptop ? qsTr("Plugged in") : ""
                    inUse: page.laptop && page.policy.source === 2
                }
            }
        }
    }
    readonly property var profileNames: ({ "power-saver": qsTr("Energy saver"), "balanced": qsTr("Balanced"), "performance": qsTr("Best performance") })
    readonly property var profiles: ["power-saver", "balanced", "performance"].filter(p => page.systemStatus.powerProfiles.indexOf(p) >= 0)

    Card {
        visible: page.systemStatus.batteryPresent
        icon: page.systemStatus.batteryIconName
        title: qsTr("Battery")
        // Either label is empty when the other says it all (systemstatus.h).
        description: [page.systemStatus.powerSourceLabel
                ? qsTranslate("SystemStatus", page.systemStatus.powerSourceLabel) : "",
            page.systemStatus.batteryPercent >= 0 ? page.systemStatus.batteryPercent + "%" : "",
            page.systemStatus.batteryStateLabel
                ? qsTranslate("SystemStatus", page.systemStatus.batteryStateLabel) : ""]
            .filter(text => text !== "").join(" · ")
        minimumHeight: 80
    }

    CardGroup {
        title: qsTr("Power")
        Card {
            objectName: "powerWarning"
            visible: page.editor.error || page.editor.lost
                || (page.policy.valid !== undefined && (!page.policy.valid || !page.policy.online))
            icon: "dialog-warning"
            title: page.editor.error ? qsTr("Could not save your change") : qsTr("Power settings unavailable")
            description: page.editor.lost || (page.policy.valid && !page.policy.online)
                ? qsTr("Wait for the desktop to reconnect. After an update, sign out and in again.")
                : !page.policy.valid ? qsTr("Check the power settings in vela.conf and vela-shell.conf.")
                : qsTr("The saved value is back. Try again.")
        }
        PowerCard {
            objectName: "laptopDefaults"
            visible: page.laptop && !!page.policy.valid && !!page.policy.offered
                && !page.policy.adopt && !page.policy.decline
            icon: "battery-profile-balanced"
            title: qsTr("Laptop defaults")
            descriptionLines: 5
            description: qsTr("On battery: %1.").arg(page.offer(page.policy.newBatteryScreen, page.policy.newBatterySleep))
                + "\n" + qsTr("Plugged in: %1.").arg(page.offer(page.policy.newAcScreen, page.policy.newAcSleep))
            controls: Row {
                spacing: 8
                Button {
                    objectName: "declineDefaults"
                    enabled: page.editable
                    text: qsTr("No thanks")
                    onClicked: page.editor.setValue("decline", 1)
                }
                Button {
                    objectName: "adoptDefaults"
                    enabled: page.editable
                    text: qsTr("Use laptop defaults")
                    onClicked: page.editor.setValue("adopt", 1)
                }
            }
        }
        TimerRow {
            icon: "video-display"
            title: qsTr("Turn off the screen after")
            setting: "screen-off"
        }
        TimerRow {
            icon: "system-suspend"
            title: qsTr("Suspend after")
            setting: "suspend"
            visible: page.laptop || !!page.policy.desktop
        }
        Card {
            objectName: "suspendUnavailable"
            visible: !!page.policy.online && page.suspends && (!page.policy.guard || !page.policy.eligible
                || !page.policy.canSuspend || !page.policy.inhibition || !!page.policy.updatesUnavailable)
            icon: "dialog-information"
            title: qsTr("Automatic suspend unavailable")
            description: !page.policy.guard ? qsTr("Vela can't make sure the screen locks before sleep.")
                : !page.policy.eligible ? qsTr("Only the session in use at this computer can suspend it.")
                : !page.policy.inhibition ? qsTr("Vela can't tell when an app, such as a video, needs the computer awake.")
                : page.policy.updatesUnavailable ? qsTr("Vela can't tell whether an update is being installed.")
                : qsTr("The system doesn't allow suspending without confirmation.")
        }
        Card {
            icon: "system-lock-screen"
            title: qsTr("Lock the screen when it turns off")
            titleLines: 2
            description: qsTr("You'll need your password to get back in")
            trailing: Switch {
                objectName: "lockOnIdle"
                enabled: page.editable
                checked: page.policy["lock-on-idle"] ?? page.prefs.lockOnIdle
                onToggled: page.editor.setValue("lock-on-idle", checked ? 1 : 0)
            }
        }
        Card {
            visible: page.profiles.length > 1
            icon: "battery-profile-performance"
            title: qsTr("Power mode")
            description: qsTr("Optimize your device based on power use and performance")
            trailing: Choice {
                model: page.profiles.map(p => page.profileNames[p])
                currentIndex: page.profiles.indexOf(page.systemStatus.powerProfile)
                onChosen: index => page.systemStatus.powerProfile = page.profiles[index]
            }
        }
    }

    CardGroup {
        objectName: "battery"
        visible: page.systemStatus.batteryPresent
        title: qsTr("Battery")
        Card {
            icon: "battery-caution"
            title: qsTr("Battery notifications")
            description: qsTr("Tell me when the battery is low, and when it's about to run out")
            trailing: Switch {
                objectName: "batteryNotify"
                checked: page.prefs.batteryNotify
                onToggled: page.prefs.batteryNotify = checked
            }
        }
        Card {
            icon: "battery-low"
            title: qsTr("Low battery level")
            description: qsTr("The charge at which the low battery notification comes")
            trailing: Choice {
                objectName: "batteryLowLevel"
                usable: page.prefs.batteryNotify
                model: page.prefs.batteryLowLevels.map(level => level + "%")
                currentIndex: page.prefs.batteryLowLevels.indexOf(page.prefs.batteryLowLevel)
                onChosen: index => page.prefs.batteryLowLevel = page.prefs.batteryLowLevels[index]
            }
        }
    }
}
