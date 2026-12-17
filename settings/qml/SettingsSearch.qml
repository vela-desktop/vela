// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQml

QtObject {
    required property var catalog
    required property string query

    // Keep translation in a binding so engine.retranslate() refreshes the
    // index even when the application replaces its translator in place.
    readonly property string term: query.trim().toLowerCase()
    readonly property bool searching: term !== ""
    readonly property var entries: searching ? catalog.entries.map(e => ({
        page: e.page,
        reveal: e.reveal !== "" ? e.reveal : undefined,
        text: qsTranslate("SettingsCatalog", e.text),
        keys: qsTranslate("SettingsCatalog", e.keys)
    })) : []
    readonly property var results: searching
        ? entries.filter(e => e.text.toLowerCase().includes(term) || e.keys.includes(term)).slice(0, 8)
        : []
}
