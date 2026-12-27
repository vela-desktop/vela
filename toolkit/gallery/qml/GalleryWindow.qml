// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound

import QtQuick
import Vela.Controls
import Vela.Gallery

AppWindow {
    id: win
    required property string current
    readonly property var labels: ({
        text: qsTr("Text and icons"),
        controls: qsTr("Control states"),
        navigation: qsTr("Navigation"),
        sheets: qsTr("Tables and trees"),
        menus: qsTr("Nested menus"),
        dialog: qsTr("Confirmation"),
        service: qsTr("Settings row"),
        feedback: qsTr("Page feedback")
    })
    readonly property var icons: ({
        text: "preferences-desktop-font", controls: "configure", navigation: "folder",
        sheets: "view-list-details", menus: "view-list-text", dialog: "dialog-question",
        service: "preferences-system", feedback: "dialog-information"
    })
    readonly property bool compact: width < 720
    readonly property bool railOnly: compact && browsing
    property bool browsing: false
    property bool sourceShown: false
    property bool light: Theme.light
    property bool expressive: Theme.expressive
    property bool motion: Theme.spatialMotion
    property bool effects: Style.animationEffects
    property bool large: false
    property bool warm: false
    property bool italian: Qt.locale().name.startsWith("it")
    property bool rtl: false
    property bool settingFailed: false
    readonly property var example: stage.item
    title: qsTr("Vela control gallery")
    width: 1080
    height: 760
    minimumWidth: 350
    minimumHeight: 370

    function apply() {
        settingFailed = !Fixtures.appearance(light, expressive, motion, effects, large, warm, italian)
    }
    function select(name: string) {
        if (inputBlocked || !Fixtures.cases.includes(name))
            return
        stage.active = false
        current = name
        browsing = false
        sourceShown = false
        stage.active = true
        focusExample()
    }
    function focusExample() {
        if (!inputBlocked && example && !railOnly && !sourceShown)
            example.start.forceActiveFocus(Qt.TabFocusReason)
    }

    // These two gallery-only shortcuts also exercise a live modal.
    Shortcut { sequence: "F7"; autoRepeat: false; onActivated: { win.large = !win.large; win.apply() } }
    Shortcut { sequence: "F8"; autoRepeat: false; onActivated: { win.italian = !win.italian; win.apply() } }
    Shortcut { sequence: "F6"; enabled: !win.inputBlocked; onActivated: win.focusExample() }
    Shortcut { sequence: "Ctrl+R"; enabled: !win.inputBlocked; autoRepeat: false; onActivated: win.select(win.current) }

    component Setting: Item {
        id: line
        required property string label
        required property string field
        width: rail.rowWidth
        height: Math.max(switcher.implicitHeight, caption.implicitHeight + 8)
        RoleText {
            id: caption
            anchors { left: parent.left; leftMargin: 10; right: switcher.left; rightMargin: 8; verticalCenter: parent.verticalCenter }
            text: line.label
        }
        PreferenceSwitch {
            id: switcher
            objectName: "setting:" + line.field
            anchors { right: parent.right; rightMargin: 12; verticalCenter: parent.verticalCenter }
            Accessible.name: line.label
            value: win[line.field]
            showLabel: false
            onActiveFocusChanged: if (activeFocus) rail.reveal(line)
            onRequested: next => {
                win[line.field] = next
                if (line.field !== "rtl")
                    win.apply()
            }
        }
        MouseArea {
            anchors { left: parent.left; top: parent.top; bottom: parent.bottom; right: switcher.left }
            onClicked: switcher.requestToggle()
        }
    }

    PageLayout {
        id: layout
        anchors.fill: parent
        LayoutMirroring.enabled: win.rtl
        LayoutMirroring.childrenInherit: true
        navigationWidth: win.compact ? (win.browsing ? width : 0) : 272
        navigation: NavigationPane {
            id: rail
            anchors.fill: parent
            inset: 14
            verticalInset: 16
            Row {
                height: 48
                spacing: 10
                leftPadding: 8
                StartIcon { anchors.verticalCenter: parent.verticalCenter }
                RoleText {
                    anchors.verticalCenter: parent.verticalCenter
                    text: Fixtures.shell ? qsTr("Shell") : qsTr("Applications")
                    role: RoleText.Subtitle
                }
            }
            Repeater {
                model: Fixtures.cases
                NavigationRow {
                    required property string modelData
                    destination: modelData
                    objectName: "case:" + destination
                    pane: rail
                    selected: win.current === destination
                    icon.name: win.icons[destination]
                    text: win.labels[destination]
                    onActivated: win.select(destination)
                }
            }
            Item { height: Theme.gap }
            Rectangle { width: rail.rowWidth; height: 1; color: Theme.divider }
            Item { height: Theme.gap }
            Setting { label: qsTr("Light colors"); field: "light" }
            Setting { label: qsTr("Expressive controls"); field: "expressive" }
            Setting { label: qsTr("Expressive motion"); field: "motion" }
            Setting { label: qsTr("Animations"); field: "effects" }
            Setting { label: qsTr("Warm accent"); field: "warm" }
            Setting { label: qsTr("Large text · F7"); field: "large" }
            Setting { label: qsTr("Italian · F8"); field: "italian" }
            Setting { label: qsTr("Right to left"); field: "rtl" }
            Button {
                width: rail.rowWidth
                visible: win.railOnly
                text: qsTr("Return to example")
                onClicked: { win.browsing = false; win.focusExample() }
            }
        }
        header: Item {
            visible: !win.railOnly
            width: parent.width
            height: Math.max(72, section.implicitHeight + 24, actions.height + 16)
            ToolButton {
                id: browse
                objectName: "navigation"
                anchors { left: parent.left; leftMargin: 10; verticalCenter: parent.verticalCenter }
                visible: win.compact
                icon.name: "application-menu"
                tooltip: qsTr("Browse examples")
                onClicked: {
                    win.browsing = true
                    rail.focusKey = win.current
                    rail.restore()
                }
            }
            RoleText {
                id: section
                anchors {
                    left: parent.left; leftMargin: browse.visible ? browse.width + 20 : 16
                    right: actions.left; rightMargin: 6; verticalCenter: parent.verticalCenter
                }
                role: win.compact ? RoleText.Subtitle : RoleText.Title
                text: win.labels[win.current]
            }
            Row {
                id: actions
                anchors { right: parent.right; rightMargin: 12; verticalCenter: parent.verticalCenter }
                spacing: 6
                ToolButton {
                    objectName: "source"
                    icon.name: win.sourceShown ? "view-preview" : "text-x-script"
                    text: win.compact ? "" : tooltip
                    tooltip: win.sourceShown ? qsTr("Example") : qsTr("Source")
                    onClicked: {
                        win.sourceShown = !win.sourceShown
                        if (!win.sourceShown) win.focusExample()
                    }
                }
                ToolButton {
                    objectName: "reset"
                    icon.name: "view-refresh"
                    text: win.compact ? "" : tooltip
                    tooltip: qsTr("Reset")
                    onClicked: win.select(win.current)
                }
            }
        }
        body: Rectangle {
            visible: !win.railOnly
            anchors.fill: parent
            color: Theme.layer
            Loader {
                id: stage
                anchors.fill: parent
                visible: !win.sourceShown
                source: Qt.resolvedUrl(Fixtures.component(win.current))
            }
            Flickable {
                anchors.fill: parent
                visible: win.sourceShown
                clip: true
                contentHeight: code.height + 36
                boundsBehavior: Flickable.StopAtBounds
                onVisibleChanged: {
                    contentY = 0
                    if (visible)
                        code.forceActiveFocus()
                }
                WheelScroll {}
                TextEdit {
                    id: code
                    objectName: "code"
                    x: 18
                    y: 18
                    width: Math.max(1, parent.width - 36)
                    text: win.sourceShown ? Fixtures.source(win.current) : ""
                    textFormat: TextEdit.PlainText
                    font.family: "monospace"
                    font.pixelSize: Theme.fontBody
                    color: Theme.text
                    readOnly: true
                    selectByMouse: true
                    wrapMode: TextEdit.Wrap
                    Accessible.name: qsTr("Example source")
                }
            }
        }
        footer: Item {
            visible: !win.railOnly
            width: parent.width
            height: result.implicitHeight + 28
            RoleText {
                id: result
                anchors { left: parent.left; right: parent.right; margins: 16; verticalCenter: parent.verticalCenter }
                role: RoleText.Label
                text: win.settingFailed ? qsTr("Couldn’t apply the test configuration.")
                    : win.sourceShown ? Fixtures.component(win.current)
                    : win.example?.actions ? qsTr("Action %1 · %2").arg(win.example.actions).arg(win.example.lastAction)
                    : qsTr("F6 focuses the example. Ctrl+R resets it.")
            }
        }
    }
}
