// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import Vela.Controls

// The notification center and calendar (Win+N, or a click on the clock), like
// Windows 11: past notifications on top, grouped by app, with "Do not disturb"
// and "Clear all"; the month's calendar below. Two acrylic panels at the
// bottom right.
Window {
    id: root
    visible: false
    // The panels with room for their shadow around them, cut where the
    // window meets the taskbar and the output's edge, and above on outputs
    // too short for it (docs/visual-coherence.md §6.9): the panels rest 12
    // units from both.
    readonly property real room: notificationsShadow.reach
    // In the clock's corner, wherever the taskbar is (docs/taskbar.md §11.3).
    readonly property QtObject bar: Styles.taskbar
    readonly property int edges: bar.trayCorner
    readonly property real usableHeight: Screen.height - (bar.vertical ? 0 : bar.thickness)
    width: bar.pad("left", edges, 12, room) + 360 + bar.pad("right", edges, 12, room)
    height: Math.min(room + motion.height + 12, usableHeight)
    color: "transparent"

    readonly property var history: Notifications.history
    property date month: Shell.now() // the month the calendar shows

    function open(target) {
        Menus.quickSettingsOpen = false
        // Reopened while leaving: it turns back from where it is, as it was.
        if (!motion.closing || !Menus.onScreen(root, target)) {
            Notifications.collectPopups()
            month = Shell.now()
            Menus.placeTrayPanel(root, "clock", motion.x, motion.width, target)
        }
        visible = true
        Menus.notificationCenterOpen = true
        motion.open()
        panels.forceActiveFocus()
        updateBlur()
    }
    function close() {
        if (!motion.opened) {
            return
        }
        Menus.notificationCenterOpen = false
        motion.close(!visible)
    }

    Connections {
        target: Shell
        function onNotificationCenterRequested() {
            const target = Menus.targetScreen()
            if (motion.opened && Menus.onScreen(root, target)) {
                root.close()
            } else {
                root.open(target)
            }
        }
        function onQuickSettingsRequested() { root.close() }
    }
    // The taskbar moved to another edge: the panel's place, and the origin
    // its menus open from, belong to the old one. Placed again on reopening.
    Connections {
        target: Styles.taskbar
        function onPositionChanged() { root.close() }
    }

    // Removing a display can hide the layer without a focus change.
    // Reset the toggle so one swipe reopens it on the remaining display.
    onVisibleChanged: if (!visible && motion.opened) close()
    onActiveChanged: {
        if (!active && motion.opened && !Menus.isOpen) {
            close()
        }
    }

    // The travel while the panels slide (PanelMotion.area), the two panels
    // at rest: not the shadows between them.
    function updateBlur() {
        Effects.setBlur(root, motion.moving ? [motion.visibleArea]
            : [notifications, calendar].map(p => Qt.rect(motion.x + p.x, motion.y + p.y, p.width, p.height)),
            Styles.notifications.chosen ? Styles.notifications.radius : 0) // with a style, rounded like them

    }

    ShadowRoom {
        panels: [notifications, calendar]
        onOutside: root.close()
    }

    // Both panels come 24 units from the right edge, and leave that way.
    PanelMotion {
        id: motion
        x: root.bar.pad("left", root.edges, 12, root.room)
        y: (root.edges & 1) ? 12 : root.height - 12 - height
        width: 360
        height: calendar.y + calendar.height
        // From the screen's side edge it rests against.
        offset: Qt.point((root.edges & 4) ? -24 : 24, 0)
        onClosed: root.visible = false
        onVisibleAreaChanged: root.updateBlur()
        onMovingChanged: root.updateBlur()

        Item {
            id: panels
            anchors.fill: parent
            focus: true
            Keys.onEscapePressed: root.close()

            // Each shadow stops halfway between the panels: one doesn't fall on
            // the other, which is translucent.
            Shadow {
                id: notificationsShadow
                panelMotion: motion
                target: notifications
                below: 6
            }
            Shadow {
                panelMotion: motion
                target: calendar
                above: 6
            }

            // --- notifications ---
            Rectangle {
                id: notifications
                width: parent.width
                height: Math.min(root.usableHeight - calendar.height - 60, header.height + Math.max(list.contentHeight, 64) + 24)
                radius: Styles.notifications.radius
                color: Theme.panel(root, Styles.notifications.surface)
                border.width: Styles.notifications.expressive ? 0 : 1 // M3's surfaces have no outline
                border.color: Theme.stroke

                Item {
                    id: header
                    x: 16
                    y: 10
                    width: parent.width - 32
                    height: 36 + (silencedWhileSharing.visible ? silencedWhileSharing.height + 2 : 0)
                    Text {
                        anchors.verticalCenter: headerButtons.verticalCenter
                        text: qsTr("Notifications")
                        color: Theme.text
                        font.pixelSize: Theme.fontBody
                        font.weight: Styles.notifications.expressive ? Theme.weightEmphasis : Font.DemiBold
                    }
                    // Held back by the rule, not by the user's switch
                    // (docs/screen-sharing.md §7): under the title and the
                    // buttons, all the width, so a long translation never
                    // runs under them.
                    Text {
                        id: silencedWhileSharing
                        objectName: "silencedWhileSharing"
                        y: 32
                        width: parent.width
                        visible: Notifications.automaticDoNotDisturb && !Notifications.doNotDisturb
                        text: qsTr("Silenced while your screen is shared")
                        color: Theme.textSecondary
                        font.pixelSize: Theme.fontCaption
                        wrapMode: Text.Wrap
                    }
                    Row {
                        id: headerButtons
                        anchors { right: parent.right; top: parent.top }
                        height: 36
                        spacing: 4
                        SmallButton {
                            objectName: "doNotDisturb"
                            anchors.verticalCenter: parent.verticalCenter
                            outerRadius: notifications.radius
                            outerGap: 16
                            icon.name: Notifications.doNotDisturb ? "notifications-disabled" : "notifications"
                            accent: Notifications.doNotDisturb
                            toggle: true
                            on: Notifications.doNotDisturb
                            Accessible.name: qsTr("Do not disturb")
                            onClicked: Notifications.doNotDisturb = !Notifications.doNotDisturb
                        }
                        SmallButton {
                            anchors.verticalCenter: parent.verticalCenter
                            // In the panel's corner, 16 inside it.
                            outerRadius: notifications.radius
                            outerGap: 16
                            visible: root.history.count > 0
                            tonal: Styles.notifications.expressive
                            text: qsTr("Clear all")
                            onClicked: Notifications.clearHistory()
                        }
                    }
                }

                NotificationList {
                    id: list
                    anchors { top: header.bottom; left: parent.left; right: parent.right; bottom: parent.bottom; margins: 8; topMargin: 4 }
                    model: root.history
                    onInvoked: (notificationId, key, contactId) => {
                        Notifications.invokeFromHistory(notificationId, key, root, contactId)
                        if (key === "default") {
                            root.close()
                        }
                    }
                    onDismissed: notificationId => Notifications.dismissFromHistory(notificationId)
                }
            }

            // --- calendar ---
            Rectangle {
                id: calendar
                y: notifications.height + 12
                width: parent.width
                height: calendarContent.height + 32
                radius: Styles.notifications.radius
                color: Theme.panel(root, Styles.notifications.surface)
                border.width: Styles.notifications.expressive ? 0 : 1 // M3's surfaces have no outline
                border.color: Theme.stroke

                Column {
                    id: calendarContent
                    x: 16
                    y: 16
                    width: parent.width - 32
                    spacing: 12

                    // Today, in full ("Saturday, October 4"), like Windows:
                    // again at each opening (root.month), after midnight
                    // too, and when the language changes (Qt.uiLanguage).
                    Text {
                        text: {
                            root.month
                            Qt.uiLanguage
                            const s = Qt.locale().toString(Shell.now(), Dates.fullDayMonth)
                            return s.charAt(0).toUpperCase() + s.slice(1)
                        }
                        color: Theme.text
                        font.pixelSize: Theme.fontBody
                        font.weight: Font.DemiBold
                    }

                    Item {
                        width: parent.width
                        height: 28
                        Text {
                            anchors.verticalCenter: parent.verticalCenter
                            text: {
                                Qt.uiLanguage
                                const s = Qt.locale().toString(root.month, Dates.monthYear)
                                return s.charAt(0).toUpperCase() + s.slice(1)
                            }
                            color: Theme.text
                            font.pixelSize: Theme.fontBody
                        }
                        Row {
                            anchors { right: parent.right; verticalCenter: parent.verticalCenter }
                            spacing: 4
                            SmallButton {
                                icon.name: "go-up"
                                onClicked: root.month = new Date(root.month.getFullYear(), root.month.getMonth() - 1, 1)
                            }
                            SmallButton {
                                icon.name: "go-down"
                                onClicked: root.month = new Date(root.month.getFullYear(), root.month.getMonth() + 1, 1)
                            }
                        }
                    }

                    // The grid: the week starts on Monday.
                    Grid {
                        id: days
                        objectName: "calendarDays"
                        columns: 7
                        readonly property real cell: (parent.width) / 7
                        readonly property int offset: (new Date(root.month.getFullYear(), root.month.getMonth(), 1).getDay() + 6) % 7
                        readonly property int length: new Date(root.month.getFullYear(), root.month.getMonth() + 1, 0).getDate()

                        HoverHandler { id: dayHover }
                        readonly property int hoveredDay: {
                            if (!dayHover.hovered || cell <= 0) return -1
                            const p = dayHover.point.position
                            const row = Math.floor((p.y - 28) / 36)
                            const col = Math.floor(p.x / cell)
                            if (row < 0 || row >= 6 || col < 0 || col >= 7) return -1
                            return row * 7 + (effectiveLayoutDirection === Qt.RightToLeft ? 6 - col : col)
                        }

                        Repeater {
                            // Monday first, as the grid; two letters of the
                            // language's short names ("Mo", "lu"), like
                            // Windows, unless two days would read the same
                            // (Portuguese "seg." and "sex."): then the short
                            // names whole. Again when the language changes.
                            model: {
                                Qt.uiLanguage
                                const names = [1, 2, 3, 4, 5, 6, 0].map(day => Qt.locale().dayName(day, Locale.ShortFormat))
                                const two = names.map(name => name.substring(0, 2))
                                return new Set(two).size === 7 ? two : names
                            }
                            delegate: Text {
                                required property string modelData
                                width: days.cell
                                height: 28
                                text: modelData
                                color: Theme.textSecondary
                                font.pixelSize: Theme.fontCaption
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                            }
                        }
                        Repeater {
                            model: 42
                            delegate: Text {
                                id: dayNumber
                                required property int index
                                readonly property date day: new Date(root.month.getFullYear(), root.month.getMonth(), index - days.offset + 1)
                                readonly property bool inMonth: day.getMonth() === root.month.getMonth()
                                readonly property bool today: {
                                    const now = Shell.now()
                                    return day.getFullYear() === now.getFullYear() && day.getMonth() === now.getMonth()
                                        && day.getDate() === now.getDate()
                                }
                                width: days.cell
                                height: 36
                                horizontalAlignment: Text.AlignHCenter
                                verticalAlignment: Text.AlignVCenter
                                text: day.getDate()
                                color: {
                                    const ink = today ? (Styles.notifications.expressive ? Theme.primaryText : Theme.readableOn(Theme.accent, "white"))
                                        : inMonth ? Theme.text : Theme.textSecondary
                                    return Qt.rgba(ink.r, ink.g, ink.b, ink.a * (inMonth || today ? 1 : 0.5))
                                }
                                font.pixelSize: Theme.fontCaption
                                Loader {
                                    id: highlight
                                    anchors.centerIn: parent
                                    z: -1
                                    width: 32
                                    height: 32
                                    // Each outgoing cell keeps its own fill until transparent.
                                    readonly property bool highlighted: dayNumber.today || days.hoveredDay === dayNumber.index
                                    active: false
                                    function sync() {
                                        active = highlighted || (item !== null && item.color.a > 0)
                                    }
                                    onHighlightedChanged: sync()
                                    Component.onCompleted: sync()
                                    onLoaded: item.ready = true
                                    sourceComponent: Fill {
                                        property bool ready: false
                                        onColorChanged: {
                                            if (color.a === 0 && !highlight.highlighted) Qt.callLater(highlight.sync)
                                        }
                                        radius: Styles.notifications.todayRadius
                                        color: dayNumber.today ? (Styles.notifications.expressive ? Theme.primary : Theme.accent)
                                            : ready && days.hoveredDay === dayNumber.index ? (Styles.notifications.expressive ? Theme.hoverLayer : Theme.subtleHover)
                                            : Styles.notifications.expressive ? Theme.restLayer : Theme.subtleRest
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}
