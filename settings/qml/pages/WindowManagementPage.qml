// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

Page {
    id: page
    // Settings' Preferences, named once: qmllint can check page.prefs.
    readonly property var prefs: Prefs
    readonly property bool smart: page.prefs.windowPlacement === "smart"

    CardGroup {
        Card {
            icon: "preferences-system-windows"
            title: qsTr("Window placement")
            description: qsTr("Simple centers most windows, Smart guesses the best placement given the current layout.")
            trailing: Choice {
                objectName: "windowPlacement"
                model: [qsTr("Simple"), qsTr("Smart")]
                currentIndex: page.smart ? 1 : 0
                Accessible.name: qsTr("Window placement")
                onChosen: index => page.prefs.windowPlacement = index === 1 ? "smart" : "simple"
            }
        }
    }

    CardGroup {
        title: qsTr("Smart placement settings")
        Card {
            title: qsTr("Window gap")
            description: qsTr("%1 px between windows and screen edges").arg(page.prefs.windowGap)
            trailing: Slider {
                objectName: "windowGap"
                width: 220
                from: 0
                to: 32
                stepSize: 1
                live: false
                value: page.prefs.windowGap
                Accessible.name: qsTr("Window gap")
                onReleased: value => page.prefs.windowGap = Math.round(value)
            }
        }
        Card {
            title: qsTr("Place windows on workspace transfer")
            description: qsTr("Find a new position on the destination workspace.")
            enabled: page.smart
            opacity: enabled ? 1 : 0.6
            trailing: Switch {
                objectName: "windowPlaceOnWorkspace"
                checked: page.prefs.windowPlaceOnWorkspace
                Accessible.name: qsTr("Place windows on workspace transfer")
                onToggled: page.prefs.windowPlaceOnWorkspace = checked
            }
        }
        Card {
            title: qsTr("Center large windows on an empty workspace")
            description: qsTr("From %1% of the available area").arg(page.prefs.windowCenterThreshold)
            enabled: page.smart
            opacity: enabled ? 1 : 0.6
            trailing: Slider {
                objectName: "windowCenterThreshold"
                width: 220
                from: 0
                to: 100
                stepSize: 1
                live: false
                value: page.prefs.windowCenterThreshold
                Accessible.name: qsTr("Empty workspace centering threshold")
                onReleased: value => page.prefs.windowCenterThreshold = Math.round(value)
            }
        }
        Card {
            title: qsTr("Apply gaps to snapped windows")
            enabled: page.smart
            opacity: enabled ? 1 : 0.6
            trailing: Switch {
                objectName: "windowGapsTiled"
                checked: page.prefs.windowGapsTiled
                Accessible.name: qsTr("Apply gaps to snapped windows")
                onToggled: page.prefs.windowGapsTiled = checked
            }
        }
        Card {
            title: qsTr("Apply gaps to maximized windows")
            enabled: page.smart
            opacity: enabled ? 1 : 0.6
            trailing: Switch {
                objectName: "windowGapsMaximized"
                checked: page.prefs.windowGapsMaximized
                Accessible.name: qsTr("Apply gaps to maximized windows")
                onToggled: page.prefs.windowGapsMaximized = checked
            }
        }
    }

    CardGroup {
        title: qsTr("Keyboard shortcuts")
        Card {
            icon: "preferences-desktop-keyboard-shortcuts"
            title: qsTr("Enable placement shortcuts")
            description: qsTr("Existing custom shortcuts take precedence.")
            trailing: Switch {
                objectName: "windowPlacementShortcuts"
                checked: page.prefs.windowPlacementShortcuts
                Accessible.name: qsTr("Enable placement shortcuts")
                onToggled: page.prefs.windowPlacementShortcuts = checked
            }
        }
        Card {
            title: qsTr("Smart placement")
            description: qsTr("Win+S")
            opacity: page.prefs.windowPlacementShortcuts ? 1 : 0.6
        }
        Card {
            title: qsTr("Center window")
            description: qsTr("Win+C")
            opacity: page.prefs.windowPlacementShortcuts ? 1 : 0.6
        }
    }
}
