// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

pragma ComponentBehavior: Bound

import QtQuick
import Vela.Controls

// Shared by the notification center and Orbit’s calendar page.
Column {
    id: root
    property date month: Shell.now()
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
