// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// The controls respond immediately to a valid choice. After a load
// failure, explain the look still on screen with its actual layer names.
QtObject {
    readonly property var request: {
        Prefs.themesRevision
        Prefs.surfaceStyles
        Prefs.shellTheme
        return Prefs.resolveTheme(Prefs.visualTheme)
    }
    readonly property bool kept: request.complete === false
    readonly property string name: kept ? Style.appliedTheme : Prefs.visualTheme
    readonly property var styles: kept ? Style.appliedStyles : Prefs.surfaceStyles
    readonly property var tokens: kept ? Style.theme : request.tokens
    readonly property string title: { Prefs.themesRevision; return Prefs.displayName("", name) || name }
    readonly property bool byStyle: {
        Style.generation
        return kept ? Style.styledLayout(Prefs.shellTheme === "light") : request.layoutFromStyle === true
    }
}
