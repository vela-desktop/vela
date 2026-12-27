// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

Page {
    id: page
    readonly property var prefs: Prefs

    CardGroup {
        LinkCard {
            icon: "preferences-system-time"
            title: qsTranslate("SettingsCatalog", "Date & time")
            description: qsTr("Time zone, automatic clock settings, time format")
            onClicked: root.navigate("datetime")
        }
        Card {
            icon: "preferences-desktop-locale"
            title: qsTr("Vela language")
            description: qsTr("The language of Vela's menus, windows and settings")
            // Language names stay in their own language, like on Windows.
            trailing: Choice {
                objectName: "languageChoice"
                model: {
                    const entries = [{ code: "", text: qsTr("Same as the system") }]
                    for (const language of page.prefs.languages)
                        entries.push(language)
                    return entries
                }
                currentIndex: Math.max(0, model.findIndex(entry => entry.code === page.prefs.language))
                onChosen: index => page.prefs.language = model[index].code
            }
        }
    }
}
