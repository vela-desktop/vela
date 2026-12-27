// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

// A stand-in for Settings' Prefs (settings/src/preferences.h) under Qt Quick
// Test (settings_test.cpp makes it the context's Prefs): what
// Personalization's pieces read and call, with made-up themes and styles,
// and the changes they asked for in `calls`. A test's init() calls reset().
QtObject {
    // Window requests on a private test engine. No provider is contacted.
    property bool secretBackendChoiceNeeded: false
    property string secretBackend: ""
    readonly property string activeSecretBackend: "gnome"
    function isSecretBackendInstalled(name) { return name === "kwallet" || name === "gnome" }
    function reload() {}
    property QtObject windowSources: QtObject {
        property string initialPage: "home"
        signal pageRequested(string page)
        readonly property string userName: "Ada"
        readonly property var devices: []
        readonly property var entries: []
        readonly property var pages: {
            const out = {}
            for (const id of ["home", "system", "bluetooth", "network", "personalization",
                              "apps", "time-language", "keyboard", "accessibility"]) {
                // A leaf with no services. Only the surrounding window is under test.
                out[id] = { title: id, parent: "", file: "LevelBar.qml", icon: "" }
            }
            return out
        }
    }

    // Colors.
    property color accent: "#0078d4"
    // "theme", "wallpaper" or "chosen" (appearance/accentSource).
    property string accentSource: "theme"
    property string appTheme: "dark"
    property string saveError: ""
    property string shellTheme: "dark"
    readonly property bool light: appTheme === "light"
    // A picture in the tree, so that the previews have a wallpaper to load.
    property string wallpaper: Qt.resolvedUrl("../../themes/screenshots/themes/vela.png").toString().replace("file://", "")

    // Start's button: what the taskbar draws, and the distribution.
    property string startIcon: "vela"
    property string startIconSource: ""
    property string distributionName: "Test Linux"
    property string distributionLogo: "test-logo"

    // Personalization.
    property string visualTheme: "vela"
    property var surfaceStyles: ({})
    property int themesRevision: 0
    property string taskbarAlignment: "center"
    property string taskbarPosition: "bottom"
    // What styleGallery() lists: the themes ("") and each surface's styles.
    property var themes: []
    property var styles: ({})
    // What the calls read, kept apart: like the C++ ones, they make no
    // binding depend on these lists; themesRevision is what refreshes.
    readonly property var store: ({ themes: [], styles: {} })
    onThemesChanged: store.themes = themes
    onStylesChanged: store.styles = styles
    // Each theme's tokens, as resolveTheme() gives them (its chosen styles
    // merged): a test sets them, then bumps themesRevision as a file would.
    property var tokens: ({})
    // Themes resolveTheme() turns down (installed: false): too large...
    property var rejected: []
    property var incomplete: []
    // resolveTheme()'s layoutFromStyle: the taskbar style sets the layout.
    property bool layoutFromStyle: false
    // "From the theme"'s pictures (themeSurfacePictures()), by "<theme> <surface>":
    // { images, from }.
    property var surfacePictures: ({})
    // Context menu: the keys of the hidden entries.
    property var hiddenMenuEntries: []
    // The write fails, as with the file locked: the list stays as it was.
    property bool refuseMenuWrites: false
    // The changes asked for, in order: [call, arguments...].
    property var calls: []

    function reset() {
        saveError = ""
        accent = "#0078d4"
        accentSource = "theme"
        appTheme = "dark"
        shellTheme = "dark"
        visualTheme = "vela"
        hiddenMenuEntries = []
        refuseMenuWrites = false
        surfaceStyles = { taskbar: "", startmenu: "", notifications: "" }
        taskbarAlignment = "center"
        taskbarPosition = "bottom"
        startIcon = "vela"
        startIconSource = ""
        distributionName = "Test Linux"
        distributionLogo = "test-logo"
        themes = [
            { name: "vela", text: "Vela Official", author: "Brando Giuffrida", images: [] },
            { name: "glass", text: "Glass", author: "Lowell137", images: [] },
            { name: "mine", text: "Mine", author: "", images: [] }
        ]
        styles = {
            taskbar: [
                { name: "pill", text: "Pill", author: "Lowell137", images: [] },
                { name: "dock", text: "Dock", author: "Lowell137", images: [] }
            ],
            startmenu: [{ name: "square", text: "Square", author: "Lowell137", images: [] }],
            notifications: [{ name: "round", text: "Round", author: "Lowell137", images: [] }]
        }
        tokens = {}
        layoutFromStyle = false
        rejected = []
        incomplete = []
        surfacePictures = {}
        calls = []
        ++themesRevision
    }

    function record(call) {
        calls = calls.concat([call])
    }

    function setMenuEntriesHidden(keys, hidden) {
        record(["setMenuEntriesHidden", keys, hidden])
        if (refuseMenuWrites) {
            hiddenMenuEntriesChanged()
            return
        }
        const list = hiddenMenuEntries.filter(k => keys.indexOf(k) < 0)
        hiddenMenuEntries = hidden ? list.concat(keys) : list
    }
    function showAllMenuEntries() {
        record(["showAllMenuEntries"])
        hiddenMenuEntries = []
    }
    function displayName(surface, name) {
        const entry = styleGallery(surface).find(e => e.name === name)
        return entry ? entry.text : ""
    }
    function styleGallery(surface) {
        return surface === "" ? store.themes : (store.styles[surface] || [])
    }
    function themeSurfacePictures(theme, surface) {
        return surfacePictures[theme + " " + surface] || {}
    }
    function resolveTheme(name) {
        const complete = !incomplete.includes(name)
        return { usable: complete, complete: complete, installed: store.themes.some(t => t.name === name) && rejected.indexOf(name) < 0, tokens: tokens[name] || {}, problems: [],
            layoutFromStyle: layoutFromStyle }
    }
    function setSurfaceStyle(surface, style) {
        const chosen = Object.assign({}, surfaceStyles)
        chosen[surface] = style
        surfaceStyles = chosen
        record(["setSurfaceStyle", surface, style])
    }
    function resetThemes() {
        visualTheme = "vela"
        surfaceStyles = { taskbar: "", startmenu: "", notifications: "" }
        record(["resetThemes"])
    }
    function openThemesFolder(surface) {
        record(["openThemesFolder", surface])
    }
    // As Preferences: "picture" without a file keeps the one chosen before.
    function setStartIcon(kind, picture) {
        record(["setStartIcon", kind, picture === undefined ? "" : picture])
        startIcon = kind
        startIconSource = kind === "distribution" ? distributionLogo
            : kind === "picture" ? (picture ? picture.replace("file://", "") : startIconSource)
            : ""
    }
    function setThemeAndStyles(theme, chosen) {
        visualTheme = theme
        surfaceStyles = Object.assign({}, chosen)
        record(["setThemeAndStyles", theme, Object.assign({}, chosen)])
    }

    Component.onCompleted: reset()
}
