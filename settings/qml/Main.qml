// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound

import QtQuick
import QtQuick.Window
import Vela.Controls

// The Settings window, like Windows 11: account, search and sections on the
// left; the page on the right, with its path in the title.
AppWindow {
    id: root
    readonly property var preferences: Prefs
    width: 1100
    height: 760
    minimumWidth: 760
    minimumHeight: 500
    visible: false // main.cpp registers the toplevel before showing it
    title: qsTr("Settings")
    allowGlass: true

    property bool seenInactive: false
    onActiveChanged: {
        if (!active) {
            seenInactive = true
        } else if (seenInactive) {
            root.preferences.reload() // the shell may have changed something (Do not disturb...)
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
            const title = id === "power" && (PowerPanel.state.laptop ?? Status.batteryPresent)
                ? qsTr("Power & battery") : catalogText(page.title, Qt.uiLanguage)
            out[id] = { title: title, parent: page.parent, file: page.file, icon: page.icon }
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
        return pages[name] ? name : "home"
    }

    readonly property string initialPage: resolvePage(Router.initialPage)
    property string current: initialPage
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
        undoBar.active = true
        const bar = undoBar.item as UndoBar
        bar.offer(text, undo)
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
        if (!fromHistory) history.visit(name)
        current = name
        search.text = ""
        reveal = what || ""
    }

    // The pages visited, for Back and Forward like Windows 11's Settings:
    // Alt+arrows, the keyboard's Back/Forward keys and the mouse's side
    // buttons (common/src/navigationbuttons.cpp), whatever has the focus.
    LocationHistory {
        id: history
        initial: root.initialPage
        onRevisited: key => root.navigate(key, true)
    }
    function back() { history.back() }
    function forward() { history.forward() }
    NavigationShortcuts {
        onBack: root.back()
        onForward: root.forward()
    }

    // The login session requests this page until a valid preference is saved.
    // Opening Settings later, or forwarding to an already-running instance,
    // must obey the same rule; the provisional backend is not consent.
    function showCredentialSetup() {
        root.preferences.reload()
        root.navigate("system")
        root.promptIfNeeded()
    }

    function promptIfNeeded() {
        if (!root.preferences.secretBackendChoiceNeeded) return
        if (!credentialSetupDialog)
            credentialSetupDialog = setupComponent.createObject(root.contentItem)
        credentialSetupDialog.open()
    }

    Component.onCompleted: if (Router.initialPage === "credential-setup") root.promptIfNeeded()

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
    SettingsSearch {
        id: settingsSearch
        catalog: Catalog
        pages: root.pages
        query: search.text
    }

    // --- navigation on the left ---
    Item {
        id: nav
        // Accessibility actions can reach both panes through a modal scrim.
        // Re-enable them as soon as the prompt hides, before it restores focus.
        enabled: !root.credentialSetupDialog?.visible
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
                RoleText {
                    role: RoleText.Initial
                    anchors.centerIn: parent
                    text: About.userName.charAt(0).toUpperCase()
                    color: Theme.accentText
                }
            }
            Column {
                anchors.verticalCenter: parent.verticalCenter
                width: nav.width - 32 - 64 - 14
                RoleText {
                    role: RoleText.Label
                    width: parent.width
                    text: About.userName
                    elide: Text.ElideRight
                }
                RoleText {
                    role: RoleText.Caption
                    text: qsTr("Local account")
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
                if (settingsSearch.results.length > 0) {
                    root.navigate(settingsSearch.results[0].page, false, settingsSearch.results[0].reveal)
                }
            }
            Keys.onEscapePressed: text = ""
            Icon {
                anchors { right: parent.right; rightMargin: 10; verticalCenter: parent.verticalCenter }
                name: "edit-find"
                opacity: 0.8
            }
        }

        NavigationPane {
            id: sectionList
            anchors { top: search.bottom; topMargin: 12; left: parent.left; right: parent.right; bottom: parent.bottom }
            verticalInset: 4
            Repeater {
                model: root.sections
                delegate: NavigationRow {
                    required property string modelData
                    pane: sectionList
                    destination: modelData
                    objectName: "navigation:" + modelData
                    text: root.pages[modelData].title
                    icon.name: root.pages[modelData].icon
                    selected: root.section === modelData
                    onActivated: root.navigate(modelData)
                }
            }
        }

        // Search results, below the box.
        Rectangle {
            visible: settingsSearch.results.length > 0 && search.activeFocus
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
                    model: settingsSearch.results
                    delegate: Fill {
                        id: result
                        required property var modelData
                        width: results.width
                        height: 40
                        radius: Theme.nested(Theme.radiusOverlay, 4, Theme.radius) // 4 inside the list
                        color: resultMouse.containsMouse ? Theme.subtleHover : Theme.subtleRest
                        Icon {
                            x: 10
                            anchors.verticalCenter: parent.verticalCenter
                            size: 16
                            source: Theme.fileIcons + encodeURIComponent(root.pages[result.modelData.page].icon)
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
    PageLayout {
        id: content
        enabled: !root.credentialSetupDialog?.visible
        anchors { left: nav.right; top: parent.top; bottom: parent.bottom; right: parent.right; leftMargin: 20 }

        header: PageHeader {
            id: header
            y: 20
            width: Math.max(0, parent.width - 24)
            menus: headingMenus
            crumbs: root.crumbs
            maximumWidth: content.width - 24
            onNavigate: name => root.navigate(name)
        }

        commands: Card {
            id: saveErrorCard
            visible: root.preferences.saveError !== ""
            y: Theme.inset
            width: Math.max(0, parent.width - Theme.pageInset)
            icon: "dialog-warning"
            title: qsTr("Could not save settings")
            description: root.preferences.saveError
        }

        body: Loader {
            id: pageLoader
            anchors { fill: parent; topMargin: 20 }
            source: Qt.resolvedUrl(root.pages[root.current].file)
            onLoaded: {
                const page = pageLoader.item as Item
                if (!page)
                    return
                page.opacity = 0
                slide.y = 24 * Theme.motion
                enter.restart()
            }
            transform: Translate { id: slide }
            ParallelAnimation {
                id: enter
                NumberAnimation { target: pageLoader.item; property: "opacity"; to: 1; duration: Theme.normal }
                Eased { target: slide; property: "y"; to: 0; duration: Theme.longDuration }
            }
        }

        overlay: Loader {
            id: undoBar
            active: false
            anchors { horizontalCenter: parent.horizontalCenter; bottom: parent.bottom; bottomMargin: Theme.pageInset }
            sourceComponent: UndoBar {
                maximumWidth: Math.min(560, pageLoader.width - 32)
                width: implicitWidth
                height: implicitHeight
            }
        }
    }
    MenuStack {
        id: headingMenus
        anchors.fill: parent
        fallbackFocus: search
    }

    // TEMPORARY until Vela Secrets: explicit provider selection on every
    // login while both providers are installed and secret-backend is unset.
    // Neither Enter nor dismissing this dialog silently chooses one.
    property Dialog credentialSetupDialog
    Component {
        id: setupComponent
        Dialog {
            objectName: "credentialSetupDialog"
            readonly property bool choiceNeeded: root.preferences.secretBackendChoiceNeeded
            onChoiceNeededChanged: if (!choiceNeeded) close()
            dialogWidth: 560
            title: qsTr("Choose your password manager")
            text: qsTr("Both KWallet and GNOME's password manager are installed, and Vela should use only one of them. Until you choose, this session uses %1 provisionally and leaves the other one running, so apps may save passwords in different places. Choose the one that holds your passwords. Vela remembers your choice for your next login. To use just this manager, sign out of all other graphical sessions. No passwords are transferred.")
                .arg(root.preferences.activeSecretBackend === "gnome" ? qsTr("GNOME Keyring or oo7") : qsTr("KWallet"))
            buttons: [
                { text: qsTr("KWallet (KDE)"), value: "kwallet" },
                { text: qsTr("GNOME (Keyring/oo7)"), value: "gnome" },
                { text: qsTr("Decide later"), value: "cancel" }
            ]
            onChosen: value => {
                if (value === "kwallet" || value === "gnome") {
                    root.preferences.secretBackend = value
                    // Failed writes are reported by the visible Settings page;
                    // no persisted key means the prompt returns on next login.
                }
            }
        }
    }
}
