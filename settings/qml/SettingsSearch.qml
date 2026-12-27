// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQml

QtObject {
    required property var catalog
    required property string query
    // The pages as the window names them ("Power & battery" on a laptop).
    property var pages: ({})
    function name(entry) {
        const page = (catalog.pages || {})[entry.page]
        return page && pages[entry.page] && entry.text === page.title ? pages[entry.page].title
            : qsTranslate("SettingsCatalog", entry.text)
    }

    // Keep translation in a binding so engine.retranslate() refreshes the
    // index even when the application replaces its translator in place.
    readonly property string term: query.trim().toLowerCase()
    readonly property bool searching: term !== ""
    readonly property var entries: searching ? catalog.entries.map(e => ({
        page: e.page,
        reveal: e.reveal !== "" ? e.reveal : undefined,
        text: name(e),
        keys: qsTranslate("SettingsCatalog", e.keys)
    })) : []
    readonly property var results: searching
        ? entries.filter(e => e.text.toLowerCase().includes(term) || e.keys.includes(term)).slice(0, 8)
        : []
}
