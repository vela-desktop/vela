// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtQuick.Window
import Vela.Controls

// The Settings window, like Windows 11: account, search and sections on the
// left; the page on the right, with its path in the title.
Window {
    id: root
    width: 1100
    height: 760
    minimumWidth: 760
    minimumHeight: 500
    visible: true
    title: qsTr("Settings")
    color: Theme.background

    // A theme's see-through background (Window Glass) is glass: the
    // compositor blurs what is behind the window. Vela's own is opaque and
    // asks for nothing.
    readonly property var glass: Theme.background.a < 1 ? [Qt.rect(0, 0, width, height)] : []
    onGlassChanged: Effects.setBlur(root, glass)

    property bool seenInactive: false
    onActiveChanged: {
        Theme.windowActive = active
        if (!active) {
            seenInactive = true
        } else if (seenInactive) {
            Prefs.reload() // the shell may have changed something (Do not disturb...)
        }
    }

    // --- the pages ---
    // From the catalogue shared with Start's search (common/src/
    // settingscatalog.h): id -> {title, parent, file, icon}, the titles in the
    // user's language (Qt.uiLanguage: again when it changes).
    // A text of the catalogue in the user's language; `language` only makes
    // the binding that asks depend on it.
    function catalogText(text, language) {
        return qsTranslate("SettingsCatalog", text)
    }
    readonly property var pages: {
        const out = {}
        const raw = Catalog.pages
        for (const id in raw) {
            const page = raw[id]
            out[id] = { title: catalogText(page.title, Qt.uiLanguage), parent: page.parent, file: page.file, icon: page.icon }
        }
        return out
    }
    readonly property var sections: ["home", "system", "bluetooth", "network", "personalization", "apps", "time-language", "keyboard", "accessibility"]
    // The names the shell uses (systemactions.cpp) for the menu entries.
    readonly property var aliases: ({
        "settings": "home", "personalize": "personalization", "taskbar-settings": "taskbar",
        "notification-settings": "notifications", "sound-settings": "sound",
        "mobility": "power", "installed-apps": "installed-apps",
        "bluetooth-settings": "bluetooth", "night-light-settings": "night-light", "accessibility-settings": "accessibility",
        "colors-settings": "colors"
    })

    // The output or input System > Sound > Properties shows: {kind, name}
    // (its node.name), and its device's name, which stays when the device
    // is turned off and its outputs and inputs are gone.
    property var soundDevice: ({ kind: "", name: "", device: "" })
    readonly property string soundDeviceTitle: {
        const list = soundDevice.kind === "output" ? Audio.outputs : soundDevice.kind === "input" ? Audio.inputs : []
        const endpoint = list.find(e => e.name === soundDevice.name)
        if (endpoint !== undefined) {
            return endpoint.description
        }
        const device = Audio.devices.find(d => d.name === soundDevice.device)
        return device !== undefined ? device.description : ""
    }
    function showSoundDevice(kind, name, device) {
        soundDevice = { kind: kind, name: name, device: device }
        navigate("sound-device")
    }

    function resolvePage(name) {
        if (name === "credential-setup") {
            return "system"
        }
        name = aliases[name] || name
        return Catalog.pages[name] ? name : "home"
    }

    property string current: resolvePage(Router.initialPage)
    readonly property string section: {
        let name = current
        while (pages[name] && pages[name].parent !== "") {
            name = pages[name].parent
        }
        return name
    }
    readonly property var crumbs: {
        const list = []
        let name = current
        while (name !== "" && pages[name]) {
            // The app in Default apps has its name in the path.
            const title = name === "default-app" && DefaultApps.selectedName !== "" ? DefaultApps.selectedName
                : name === "sound-device" && soundDeviceTitle !== "" ? soundDeviceTitle
                : pages[name].title
            list.unshift({ name: name, title: title })
            name = pages[name].parent
        }
        // Home isn't a parent in the path, like on Windows.
        return list
    }

    // Themes and styles apply at a click: what changed, with Undo (UndoBar).
    function offerUndo(text, undo) {
        undoBar.offer(text, undo)
    }

    // What the page opened by navigate() should show (open, scroll to, focus):
    // a style's card ("taskbar", "notifications"), from search or Themes. ""
    // first, so that asking twice for the same is a change again.
    property string reveal: ""

    function navigate(name, fromHistory, what) {
        name = aliases[name] || name
        if (!pages[name]) {
            name = "home"
        }
        reveal = ""
        if (!fromHistory && (name !== current || history.length === 0)) {
            const h = history.slice(0, historyIndex + 1)
            h.push(name)
            history = h
            historyIndex = h.length - 1
        }
        current = name
        search.text = ""
        reveal = what || ""
    }

    // The pages visited, for Back and Forward like Windows 11's Settings:
    // Alt+arrows, the keyboard's Back/Forward keys and the mouse's side
    // buttons (common/navigationbuttons.cpp), whatever has the focus.
    property var history: [resolvePage(Router.initialPage)]
    property int historyIndex: 0
    function back() {
        if (historyIndex > 0) {
            historyIndex--
            navigate(history[historyIndex], true)
        }
    }
    function forward() {
        if (historyIndex < history.length - 1) {
            historyIndex++
            navigate(history[historyIndex], true)
        }
    }
    Shortcut { sequences: [StandardKey.Back]; onActivated: root.back() }
    Shortcut { sequences: [StandardKey.Forward]; onActivated: root.forward() }

    // The login session requests this page until a valid preference is saved.
    // Opening Settings later, or forwarding to an already-running instance,
    // must obey the same rule; the implicit KWallet fallback is not consent.
    function showCredentialSetup() {
        Prefs.reload()
        root.navigate("system")
        if (!Prefs.secretBackendConfigured) {
            credentialSetupDialog.open()
        }
    }

    Component.onCompleted: {
        if (glass.length) {
            Effects.setBlur(root, glass)
        }
        if (Router.initialPage === "credential-setup" && !Prefs.secretBackendConfigured) {
            credentialSetupDialog.open()
        }
    }

    Connections {
        target: Router
        function onPageRequested(page) {
            if (page === "credential-setup") {
                root.showCredentialSetup()
            } else if (page !== "") {
                root.navigate(page)
            }
            if (root.visibility === Window.Minimized) {
                root.showNormal()
            }
            root.requestActivate()
        }
    }

    // --- search: "Find a setting" ---
    // Translate the search index lazily on first non-empty query rather than
    // mapping the full catalog during startup.
    property string searchIndexLanguage: ""
    property var cachedSearchIndex: []
    function getSearchIndex(language) {
        if (cachedSearchIndex.length === 0 || searchIndexLanguage !== language) {
            cachedSearchIndex = Catalog.entries.map(e => ({
                page: e.page,
                reveal: e.reveal !== "" ? e.reveal : undefined,
                text: catalogText(e.text, language),
                keys: catalogText(e.keys, language)
            }))
            searchIndexLanguage = language
        }
        return cachedSearchIndex
    }
    readonly property var searchResults: {
        const q = search.text.trim().toLowerCase()
        if (q === "") {
            return []
        }
        return getSearchIndex(Qt.uiLanguage)
            .filter(e => e.text.toLowerCase().indexOf(q) >= 0 || e.keys.indexOf(q) >= 0)
            .slice(0, 8)
    }

    // --- navigation on the left ---
    Item {
        id: nav
        x: 0
        y: 0
        width: 296
        height: parent.height

        // The account
        Row {
            id: account
            x: 16
            y: 16
            spacing: 14
            Rectangle {
                width: 64
                height: 64
                radius: 32
                color: Theme.accentFill
                Text {
                    anchors.centerIn: parent
                    text: About.userName.charAt(0).toUpperCase()
                    color: Theme.accentText
                    font.pixelSize: 26
                    font.weight: Font.DemiBold
                }
            }
            Column {
                anchors.verticalCenter: parent.verticalCenter
                width: nav.width - 32 - 64 - 14
                Text {
                    width: parent.width
                    text: About.userName
                    color: Theme.text
                    font.pixelSize: Theme.fontBody
                    font.weight: Font.DemiBold
                    elide: Text.ElideRight
                }
                Text {
                    text: qsTr("Local account")
                    color: Theme.textSecondary
                    font.pixelSize: Theme.fontCaption
                }
            }
        }

        TextBox {
            id: search
            x: 16
            anchors.top: account.bottom
            anchors.topMargin: 20
            width: nav.width - 32
            placeholderText: qsTr("Find a setting")
            rightPadding: 36
            Keys.onReturnPressed: {
                if (root.searchResults.length > 0) {
                    root.navigate(root.searchResults[0].page, false, root.searchResults[0].reveal)
                }
            }
            Keys.onEscapePressed: text = ""
            Icon {
                anchors { right: parent.right; rightMargin: 10; verticalCenter: parent.verticalCenter }
                name: "edit-find"
                opacity: 0.8
            }
        }

        ListView {
            id: sectionList
            anchors { top: search.bottom; topMargin: 12; left: parent.left; right: parent.right; bottom: parent.bottom }
            leftMargin: 8
            rightMargin: 8
            interactive: contentHeight > height
            boundsBehavior: Flickable.StopAtBounds
            model: root.sections
            spacing: 2
            delegate: NavigationEntry {
                required property string modelData
                objectName: "navigation:" + modelData
                width: sectionList.width - 16
                title: root.pages[modelData].title
                icon: root.pages[modelData].icon
                selected: root.section === modelData
                onActivated: root.navigate(modelData)
            }
        }

        // Search results, below the box.
        Rectangle {
            visible: root.searchResults.length > 0 && search.activeFocus
            x: search.x
            anchors.top: search.bottom
            anchors.topMargin: 4
            width: search.width
            height: results.height + 8
            radius: Theme.radiusOverlay
            color: Theme.flyout
            border.width: 1
            border.color: Qt.rgba(0, 0, 0, 0.4)
            z: 10
            Column {
                id: results
                x: 4
                y: 4
                width: parent.width - 8
                Repeater {
                    model: root.searchResults
                    delegate: Fill {
                        id: result
                        required property var modelData
                        width: results.width
                        height: 40
                        radius: Theme.nested(Theme.radiusOverlay, 4, Theme.radius) // 4 inside the list
                        color: resultMouse.containsMouse ? Theme.subtleHover : Theme.subtleRest
                        Image {
                            x: 10
                            anchors.verticalCenter: parent.verticalCenter
                            width: 16
                            height: 16
                            source: Theme.fileIcons + encodeURIComponent(root.pages[result.modelData.page].icon)
                            sourceSize: Qt.size(width, height)
                        }
                        Text {
                            x: 38
                            width: parent.width - 46
                            anchors.verticalCenter: parent.verticalCenter
                            text: result.modelData.text
                            color: Theme.text
                            font.pixelSize: Theme.fontBody
                            elide: Text.ElideRight
                        }
                        MouseArea {
                            id: resultMouse
                            anchors.fill: parent
                            hoverEnabled: true
                            onClicked: root.navigate(result.modelData.page, false, result.modelData.reveal)
                        }
                    }
                }
            }
        }
    }

    // --- the page ---
    Item {
        id: content
        anchors { left: nav.right; top: parent.top; bottom: parent.bottom; right: parent.right; leftMargin: 20 }

        PageHeader {
            id: header
            y: 20
            crumbs: root.crumbs
            onNavigate: name => root.navigate(name)
        }

        Card {
            id: saveErrorCard
            visible: Prefs.saveError !== ""
            anchors { top: header.bottom; topMargin: 16; left: parent.left; right: parent.right; rightMargin: 24 }
            icon: "dialog-warning"
            title: qsTr("Could not save settings")
            description: Prefs.saveError
        }

        Loader {
            id: pageLoader
            anchors { top: saveErrorCard.visible ? saveErrorCard.bottom : header.bottom; topMargin: 20; left: parent.left; right: parent.right; bottom: parent.bottom }
            source: Qt.resolvedUrl(root.pages[root.current].file)
            onLoaded: {
                item.opacity = 0
                slide.y = 24 * Theme.motion
                enter.restart()
            }
            transform: Translate { id: slide }
            ParallelAnimation {
                id: enter
                NumberAnimation { target: pageLoader.item; property: "opacity"; to: 1; duration: Theme.normal }
                Eased { target: slide; property: "y"; to: 0; duration: Theme.long }
            }
        }

        UndoBar {
            id: undoBar
            maximumWidth: Math.min(560, pageLoader.width - 32)
            width: implicitWidth
            height: implicitHeight
            anchors { horizontalCenter: pageLoader.horizontalCenter; bottom: parent.bottom; bottomMargin: 24 }
        }
    }
    // TEMPORARY until Vela Secrets: explicit provider selection on the first
    // login and every subsequent login where secret-backend is still unset.
    // Neither Enter nor dismissing this dialog silently chooses KWallet.
    Dialog {
        id: credentialSetupDialog
        objectName: "credentialSetupDialog"
        parent: root.contentItem
        dialogWidth: 560
        title: qsTr("Choose your password manager")
        text: qsTr("Vela needs to know which existing password store your apps should use. KWallet is only a temporary fallback until you choose. No passwords will be transferred. Your choice will take effect after signing out and back in.")
            + ((!Prefs.isSecretBackendInstalled("kwallet") || !Prefs.isSecretBackendInstalled("gnome"))
                ? qsTr(" Unavailable providers are disabled; install the desired provider first.")
                : "")
        buttons: [
            { text: qsTr("KWallet (KDE)"), value: "kwallet", enabled: Prefs.isSecretBackendInstalled("kwallet") },
            { text: qsTr("GNOME Keyring"), value: "gnome", enabled: Prefs.isSecretBackendInstalled("gnome") },
            { text: qsTr("Decide later"), value: "cancel" }
        ]
        onChosen: value => {
            if (value === "kwallet" || value === "gnome") {
                Prefs.secretBackend = value
                // Failed writes are reported by the visible Settings page;
                // no persisted key means the prompt returns on next login.
            }
        }
    }
}
