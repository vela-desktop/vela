// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma Singleton

import QtQuick

QtObject {
    property var preview: null
    property var snapLayout: null
    property var trayOverflow: null
    signal advancePreview()
    signal windowChosen()
    property bool previewButtonHovered: false
    property var tooltip: null
    property string panelScreen: ""
    property string startOutput: ""
    property bool notificationCenterOpen: false
    property var orbitBar: null
    readonly property bool orbitReady: !!orbitBar && orbitBar.primary && orbitBar.orbit
    readonly property real orbitNotificationLimit: orbitReady ? orbitBar.islandLimit : 0
    property real orbitNotificationWidth: 0
    readonly property string orbitOutput: orbitReady ? orbitBar.screenName : ""
    readonly property var orbitAttention: orbitReady ? orbitBar.attentionWindows : []
    property bool orbitSharingOpen: false
    signal orbitFeedback(string text, bool launching)
    signal orbitVolume(var indicator)
    property bool quickSettingsOpen: false
    property bool volumeSliderShown: false
    property bool isOpen: false
    property var entries: []
    function setTrayAnchors(screen, anchors) {}
    function targetScreen() { return null }
    function onScreen(window, screen) { return !screen || window.screen === screen }
    function placeTrayPanel(window, anchor, x, width, screen) {}
    function batteryText() { return "On battery · 80%" }
    property var placedBeside: null
    function placeBesideBar(window, center, screen, size) { placedBeside = { window: window, center: center }; return Math.max(0, center - (window.width / 2)) }
    function open(items, x, y, options) { entries = items }
    function close() { isOpen = false; entries = [] }
}
