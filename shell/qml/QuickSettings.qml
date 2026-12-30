// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtQuick.Templates as T
import Vela.Audio
import Vela.Bluetooth
import Vela.Controls

// Quick settings (Win+A, or a click on the taskbar's system icons), like
// Windows 11: tiles to turn on and off (Wi-Fi, Bluetooth, airplane mode, power
// saving, night light...), brightness and volume, battery and Settings at the
// bottom. An acrylic panel at the bottom right. Some tiles have a page of
// their own: the Wi-Fi arrow lists the networks to choose one, the
// Bluetooth arrow the paired devices to connect or disconnect, Accessibility
// turns on the magnifier, color filters and sticky keys; the arrow next to
// the volume opens the sound page (outputs and the mixer, Win+Ctrl+V). The
// brightness is the display the panel opens on (docs/brightness.md §8); with
// more displays that have one, its arrow opens a slider for each.
Window {
    id: root
    readonly property var systemStatus: Status
    visible: false
    // The panel with room for its shadow around it, cut where the window
    // meets the taskbar and the output's edge (docs/visual-coherence.md
    // §6.9): the panel rests 12 units from both.
    readonly property real room: shadow.reach
    // In the clock's corner, wherever the taskbar is (docs/taskbar.md §11.3).
    readonly property Styles.TaskbarStyle bar: Styles.taskbar
    readonly property int edges: bar.trayCorner
    readonly property bool orbit: bar.orbit
    readonly property bool home: orbit && page === ""
    readonly property bool controls: orbit ? page === "controls" : page === ""
    // With a style, the blur is rounded like the panel (Styles.qml).
    readonly property real blurRadius: orbit || Styles.quickSettings.chosen ? Styles.quickSettings.radius : 0
    width: bar.pad("left", edges, 12, room) + 360 + bar.pad("right", edges, 12, room)
    height: room + d.roomHeight + 12
    color: "transparent"

    // The empty page opens Quick Settings, or Orbit's combined panel.
    // In Orbit "controls" opens the complete set of quick settings.
    property string page: ""

    // The brightness of the display the panel is on, and of every display
    // that has one; read live while the panel is open (§5.5).
    readonly property var brightnessHere: Brightness.outputs.find(o => o.name === (root.screen ? root.screen.name : ""))
    readonly property var brightnessOutputs: Brightness.outputs.filter(o => o.available)
    Binding {
        target: Brightness
        property: "live"
        value: root.visible && (!root.orbit || root.controls || root.page === "brightness")
    }
    Binding {
        target: Menus
        property: "volumeSliderShown"
        value: root.visible && root.controls
    }
    Binding {
        target: Menus
        property: "brightnessSliderOutput"
        value: (root.controls || root.page === "brightness") && root.brightnessHere !== undefined
            && root.brightnessHere.available ? root.brightnessHere.name : ""
    }

    function open(target) {
        Menus.notificationCenterOpen = false
        if (orbit) {
            Notifications.collectPopups()
            Power.refresh()
        }
        // Reopened while leaving: it turns back from where it is, as it was.
        if (!motion.closing || !Menus.onScreen(root, target)) {
            page = ""
            d.settle()
            root.screenLeft = Menus.placeTrayPanel(root, "icons", motion.x, motion.width, target)
        }
        visible = true
        Menus.quickSettingsOpen = true
        motion.open()
        panel.forceActiveFocus()
        Effects.setBlur(root, [motion.visibleArea], root.blurRadius)
    }
    function close() {
        if (!motion.opened) {
            return
        }
        Menus.quickSettingsOpen = false
        motion.close(!visible)
    }
    function toggle() {
        const target = Menus.targetScreen()
        if (motion.opened && Menus.onScreen(root, target)) {
            close()
        } else {
            open(target)
        }
    }
    // Win+Ctrl+V, "Open volume mixer": straight to the sound page.
    function toggleSound() {
        const target = Menus.targetScreen()
        if (motion.opened && page === "sound" && Menus.onScreen(root, target)) {
            close()
            return
        }
        if (!motion.opened || !Menus.onScreen(root, target)) {
            open(target)
        }
        showPage("sound")
    }
    // Forward a page comes in from the right, back from the left.
    function showPage(name) {
        if (name === page) {
            return
        }
        pageSlideIn.from = (name === "" ? -24 : 24) * Theme.motion
        page = name
        pageIn.restart()
        if (name === "wifi") {
            wifiPage.expanded = ""
            wifiPage.password = ""
            Network.scan() // cached networks appear immediately, rescan in background
        }
        if (name === "bluetooth") {
            devicesView.expanded = ""
            Bluetooth.clearError()
        }
        panel.forceActiveFocus()
    }
    // At the bottom right, above the taskbar: from panel to output
    // coordinates.
    // The window's left edge on the output, -1 at the output's right edge
    // (Menus.placeTrayPanel(): above a centered taskbar's icons, or not).
    property int screenLeft: -1
    function screenPoint(item, x, y) {
        const p = item.mapToItem(null, x, y)
        const o = Menus.trayPanelOrigin(root, root.screenLeft)
        return Qt.point(o.x + p.x, o.y + p.y)
    }
    // The outputs (or inputs) for one app (the mixer), in a menu under its
    // button.
    function chooseAppDevice(app, button, input) {
        const choose = name => () => input ? Audio.setAppInput(app.key, name) : Audio.setAppOutput(app.key, name)
        const current = input ? app.input : app.output
        const entries = [{ text: input ? qsTr("Default input") : qsTr("Default output"), radio: true,
                           checked: current === "", action: choose("") },
                         { separator: true }]
        for (const device of input ? Audio.inputs : Audio.outputs) {
            entries.push({ text: device.description.replace(/&/g, "&&"), icon: device.icon, radio: true,
                           checked: current === device.name, action: choose(device.name) })
        }
        const p = screenPoint(button, 0, button.height + 4)
        Menus.open(entries, p.x, p.y, { minWidth: 240, screen: root.screen ? root.screen.name : "" })
    }
    // The system volume: the default output's.
    function setSystemVolume(value) {
        if (Audio.muted) Audio.setMuted("output", Audio.defaultOutput, false)
        Audio.setVolume("output", Audio.defaultOutput, value)
    }
    function openSettings(name) {
        close()
        System.trigger(name)
    }

    Connections {
        target: Shell
        function onQuickSettingsRequested() { root.toggle() }
        function onSoundOutputRequested() { root.toggleSound() }
        function onNotificationCenterRequested() {
            if (root.orbit) root.toggle()
            else root.close()
        }
    }
    // The taskbar moved to another edge: the panel's place, and the origin
    // its menus open from, belong to the old one. Placed again on reopening.
    Connections {
        target: Styles.taskbar
        function onPositionChanged() { root.close() }
        function onOrbitChanged() {
            root.close()
            root.page = ""
            d.settle()
        }
    }

    // Back from a page: Alt+Left, the keyboard's Back key and the mouse's
    // side button (common/src/navigationbuttons.cpp), like the arrow at the top.
    NavigationShortcuts {
        backEnabled: root.page !== ""
        forwardEnabled: false
        onBack: root.showPage("")
    }

    // Removing a display can hide the layer without a focus change.
    // Reset the toggle so one swipe reopens it on the remaining display.
    onVisibleChanged: if (!visible && motion.opened) close()
    onActiveChanged: {
        if (!active && motion.opened && !Menus.isOpen) {
            close()
        }
    }

    // The panel's height follows its page (docs/visual-coherence.md §6.10):
    // between pages, and when a page grows or shrinks, it animates in
    // `normal`, at once without animation effects. The window grows to the
    // larger height before the panel animates and shrinks after it: two
    // configures per change, none per frame, and at rest the window is just
    // the panel and its shadow, so clicks above it reach what is below.
    readonly property real targetHeight: home ? orbitPage.height + orbitPage.y + footer.height
        : controls ? content.height + content.y + 8 + footer.height
        : page === "calendar" ? calendar.height + 32
        : (page === "wifi" ? wifiPage.finalHeight : page === "bluetooth" ? bluetoothPage.finalHeight
           : page === "sound" ? soundPage.height
           : page === "brightness" ? brightnessPage.height : accessPage.height) + 32
    onTargetHeightChanged: d.fit()

    QtObject {
        id: d
        property real panelHeight: 0
        property real roomHeight: 0

        function settle() {
            heightAnimation.stop()
            panelHeight = root.targetHeight
            roomHeight = panelHeight
        }
        function fit() {
            if (!root.visible || Theme.motion === 0) {
                settle()
                return
            }
            if (heightAnimation.running && heightAnimation.to === root.targetHeight) {
                return
            }
            roomHeight = Math.max(roomHeight, panelHeight, root.targetHeight)
            heightAnimation.to = root.targetHeight
            heightAnimation.restart()
        }
    }
    Eased {
        id: heightAnimation
        target: d
        property: "panelHeight"
        onFinished: d.roomHeight = d.panelHeight // stopped by a new change: not yet
    }
    // A page comes in sliding and fading; the old one goes at once.
    ParallelAnimation {
        id: pageIn
        Eased { target: pages; property: "opacity"; from: 0; to: 1; duration: Theme.fast }
        Eased { id: pageSlideIn; target: pageSlide; property: "x"; to: 0 }
    }

    // A tile (QuickSettingsTile.qml), its expressive width half the panel's
    // content less the gap.
    component Tile: QuickSettingsTile {
        expressiveWidth: (content.width - 8) / 2
    }

    // A slider (brightness, volume, an app's volume) with its icon on the
    // left: a click on it mutes. `details`: an arrow on the right opening a
    // page (the volume's: the sound page). While it's dragged the number shows
    // above the knob, like Windows. The wheel steps it like the volume keys
    // (`wheeled`), a step every notch.
    component SliderRow: Item {
        id: row
        property string icon
        property real value
        property bool muted: false
        // An app's icon (the mixer): muted, it fades and gets a crossed
        // speaker; the volume's icon is already the crossed one.
        property bool appIcon: false
        property bool details: false
        property string detailsName: qsTr("Sound output")
        property string name // what it changes, for screen readers
        // Shown, not movable (a display that doesn't answer).
        property bool locked: false
        // What it plays now, 0-1 (docs/audio.md §7.1); below 0: no bar.
        property real level: -1
        signal moved(real value)
        signal wheeled(int direction)
        signal iconClicked()
        signal detailsClicked()
        width: parent.width
        height: 36

        Button {
            id: iconButton
            subtle: true
            width: 36
            height: 36
            icon.name: row.muted && row.appIcon ? "" : row.icon
            icon.width: 18
            icon.height: 18
            Accessible.name: row.muted ? qsTr("Unmute") : qsTr("Mute")
            onClicked: row.iconClicked()
            Icon {
                visible: row.muted && row.appIcon
                anchors.centerIn: parent
                name: row.icon
                size: 18
                opacity: 0.45
            }
            Icon {
                visible: row.muted && row.appIcon
                anchors { right: parent.right; bottom: parent.bottom; margins: 5 }
                name: "audio-volume-muted"
                size: 12
            }
        }
        // The level: a thin bar under the track, below the knob.
        Rectangle {
            visible: row.level >= 0
            x: slider.x + slider.trackStart
            y: slider.y + slider.height / 2 + 5
            width: slider.trackLength * Math.max(0, Math.min(1, row.level))
            height: 2
            radius: 1
            color: Theme.accentFill
            opacity: 0.6
        }
        // The track starts 12 after the icon: the knob's half-width earlier.
        Slider {
            id: slider
            anchors { left: iconButton.right; leftMargin: 2; right: detailsButton.left; rightMargin: -2; verticalCenter: parent.verticalCenter }
            thick: Styles.quickSettings.thickSlider
            knobBorder: !Styles.quickSettings.borderless
            value: row.value
            enabled: !row.locked
            wheelEnabled: false
            // The expressive variant's fill: M3's slider, primary.
            fillColor: row.muted ? Theme.textSecondary : Styles.quickSettings.expressive ? Theme.primary : Theme.accentFill
            Accessible.name: row.name
            onMoved: row.moved(value)
        }
        Rectangle {
            visible: slider.pressed
            x: slider.x + slider.handle.x + slider.handle.width / 2 - width / 2
            y: slider.y + slider.handle.y - 6 - height
            width: valueText.implicitWidth + 16
            height: 26
            radius: Theme.radius
            color: Theme.popup
            border.width: 1
            border.color: Theme.stroke
            Text {
                id: valueText
                anchors.centerIn: parent
                text: Math.round(slider.value * 100)
                color: Theme.text
                font.pixelSize: Theme.fontCaption
            }
        }
        WheelHandler {
            target: null
            enabled: !row.locked
            // Touchpads add up their small steps.
            property real rest: 0
            onWheel: event => {
                rest += event.angleDelta.y
                while (Math.abs(rest) >= 120) {
                    row.wheeled(rest > 0 ? 1 : -1)
                    rest -= rest > 0 ? 120 : -120
                }
            }
        }
        // A style without the footer band (quicksettings-flat-footer): the
        // mixer's icon before the arrow.
        Button {
            id: detailsButton
            anchors.right: parent.right
            visible: row.details
            subtle: true
            width: row.details ? (Styles.quickSettings.flatFooter ? 52 : 36) : 0
            height: 36
            Accessible.name: row.detailsName
            onClicked: row.detailsClicked()
            Icon {
                visible: Styles.quickSettings.flatFooter
                x: 6
                anchors.verticalCenter: parent.verticalCenter
                name: "view-media-equalizer" // as Settings' Volume mixer page
                size: 20
            }
            Chevron {
                x: Styles.quickSettings.flatFooter ? 34 : (parent.width - width) / 2
                anchors.verticalCenter: parent.verticalCenter
            }
        }
    }

    // One display's brightness (docs/brightness.md §8): its slider, locked
    // while the display doesn't answer, and a line when it moved back.
    component BrightnessRow: Column {
        id: brightnessRow
        required property var output
        property bool showLabel: false
        property bool details: false
        signal detailsClicked()
        width: parent.width
        spacing: 0

        Text {
            visible: brightnessRow.showLabel
            x: 8
            width: parent.width - 16
            text: brightnessRow.output.label
            color: Theme.textSecondary
            font.pixelSize: Theme.fontCaption
            elide: Text.ElideRight
        }
        SliderRow {
            icon: "brightness-high"
            name: brightnessRow.showLabel ? qsTr("Brightness of %1").arg(brightnessRow.output.label) : qsTr("Brightness")
            value: brightnessRow.output.value
            locked: brightnessRow.output.locked
            details: brightnessRow.details
            detailsName: qsTr("Brightness of each display")
            onMoved: value => Brightness.setValue(brightnessRow.output.name, value)
            onWheeled: direction => Brightness.step(brightnessRow.output.name, direction)
            onDetailsClicked: brightnessRow.detailsClicked()
        }
        Text {
            visible: text !== ""
            x: 38
            width: parent.width - 38
            bottomPadding: 4
            text: brightnessRow.output.locked ? qsTr("This display isn't responding")
                : brightnessRow.output.refused ? qsTr("The display didn't accept the change") : ""
            color: Theme.textSecondary
            font.pixelSize: Theme.fontCaption
            wrapMode: Text.WordWrap
        }
    }

    // A page header: back, the title, and on the right what's needed.
    component PageHeader: Item {
        id: header
        property string title
        default property alias trailing: trailingSlot.data
        width: parent.width
        height: 36
        Button {
            id: back
            // At the top of a page, 16 inside the panel's corner.
            outerRadius: Styles.quickSettings.radius
            outerGap: 16
            subtle: true
            width: 32
            height: 32
            anchors.verticalCenter: parent.verticalCenter
            icon.name: "go-previous"
            Accessible.name: qsTr("Back")
            onClicked: root.showPage("")
        }
        Text {
            anchors { left: back.right; leftMargin: 8; verticalCenter: parent.verticalCenter }
            text: header.title
            color: Theme.text
            font.pixelSize: Theme.fontBody + 2
            font.weight: Font.DemiBold
        }
        Item {
            id: trailingSlot
            anchors { right: parent.right; verticalCenter: parent.verticalCenter }
            width: childrenRect.width
            height: childrenRect.height
        }
    }

    // Where an app's sound goes or comes from, in the mixer: a small button
    // with an arrow, which opens the list.
    component DeviceChooser: T.AbstractButton {
        id: chooser
        anchors { right: parent.right; rightMargin: 4; verticalCenter: parent.verticalCenter }
        width: visible ? Math.min(chooserMetrics.advanceWidth, soundColumn.width * 0.45) + 28 : 0
        height: 22
        hoverEnabled: true
        focusPolicy: Qt.TabFocus
        background: Fill {
            color: chooser.down ? Theme.subtlePressed : chooser.hovered ? Theme.subtleHover : Theme.subtleRest
            FocusRing { visible: chooser.visualFocus }
        }
        TextMetrics {
            id: chooserMetrics
            text: chooser.text
            font.pixelSize: Theme.fontCaption
        }
        contentItem: Item {
            Text {
                id: chooserLabel
                x: 8
                anchors.verticalCenter: parent.verticalCenter
                width: parent.width - 28
                text: chooser.text
                color: Theme.textSecondary
                font.pixelSize: Theme.fontCaption
                elide: Text.ElideRight
            }
            Chevron {
                anchors { right: parent.right; rightMargin: 8; verticalCenter: parent.verticalCenter }
                down: true
                color: Theme.textSecondary
            }
        }
    }

    // A link at the bottom of a page ("More settings..."), like WinUI's
    // HyperlinkButton: its background fades in under the pointer. The text
    // stays aligned with the page.
    component Link: T.AbstractButton {
        id: link
        property string target
        x: -leftPadding
        leftPadding: 6
        rightPadding: 6
        topPadding: 4
        bottomPadding: 4
        implicitWidth: implicitContentWidth + leftPadding + rightPadding
        implicitHeight: implicitContentHeight + topPadding + bottomPadding
        hoverEnabled: true
        focusPolicy: Qt.TabFocus
        Keys.onReturnPressed: clicked()
        Keys.onEnterPressed: clicked()
        background: Fill {
            // At the bottom of a page, 16 inside the panel's corner.
            radius: Theme.nested(Styles.quickSettings.radius, 16, Theme.radius)
            color: link.down ? Theme.subtlePressed : link.hovered ? Theme.subtleHover : Theme.subtleRest
            FocusRing { visible: link.visualFocus }
        }
        contentItem: Text {
            text: link.text
            color: Theme.link
            opacity: link.down ? 0.8 : 1
            font.pixelSize: Theme.fontBody
        }
        onClicked: root.openSettings(link.target)
    }

    ShadowRoom {
        panels: [panel]
        onOutside: root.close()
    }

    // It rises 48 units from behind the taskbar, where the window cuts it,
    // like Start, and leaves the same way.
    PanelMotion {
        id: motion
        x: root.bar.pad("left", root.edges, 12, root.room)
        y: (root.edges & 1) ? 12 : root.height - 12 - height
        width: 360
        height: d.panelHeight
        // From the bar: up from a bottom one, down from a top one, sideways
        // from a vertical one.
        offset: root.bar.towards(48)
        onClosed: {
            root.visible = false
            d.settle()
        }
        onVisibleAreaChanged: Effects.setBlur(root, [visibleArea], root.blurRadius) // the travel while it moves, the panel at rest

        Shadow {
            id: shadow
            panelMotion: motion
            target: panel
        }

        Rectangle {
            id: panel
            anchors.fill: parent
            radius: Styles.quickSettings.radius
            color: Styles.quickSettings.surface
            border.width: root.orbit && !Styles.quickSettings.borderless ? 1 : 0
            border.color: Theme.stroke
            focus: true
            clip: true
            Keys.onEscapePressed: {
                if (root.page !== "") {
                    root.showPage("")
                } else {
                    root.close()
                }
            }

            Item {
                id: pages
                anchors.fill: parent
                transform: Translate { id: pageSlide }

                Loader {
                    id: orbitPage
                    active: root.orbit
                    visible: root.home
                    x: 14
                    y: 14
                    width: parent.width - 2 * x
                    sourceComponent: OrbitPanel {
                        status: Status
                        notices: Notifications
                        access: Access
                        availableHeight: Screen.height - root.bar.thickness - 24 - orbitPage.y - footer.height
                        onShowPage: page => root.showPage(page)
                        onOpenSettings: name => root.openSettings(name)
                        onInvoke: (notificationId, key, contactId) => {
                            Notifications.invokeFromHistory(notificationId, key, root, contactId)
                            if (key === "default") root.close()
                        }
                    }
                }

                Column {
                    id: calendar
                    visible: root.page === "calendar"
                    x: 16
                    y: 16
                    width: parent.width - 32
                    spacing: 8

                    PageHeader { title: qsTr("Calendar") }
                    Loader {
                        width: parent.width
                        active: root.orbit && root.page === "calendar"
                        sourceComponent: CalendarMonth {}
                    }
                }

                // ---------------------------------------------------------- main --
                Column {
                    id: content
                    visible: root.controls
                    // Expressive: 12 from the panel's edges, so a tile's
                    // square corners (16) are the panel's (28) less the
                    // padding (M3's nested radii); Vela's choice.
                    readonly property int pad: Styles.quickSettings.pad
                    x: pad
                    y: pad
                    width: parent.width - 2 * pad
                    spacing: 16

                    PageHeader {
                        visible: root.orbit
                        title: qsTr("Quick settings")
                    }
                    Grid {
                        columns: Styles.quickSettings.expressive ? 2 : 3
                        columnSpacing: 8
                        rowSpacing: Styles.quickSettings.expressive ? 8 : 4

                        Tile {
                            visible: Status.wifiAvailable
                            icon: Status.wifiEnabled ? "network-wireless" : "network-wireless-disconnected"
                            label: Status.networkWireless && Status.networkName !== "" ? Status.networkName : qsTr("Wi-Fi")
                            checked: Status.wifiEnabled
                            split: Network.available
                            onToggled: Status.setWifiEnabled(!Status.wifiEnabled)
                            onDetails: root.showPage("wifi")
                            onContextMenu: root.openSettings("network")
                        }
                        // Without Wi-Fi (a wired desktop): the network as it is,
                        // for information.
                        Tile {
                            visible: !Status.wifiAvailable
                            icon: Status.networkIconName
                            label: Status.networkConnected ? (Status.networkName !== "" ? Status.networkName : qsTr("Network")) : qsTr("Not connected")
                            checked: Status.networkConnected
                            onToggled: root.openSettings("network")
                            onContextMenu: root.openSettings("network")
                        }
                        // vela-bluetooth's (docs/bluetooth.md §9.2). A blocked
                        // platform switch shows it off: turning it on
                        // unblocks it.
                        Tile {
                            objectName: "bluetoothTile"
                            visible: Bluetooth.available || Bluetooth.platformBlocked
                            icon: Bluetooth.powered ? "network-bluetooth" : "network-bluetooth-inactive"
                            label: qsTr("Bluetooth")
                            checked: Bluetooth.powered
                            split: Bluetooth.available
                            onToggled: Bluetooth.setPowered(!Bluetooth.powered)
                            onDetails: root.showPage("bluetooth")
                            onContextMenu: root.openSettings("bluetooth-settings")
                        }
                        Tile {
                            visible: Status.wifiAvailable || Bluetooth.available || Bluetooth.platformBlocked
                            icon: "network-flightmode-on"
                            label: qsTr("Airplane mode")
                            checked: Status.airplane
                            onToggled: Status.setAirplaneMode(!Status.airplane)
                        }
                        Tile {
                            visible: root.systemStatus.powerSaverAvailable
                            icon: "battery-profile-powersave"
                            label: qsTr("Energy saver")
                            checked: root.systemStatus.powerSaver
                            onToggled: root.systemStatus.setPowerSaver(!root.systemStatus.powerSaver)
                            onContextMenu: root.openSettings("power")
                        }
                        Tile {
                            icon: "redshift-status-on"
                            label: qsTr("Night light")
                            checked: Access.nightLight
                            onToggled: Access.nightLight = !Access.nightLight
                            onContextMenu: root.openSettings("night-light-settings")
                        }
                        Tile {
                            icon: "preferences-desktop-accessibility"
                            label: qsTr("Accessibility")
                            checked: Access.magnifier || Access.colorFilter || Access.stickyKeys
                            menu: true
                            onDetails: root.showPage("accessibility")
                            onContextMenu: root.openSettings("accessibility-settings")
                        }
                    }

                    // A style without the footer band: a line above the sliders.
                    Rectangle {
                        visible: Styles.quickSettings.flatFooter
                        x: -content.pad
                        width: parent.width + 2 * content.pad
                        height: 1
                        color: Theme.stroke
                    }
                    // This display's; the arrow opens every display's.
                    BrightnessRow {
                        visible: root.brightnessHere !== undefined && root.brightnessHere.available
                        output: root.brightnessHere ?? ({ name: "", label: "", value: 0, locked: false, refused: false })
                        details: root.brightnessOutputs.length > 1
                        onDetailsClicked: root.showPage("brightness")
                    }
                    // The arrow opens the sound page: outputs and the mixer.
                    SliderRow {
                        visible: Audio.available && Audio.defaultOutput !== ""
                        icon: Audio.iconName
                        value: Audio.volume
                        muted: Audio.muted
                        details: Audio.available
                        onMoved: value => root.setSystemVolume(value)
                        onWheeled: direction => Audio.stepVolume("output", Audio.defaultOutput, direction)
                        onIconClicked: Audio.setMuted("output", Audio.defaultOutput, !Audio.muted)
                        onDetailsClicked: root.showPage("sound")
                    }
                }

                // --------------------------------------------- Wi-Fi networks --
                Column {
                    id: wifiPage
                    visible: root.page === "wifi"
                    x: 16
                    y: 16
                    width: parent.width - 32
                    spacing: 8
                    property string expanded: "" // the open network
                    property string connecting: "" // the network being connected to
                    property string password: ""
                    // Its height once the networks have finished opening or
                    // closing: the panel goes there at once, not frame by frame.
                    readonly property real finalHeight: height
                        + (networksView.visible ? Math.min(networks.finalHeight, 340) - networksView.height : 0)

                    PageHeader {
                        title: qsTr("Wi-Fi")
                        Switch {
                            showLabel: false
                            checked: Status.wifiEnabled
                            Accessible.name: qsTr("Wi-Fi")
                            onToggled: Status.setWifiEnabled(checked)
                        }
                    }
                    Text {
                        visible: !Status.wifiEnabled || Network.wifiNetworks.length === 0
                        width: parent.width
                        topPadding: 8
                        bottomPadding: 8
                        text: !Status.wifiEnabled ? qsTr("Wi-Fi is turned off.")
                            : Network.scanning ? qsTr("Looking for networks...") : qsTr("No networks found.")
                        color: Theme.textSecondary
                        font.pixelSize: Theme.fontBody
                        wrapMode: Text.WordWrap
                    }
                    Flickable {
                        id: networksView
                        visible: Status.wifiEnabled && Network.wifiNetworks.length > 0
                        width: parent.width
                        height: Math.min(contentHeight, 340)
                        contentHeight: networks.height
                        clip: true
                        boundsBehavior: Flickable.StopAtBounds
                        WheelScroll {}

                        Column {
                            id: networks
                            width: parent.width
                            spacing: 2
                            // Its height once every network has finished
                            // opening or closing.
                            readonly property real finalHeight: {
                                let h = height
                                for (let i = 0; i < networkRows.count; ++i) {
                                    const item = networkRows.itemAt(i)
                                    if (item) {
                                        h += item.fullHeight - item.height
                                    }
                                }
                                return h
                            }
                            Repeater {
                                id: networkRows
                                model: Network.wifiNetworks
                                // A network: a click opens it, with its
                                // password field and button, in `normal`.
                                delegate: ListItem {
                                    id: net
                                    outerRadius: Styles.quickSettings.radius // 16 inside the panel
                                    outerGap: 16
                                    required property var modelData
                                    readonly property bool open: wifiPage.expanded === modelData.ssid
                                    readonly property bool needsPassword: modelData.secure && !modelData.active
                                        && (!modelData.known || Network.passwordRequiredSsid === modelData.ssid)
                                    readonly property bool busy: wifiPage.connecting === modelData.ssid && Network.connectResult === ""
                                    readonly property real fullHeight: open ? 52 + actions.height + 12 : 52
                                    readonly property bool usable: !busy && (!needsPassword || wifiPage.password.length >= 8)
                                    width: networks.width
                                    height: fullHeight
                                    highlighted: open
                                    text: modelData.ssid
                                    Behavior on height { enabled: Theme.motion > 0; Eased {} }
                                    onClicked: {
                                        wifiPage.expanded = open ? "" : modelData.ssid
                                        wifiPage.password = ""
                                    }
                                    function activate() {
                                        if (!usable) return
                                        if (modelData.active) {
                                            Network.disconnectWifi(modelData.ssid)
                                        } else {
                                            wifiPage.connecting = modelData.ssid
                                            Network.connectWifi(modelData.ssid, needsPassword ? wifiPage.password : "")
                                        }
                                    }

                                    Icon {
                                        x: 12
                                        y: 16
                                        size: 20
                                        name: net.modelData.signal > 75 ? "network-wireless-signal-excellent"
                                            : net.modelData.signal > 50 ? "network-wireless-signal-good"
                                            : net.modelData.signal > 25 ? "network-wireless-signal-ok" : "network-wireless-signal-weak"
                                    }
                                    Column {
                                        x: 44
                                        y: (52 - height) / 2
                                        width: parent.width - 56
                                        Text {
                                            width: parent.width
                                            text: net.modelData.ssid
                                            color: Theme.text
                                            font.pixelSize: Theme.fontBody
                                            elide: Text.ElideRight
                                        }
                                        Text {
                                            text: net.busy ? qsTr("Connecting...")
                                                : net.modelData.active ? (net.modelData.secure ? qsTr("Connected, secured") : qsTr("Connected"))
                                                : net.modelData.secure ? qsTr("Secured") : qsTr("Open")
                                            color: Theme.textSecondary
                                            font.pixelSize: Theme.fontCaption
                                        }
                                    }

                                    // Shown while open, and while it closes; a click there
                                    // doesn't close it.
                                    MouseArea {
                                        y: 52
                                        width: parent.width
                                        height: parent.height - 52
                                        clip: true
                                        Column {
                                            id: actions
                                            visible: net.open || net.height > 52
                                            x: 44
                                            width: parent.width - 56
                                            spacing: 8

                                            // Ask for a key only on first join or if a
                                            // saved connection fails authentication.
                                            Rectangle {
                                                visible: net.needsPassword
                                                width: parent.width
                                                height: 32
                                                radius: Theme.radius
                                                color: Theme.control
                                                border.width: 1
                                                border.color: passwordField.activeFocus ? Theme.accent : Theme.stroke
                                                MenuTextField {
                                                    id: passwordField
                                                    anchors { fill: parent; leftMargin: 10; rightMargin: 10 }
                                                    verticalAlignment: TextInput.AlignVCenter
                                                    echoMode: TextInput.Password
                                                    text: wifiPage.password
                                                    onTextEdited: wifiPage.password = text
                                                    onAccepted: net.activate()
                                                    mapToScreen: (x, y) => root.screenPoint(passwordField, x, y)
                                                }
                                                Text {
                                                    anchors { left: parent.left; leftMargin: 10; verticalCenter: parent.verticalCenter }
                                                    visible: passwordField.text === ""
                                                    text: qsTr("Enter the network security key")
                                                    color: Theme.textSecondary
                                                    font.pixelSize: Theme.fontCaption
                                                }
                                            }
                                            Text {
                                                visible: wifiPage.connecting === net.modelData.ssid && Network.connectResult !== "" && Network.connectResult !== "ok"
                                                width: parent.width
                                                text: Network.connectResult
                                                color: Theme.light ? "#c42b1c" : "#ff99a4"
                                                font.pixelSize: Theme.fontCaption
                                                wrapMode: Text.WordWrap
                                            }
                                            Button {
                                                anchors.right: parent.right
                                                width: 120
                                                accent: !net.modelData.active
                                                usable: net.usable
                                                text: net.modelData.active ? qsTr("Disconnect") : net.needsPassword ? qsTr("Next") : qsTr("Connect")
                                                onClicked: net.activate()
                                            }
                                        }
                                    }
                                }
                            }
                        }
                    }
                    Item { width: 1; height: 4 }
                    Link {
                        text: qsTr("More Wi-Fi settings")
                        target: "network"
                    }
                }

                // -------------------------------------------------- Bluetooth --
                // The paired devices (BluetoothDevices, docs/bluetooth.md
                // §9.2), the switch and the refusals. Adding a device is
                // Settings' job.
                Column {
                    id: bluetoothPage
                    objectName: "bluetoothPage"
                    visible: root.page === "bluetooth"
                    x: 16
                    y: 16
                    width: parent.width - 32
                    spacing: 8
                    readonly property bool listed: Bluetooth.powered && Bluetooth.paired.length > 0
                    // Its height once the devices have finished opening or
                    // closing, as the Wi-Fi page's.
                    readonly property real finalHeight: height
                        + (devicesView.visible ? devicesView.finalHeight - devicesView.height : 0)

                    PageHeader {
                        title: qsTr("Bluetooth")
                        Switch {
                            showLabel: false
                            checked: Bluetooth.powered
                            Accessible.name: qsTr("Bluetooth")
                            onToggled: Bluetooth.setPowered(checked)
                        }
                    }
                    Text {
                        visible: !bluetoothPage.listed
                        width: parent.width
                        topPadding: 8
                        bottomPadding: 8
                        text: !Bluetooth.powered ? qsTr("Bluetooth is turned off.") : qsTr("No paired devices.")
                        color: Theme.textSecondary
                        font.pixelSize: Theme.fontBody
                        wrapMode: Text.WordWrap
                    }
                    BluetoothDevices {
                        id: devicesView
                        visible: bluetoothPage.listed
                        width: parent.width
                    }
                    // A refusal that isn't a device's own (the screen locked,
                    // another session in front...).
                    Text {
                        objectName: "bluetoothError"
                        visible: text !== ""
                        width: parent.width
                        text: Bluetooth.error
                        textFormat: Text.PlainText
                        color: Theme.critical
                        font.pixelSize: Theme.fontCaption
                        wrapMode: Text.WordWrap
                    }
                    Item { width: 1; height: 4 }
                    Link {
                        text: qsTr("More Bluetooth settings")
                        target: "bluetooth-settings"
                    }
                }

                // ------------------------------------------------------- sound --
                // Like Windows 11's: where the sound goes, then the volume of the
                // output and of each app playing.
                Column {
                    id: soundPage
                    visible: root.page === "sound"
                    x: 16
                    y: 16
                    width: parent.width - 32
                    spacing: 8

                    PageHeader { title: qsTr("Sound output") }
                    Flickable {
                        width: parent.width
                        height: Math.min(contentHeight, 440)
                        contentHeight: soundColumn.height
                        clip: true
                        boundsBehavior: Flickable.StopAtBounds
                        WheelScroll {}

                        Column {
                            id: soundColumn
                            width: parent.width
                            spacing: 2

                            Repeater {
                                model: Audio.outputs
                                delegate: ListItem {
                                    id: output
                                    outerRadius: Styles.quickSettings.radius // 16 inside the panel
                                    outerGap: 16
                                    required property var modelData
                                    width: soundColumn.width
                                    height: 44
                                    text: modelData.description
                                    highlighted: modelData.isDefault
                                    onClicked: Audio.setDefault("output", output.modelData.name)
                                    // The chosen one: the accent line on the left,
                                    // like a selected item on Windows.
                                    Rectangle {
                                        visible: output.modelData.isDefault
                                        x: 0
                                        anchors.verticalCenter: parent.verticalCenter
                                        width: 3
                                        height: 16
                                        radius: 1.5
                                        color: Theme.accent
                                    }
                                    Icon {
                                        x: 12
                                        anchors.verticalCenter: parent.verticalCenter
                                        name: output.modelData.icon
                                        size: 18
                                    }
                                    Text {
                                        x: 44
                                        anchors.verticalCenter: parent.verticalCenter
                                        width: parent.width - 56 - (battery.visible ? battery.width + 8 : 0)
                                        text: output.modelData.description
                                        color: Theme.text
                                        font.pixelSize: Theme.fontBody
                                        elide: Text.ElideRight
                                    }
                                    // A Bluetooth headset's charge, when it
                                    // reports it.
                                    Row {
                                        id: battery
                                        visible: output.modelData.battery >= 0
                                        anchors { right: parent.right; rightMargin: 12; verticalCenter: parent.verticalCenter }
                                        spacing: 4
                                        Icon {
                                            name: output.modelData.batteryIcon
                                            size: 16
                                        }
                                        Text {
                                            anchors.verticalCenter: parent.verticalCenter
                                            text: output.modelData.battery + "%"
                                            color: Theme.textSecondary
                                            font.pixelSize: Theme.fontCaption
                                        }
                                    }
                                }
                            }

                            Item { width: 1; height: 12 }
                            Text {
                                text: qsTr("Volume mixer")
                                color: Theme.text
                                font.pixelSize: Theme.fontBody
                                font.weight: Font.DemiBold
                                bottomPadding: 4
                            }
                            // The output's volume first, then the apps'.
                            Text {
                                text: (Audio.outputs.find(o => o.isDefault) || { description: qsTr("Speakers") }).description
                                width: parent.width
                                leftPadding: 48
                                color: Theme.textSecondary
                                font.pixelSize: Theme.fontCaption
                                elide: Text.ElideRight
                            }
                            SliderRow {
                                icon: Audio.iconName
                                value: Audio.volume
                                muted: Audio.muted
                                onMoved: value => root.setSystemVolume(value)
                                onWheeled: direction => Audio.stepVolume("output", Audio.defaultOutput, direction)
                                onIconClicked: Audio.setMuted("output", Audio.defaultOutput, !Audio.muted)
                            }
                            Repeater {
                                model: Audio.apps
                                delegate: Column {
                                    id: app
                                    required property var modelData
                                    width: soundColumn.width
                                    topPadding: 6
                                    // The name, and on the right where its sound
                                    // goes: a click chooses another output.
                                    Item {
                                        width: parent.width
                                        height: 20
                                        Text {
                                            x: 48
                                            anchors.verticalCenter: parent.verticalCenter
                                            width: parent.width - 48 - appOutput.width - 12
                                            text: app.modelData.name
                                            color: Theme.textSecondary
                                            font.pixelSize: Theme.fontCaption
                                            elide: Text.ElideRight
                                        }
                                        DeviceChooser {
                                            id: appOutput
                                            visible: app.modelData.playing && (Audio.outputs.length > 1 || app.modelData.output !== "")
                                            text: app.modelData.output === "" ? qsTr("Default output") : app.modelData.outputDescription
                                            onClicked: root.chooseAppDevice(app.modelData, appOutput, false)
                                        }
                                    }
                                    LevelMeter {
                                        id: appLevel
                                        audio: Audio
                                        kind: "app"
                                        name: app.modelData.key
                                        active: root.visible && soundPage.visible && app.modelData.playing
                                    }
                                    SliderRow {
                                        visible: app.modelData.playing
                                        icon: app.modelData.icon
                                        appIcon: true
                                        value: app.modelData.volume
                                        level: appLevel.level
                                        muted: app.modelData.muted
                                        onMoved: value => Audio.setAppVolume(app.modelData.key, value)
                                        onWheeled: direction => Audio.stepAppVolume(app.modelData.key, direction)
                                        onIconClicked: Audio.setAppMuted(app.modelData.key, !app.modelData.muted)
                                    }
                                    // An app that records: where its sound comes
                                    // from.
                                    Item {
                                        visible: app.modelData.recording && (Audio.inputs.length > 1 || app.modelData.input !== "")
                                        width: parent.width
                                        height: visible ? 24 : 0
                                        Icon {
                                            x: 15
                                            anchors.verticalCenter: parent.verticalCenter
                                            name: app.modelData.playing ? "audio-input-microphone" : app.modelData.icon
                                            size: 16
                                        }
                                        DeviceChooser {
                                            id: appInput
                                            anchors.right: undefined
                                            x: 40
                                            text: app.modelData.input === "" ? qsTr("Default input") : app.modelData.inputDescription
                                            onClicked: root.chooseAppDevice(app.modelData, appInput, true)
                                        }
                                    }
                                }
                            }
                            Text {
                                visible: Audio.apps.length === 0
                                width: parent.width
                                topPadding: 8
                                leftPadding: 48
                                text: qsTr("No apps are playing sound.")
                                color: Theme.textSecondary
                                font.pixelSize: Theme.fontCaption
                                wrapMode: Text.WordWrap
                            }
                        }
                    }
                    Item { width: 1; height: 4 }
                    Link {
                        text: qsTr("More volume settings")
                        target: "volume-mixer" // Settings' Volume mixer, like Windows
                    }
                }

                // ------------------------------------------------- brightness --
                Column {
                    id: brightnessPage
                    visible: root.page === "brightness"
                    x: 16
                    y: 16
                    width: parent.width - 32
                    spacing: 8

                    PageHeader { title: qsTr("Brightness") }
                    // By count: a new state every change must not recreate a
                    // slider while it is dragged.
                    Repeater {
                        model: root.brightnessOutputs.length
                        delegate: BrightnessRow {
                            required property int index
                            output: root.brightnessOutputs[index]
                            showLabel: true
                        }
                    }
                    Item { width: 1; height: 4 }
                    Link {
                        text: qsTr("More display settings")
                        target: "display"
                    }
                }

                // ------------------------------------------------ accessibility --
                Column {
                    id: accessPage
                    visible: root.page === "accessibility"
                    x: 16
                    y: 16
                    width: parent.width - 32
                    spacing: 4

                    PageHeader { title: qsTr("Accessibility") }
                    Item { width: 1; height: 4 }
                    Repeater {
                        model: [
                            { icon: "zoom-in", text: qsTr("Magnifier"), key: "magnifier" },
                            { icon: "preferences-desktop-color", text: qsTr("Color filters"), key: "colorFilter" },
                            { icon: "input-keyboard", text: qsTr("Sticky keys"), key: "stickyKeys" }
                        ]
                        delegate: ListItem {
                            id: option
                            outerRadius: Styles.quickSettings.radius // 16 inside the panel
                            outerGap: 16
                            required property var modelData
                            width: accessPage.width
                            height: 48
                            text: modelData.text
                            onClicked: Access[option.modelData.key] = !Access[option.modelData.key]
                            Icon {
                                x: 12
                                anchors.verticalCenter: parent.verticalCenter
                                name: option.modelData.icon
                                size: 18
                            }
                            Text {
                                x: 44
                                anchors.verticalCenter: parent.verticalCenter
                                text: option.modelData.text
                                color: Theme.text
                                font.pixelSize: Theme.fontBody
                            }
                            Switch {
                                anchors { right: parent.right; rightMargin: 12; verticalCenter: parent.verticalCenter }
                                showLabel: false
                                checked: Access[option.modelData.key]
                                Accessible.name: option.modelData.text
                                onToggled: Access[option.modelData.key] = checked
                            }
                        }
                    }
                    Item { width: 1; height: 8 }
                    Link {
                        text: qsTr("More accessibility settings")
                        target: "accessibility-settings"
                    }
                }
            }

            // At the bottom: battery on the left, Settings on the right.
            Rectangle {
                id: footer
                visible: root.home || root.controls
                opacity: pages.opacity // it comes back with its page
                anchors { left: parent.left; right: parent.right; bottom: parent.bottom }
                height: 48
                color: root.home || Styles.quickSettings.flatFooter ? "transparent" : Theme.footer
                bottomLeftRadius: panel.radius
                bottomRightRadius: panel.radius

                Rectangle {
                    visible: root.home
                    x: 14
                    width: parent.width - 28
                    height: 1
                    color: Theme.stroke
                }
                Button {
                    id: batteryButton
                    visible: root.systemStatus.batteryPresent
                    anchors {
                        left: parent.left; leftMargin: 6
                        right: root.home ? sessionButtons.left : settingsButton.left; rightMargin: 6
                        verticalCenter: parent.verticalCenter
                    }
                    height: 36
                    outerRadius: panel.radius
                    outerGap: 6
                    subtle: true
                    leftPadding: 10
                    rightPadding: 10
                    text: Menus.batteryText()
                    onClicked: root.openSettings("power")
                    contentItem: Row {
                        spacing: 8
                        Icon {
                            anchors.verticalCenter: parent.verticalCenter
                            name: root.systemStatus.batteryIconName
                            size: 18
                        }
                        Text {
                            anchors.verticalCenter: parent.verticalCenter
                            width: batteryButton.availableWidth - 18 - parent.spacing
                            text: batteryButton.text
                            color: Theme.text
                            font.pixelSize: Theme.fontCaption
                            wrapMode: Text.Wrap
                            maximumLineCount: 2
                            elide: Text.ElideRight
                        }
                    }
                }
                Button {
                    id: settingsButton
                    visible: root.controls
                    // 6 from the footer's edges, in the panel's corner.
                    anchors { right: parent.right; rightMargin: 6; verticalCenter: parent.verticalCenter }
                    outerRadius: panel.radius
                    outerGap: 6
                    subtle: true
                    width: 36
                    height: 36
                    icon.name: "configure"
                    icon.width: 18
                    icon.height: 18
                    Accessible.name: qsTr("Settings")
                    onClicked: root.openSettings("settings")
                }
                Row {
                    id: sessionButtons
                    visible: root.home
                    anchors { right: parent.right; rightMargin: 10; verticalCenter: parent.verticalCenter }
                    SmallButton {
                        objectName: "orbitLock"
                        icon.name: "system-lock-screen"
                        Accessible.name: qsTr("Lock")
                        onClicked: { root.close(); Shell.lock() }
                    }
                    SmallButton {
                        id: orbitPower
                        objectName: "orbitPower"
                        icon.name: "system-shutdown"
                        Accessible.name: qsTr("Power")
                        onClicked: {
                            const entries = []
                            function add(text, icon, run) {
                                entries.push({ text, icon, action: () => { root.close(); run() } })
                            }
                            if (Power.canSuspend) add(qsTr("Sleep"), "system-suspend", () => Power.suspend())
                            if (Power.canHibernate) add(qsTr("Hibernate"), "system-suspend-hibernate", () => Power.hibernate())
                            add(qsTr("Sign out"), "system-log-out", () => Shell.logout())
                            add(qsTr("Restart"), "system-reboot", () => Shell.reboot())
                            add(qsTr("Shut down"), "system-shutdown", () => Shell.powerOff())
                            const p = root.screenPoint(orbitPower, orbitPower.width, -4)
                            Menus.open(entries, p.x, p.y, { above: true, before: true, keyboard: visualFocus,
                                                          screen: root.screen ? root.screen.name : "" })
                        }
                    }
                }
            }

            // Not the expressive variant's: M3's surfaces have no edge.
            GlassEdge {
                z: 1
                cornerRadius: panel.radius
                visible: Styles.quickSettings.borderless && !Styles.quickSettings.expressive
            }
        }
    }
}
