// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick

QtObject {
    readonly property string actionId: "test.action"
    readonly property string message: "<b>Plain message</b>"
    readonly property string appName: "<i>Test only</i>"
    readonly property string appIcon: ""
    readonly property string iconName: ""
    readonly property var details: [{ key: "Test", value: "<b>Sample</b>" }]
    readonly property var identities: [
        { uid: 31, name: "One", login: "one", avatar: "" },
        { uid: 32, name: "Two", login: "two", avatar: "" }
    ]
    readonly property bool chooseIdentity: true
    readonly property int currentUid: 0
    readonly property bool capsLock: false
    readonly property string infoText: ""
    readonly property string errorText: ""
    property bool asking
    property bool checking
    property int selectedUid: 31
    property bool echo
    property string promptText
    property bool unavailable
    property bool closing
    property int responses
    property bool matched
    signal asked()
    signal retried()
    signal conversationChanged()

    function start() {
        responses = 0
        matched = false
        closing = false
        selectedUid = 31
        unavailable = false
        ask(false)
    }
    function ask(plain) {
        echo = plain
        promptText = plain ? "Visible reply" : "<b>Test code</b>"
        asking = true
        checking = false
        conversationChanged()
        asked()
    }
    function respond(answer) {
        ++responses
        matched = answer === "sample"
        checking = true
        conversationChanged()
    }
    function selectIdentity(uid) {
        selectedUid = uid
        asking = false
        checking = false
        conversationChanged()
    }
    function retry() {
        asking = false
        checking = false
        conversationChanged()
        retried()
    }
    function cancel() {
        closing = true
    }
}
