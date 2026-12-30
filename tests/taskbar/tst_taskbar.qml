// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls
import Vela.Test
import Vela.Taskbar.Test

Item {
    width: 1280
    height: 160

    Component { id: barComponent; Taskbar { visible: true; primary: true } }
    Component { id: overflowComponent; TrayOverflow {} }
    Component { id: tooltipComponent; TaskbarTooltip {} }
    Component { id: buttonComponent; TaskbarButton {} }
    Component { id: iconComponent; WindowIcon { identifier: "w-1"; name: "unknown.exe" } }

    SignalSpy { id: chosen; target: Menus; signalName: "windowChosen" }

    TestCase {
        name: "TaskbarOverflow"
        when: windowShown

        function init() {
            Tasks.clear()
            Tasks.activatedRows = []
            Tasks.launchedRows = []
            Tasks.geometries = ({})
            Tray.clear()
            Tray.activatedRow = -1
            Shell.startMenuOpen = false
            Menus.startOutput = ""
            Config.taskView = true
            Config.taskbarAlignment = "center"
            Config.clockDate = false
            Config.clockFormat = "HH:mm"
            Transfers.activeCount = 0
            Transfers.jobs = []
            Sharing.active = false
            Media.active = false
            Media.playing = false
            Menus.orbitNotificationWidth = 0
            Audio.microphoneUsers = []
            Status.batteryPresent = false
            Status.powerProfile = "balanced"
            Notifications.history.count = 0
            Shell.superHintsHidden()
            Styles.taskbar.floating = false
            Styles.taskbar.orbit = false
            Styles.taskbar.compact = false
            Styles.taskbar.buttonHeight = 40
            Relay.clear()
            Styles.taskbar.fit = false
            Styles.taskbar.edge = 0
            Styles.taskbar.margin = 0
            Styles.taskbar.sideMargin = 0
            Styles.taskbar.splitGap = 0
            Styles.taskbar.height = 48
            Styles.taskbar.position = "bottom"
            Menus.entries = []
            Menus.preview = null
            Menus.trayOverflow = null
            Menus.tooltip = null
            Config.taskbarTrayShown = []
            Tray.menuRequest = null
            Config.taskbarClickActive = "previews"
        }

        function addApps(count) {
            for (let i = Tasks.count; i < count; ++i) {
                Tasks.append({ key: "app-" + i, name: "App " + i, iconName: "application-x-executable",
                    windowIds: [], iconWindowIds: [], attention: false, attentionTitle: "", activeWindowId: "", badgeCount: "", progress: -1, windowCount: 1, windowActive: false, pinned: false, hasWindows: true, desktopId: "app-" + i + ".desktop" })
            }
        }
        function addTray(count) {
            for (let i = Tray.count; i < count; ++i)
                Tray.append({ icon: Qt.resolvedUrl("../../images/vela_splash_169.svg").toString(), title: "Tray " + i, key: "tray-" + i, attention: false, passive: false })
        }
        function showTray(count) {
            const keys = []
            for (let i = 0; i < count; ++i) keys.push("tray-" + i)
            Config.taskbarTrayShown = keys
        }
        function bar(width, primary) {
            const b = createTemporaryObject(barComponent, null, { width: width, primary: primary !== false })
            verify(b)
            tryVerify(() => b.visible && b.buttonsAreaWidth > 0)
            tryCompare(b.contentItem, "width", b.width)
            tryCompare(b.contentItem, "height", b.height)
            verify(waitForRendering(b.contentItem))
            return b
        }
        function child(b, name) {
            const item = findChild(b.contentItem, name)
            verify(item !== null, name)
            return item
        }
        function separated(b) {
            const clip = child(b, "taskbarButtonClip")
            const controls = ["taskbarClock", "taskbarTray", "transferIndicator", "screenSharing", "systemIcons", "battery", "caffeine", "microphone"]
            let left = b.width
            for (const name of controls) {
                const item = child(b, name)
                if (item.visible && item.width > 0)
                    left = Math.min(left, item.mapToItem(b.contentItem, 0, 0).x)
            }
            verify(clip.x >= 0)
            verify(clip.x + clip.width <= left, "app click targets end before all right-side controls: clip="
                + clip.x + "+" + clip.width + " controls=" + left)
        }
        function reachLast(b) {
            const apps = child(b, "taskbarApps")
            const next = child(b, "nextApps")
            const last = child(b, "taskButton-" + (Tasks.count - 1))
            const buttons = child(b, "taskbarButtons")
            tryVerify(() => Math.abs(b.buttonsX - Math.max(b.buttonsLeft,
                Math.min(b.buttonsRight - buttons.width, buttons.preferredX))) < 1)
            for (let i = 0; i < Tasks.count && next.enabled; ++i)
                mouseClick(next)
            tryVerify(() => apps.fullyVisible(last), 3000, "the last app can be reached: x=" + last.x
                + " scroll=" + apps.contentX + " maximum=" + apps.maximumX + " width=" + apps.viewportWidth)
            verify(!next.enabled)
            return last
        }
        function layouts() {
            return [
                { tag: "center" }, { tag: "left", left: true },
                { tag: "floating-center", floating: true },
                { tag: "floating-left", floating: true, left: true },
                { tag: "fitted", floating: true, fit: true },
                { tag: "split", floating: true, fit: true, split: 8 },
                { tag: "edge-center", floating: true, fit: true, edge: 1 },
                { tag: "edge-left", floating: true, fit: true, edge: 2 }
            ]
        }
        function configure(data) {
            Config.taskbarAlignment = data.left ? "left" : "center"
            Styles.taskbar.floating = !!data.floating
            Styles.taskbar.fit = !!data.fit
            Styles.taskbar.edge = data.edge || 0
            Styles.taskbar.splitGap = data.split || 0
            Styles.taskbar.margin = data.floating ? 10 : 0
            Styles.taskbar.sideMargin = data.floating ? 100 : 0
            Styles.taskbar.height = data.floating ? 68 : 48
        }

        // A preview already visible must ask again for its own icon, without
        // the next window's update changing its source or recreating it.
        function test_window_icon_updates() {
            const icon = createTemporaryObject(iconComponent, null)
            verify(icon)
            const before = icon.source.toString()
            verify(before.startsWith("image://windowicon/"))
            WindowIcons.publish("w-2", "folder")
            compare(icon.source.toString(), before)
            WindowIcons.publish("w-1", "folder")
            const first = icon.source.toString()
            verify(first !== before)
            WindowIcons.publish("w-1", "video-display")
            verify(icon.source.toString() !== first)
            WindowIcons.publish("w-1", "")
            compare(icon.source.toString(), before)
            WindowIcons.publish("w-2", "")
        }

        // Super's numbers never cover the open-app indicator, on any edge;
        // a vertical clock's badge sits above the time, inside the bar.
        function test_numbers_and_badge_stay_clear_data() {
            return [{ tag: "bottom" }, { tag: "top" }, { tag: "left" }, { tag: "right" }]
        }
        function test_numbers_and_badge_stay_clear(data) {
            addApps(1)
            Tasks.setProperty(0, "windowActive", true)
            Notifications.history.count = 3
            Styles.taskbar.position = data.tag
            const vertical = Styles.taskbar.vertical
            const b = createTemporaryObject(barComponent, null, { width: vertical ? 56 : 1200, height: vertical ? 700 : 48 })
            verify(b)
            tryVerify(() => b.visible)
            const button = child(b, "taskButton-0")
            Shell.primaryScreen = b.screenName
            Shell.superHeld()
            const number = findChild(button, "shortcutNumber")
            const indicator = findChild(button, "indicator")
            tryCompare(indicator, "opacity", 1)
            const overlap = (a, c) => a.x < c.x + c.width && c.x < a.x + a.width && a.y < c.y + c.height && c.y < a.y + a.height
            verify(number.visible)
            verify(!overlap(number, indicator), JSON.stringify([number.x, number.y, indicator.x, indicator.y, indicator.width, indicator.height]))
            Shell.superHintsHidden()
            if (vertical) {
                const time = child(b, "taskbarTime")
                const clockItem = child(b, "taskbarClock")
                const badge = child(b, "clockBadge")
                tryVerify(() => clockItem.width > 0)
                verify(badge && badge.visible)
                verify(badge.x >= 0 && badge.x + badge.width <= clockItem.width,
                       JSON.stringify(["the badge inside the column", badge.x, badge.width, clockItem.width]))
                const t = time.mapToItem(clockItem, 0, 0)
                verify(badge.y + badge.height <= t.y, "the badge above the time")
            }
        }

        // Super's number and the count never cover each other: side by side
        // when the button has room, the number in the count's place when not.
        function test_number_and_count_on_small_buttons_data() {
            const rows = []
            for (const edge of ["bottom", "top", "left", "right"]) {
                rows.push({ tag: edge + " small", edge: edge, size: 24, apart: false })
                rows.push({ tag: edge + " default", edge: edge, size: 44, apart: true })
            }
            return rows
        }
        function test_number_and_count_on_small_buttons(data) {
            Styles.taskbar.position = data.edge
            const button = createTemporaryObject(buttonComponent, null,
                { width: data.size, height: data.size, countBadge: "3", shortcutNumber: "1" })
            verify(button)
            const number = findChild(button, "shortcutNumber")
            const count = findChild(button, "countBadge")
            const overlap = (a, c) => a.x < c.x + c.width && c.x < a.x + a.width && a.y < c.y + c.height && c.y < a.y + a.height
            verify(number.visible)
            compare(count.visible, data.apart)
            if (data.apart) {
                verify(!overlap(number, count), JSON.stringify([number.x, number.y, count.x, count.y]))
            } else {
                compare(number.x + number.width, count.x + count.width)
                compare(number.y, count.y)
            }
            verify(number.x >= 0 && number.x + number.width <= button.width)
            verify(number.y >= 0 && number.y + number.height <= button.height)
            // Super let go: the count is back.
            button.shortcutNumber = ""
            verify(count.visible)
        }

        function test_orbit_after_starting_on_a_side_data() {
            return [{ tag: "left" }, { tag: "right" }]
        }
        function test_orbit_after_starting_on_a_side(data) {
            const style = Styles.taskbar
            style.position = data.tag
            Config.clockDate = true
            addApps(5)
            addTray(3)
            showTray(2)
            const b = createTemporaryObject(barComponent, null, { width: 56, height: 900, primary: true })
            verify(b)
            tryVerify(() => b.visible)
            const clock = child(b, "taskbarClock")
            const icons = child(b, "systemIcons")
            const tray = child(b, "taskbarTray")
            const caffeine = child(b, "caffeine")
            for (let round = 0; round < 2; ++round) {
                tryCompare(clock, "width", 56)
                tryCompare(b.contentItem, "height", 900)
                style.orbit = style.floating = style.fit = true
                style.edge = 2
                style.margin = 12
                style.buttonHeight = 32
                style.height = 64
                style.position = "top"
                b.width = 1440
                b.height = 64
                tryVerify(() => b.orbit && b.contentItem.width === 1440)
                tryCompare(b.contentItem, "height", 64)
                tryVerify(() => Math.abs(clock.x + clock.width / 2 - b.width / 2) <= 1)
                verify(clock.width > 100)
                verify(icons.width > 32)
                compare(caffeine.width, 32)
                verify(tray.x > clock.x + clock.width)
                verify(icons.x + icons.width <= b.width - 22)
                separated(b)
                style.orbit = style.floating = style.fit = false
                style.margin = style.edge = 0
                style.height = 48
                style.buttonHeight = 40
                style.position = data.tag
                b.width = 56
                b.height = 900
                tryCompare(b.contentItem, "width", 56)
                tryCompare(icons, "width", 56)
                verify(icons.y + icons.height <= clock.y)
            }
        }

        function test_orbit_primary_switch() {
            const style = Styles.taskbar
            style.position = "top"
            style.orbit = style.floating = style.fit = true
            style.edge = 2
            style.margin = 12
            style.height = 64
            const first = bar(1440)
            const second = bar(1200, false)
            compare(Menus.orbitBar, first)
            // Either output can report its new role first.
            second.primary = true
            first.primary = false
            compare(Menus.orbitBar, second)
            compare(Menus.orbitNotificationLimit, second.islandLimit)
            Menus.orbitFeedback("Finished", false)
            compare(child(first, "orbitActivity").activity, "")
            compare(child(second, "orbitActivity").activity, "done")
            second.primary = false
            verify(!Menus.orbitReady)
            first.primary = true
            compare(Menus.orbitBar, first)
            compare(Menus.orbitNotificationLimit, first.islandLimit)
        }

        function test_orbit_concurrent_activities() {
            const style = Styles.taskbar
            style.position = "top"
            style.orbit = style.floating = style.fit = true
            style.edge = 2
            style.margin = 12
            style.height = 64
            addApps(2)
            const b = bar(1440)
            const center = child(b, "orbitActivity")
            const time = child(b, "orbitTrayClock")
            const right = child(b, "orbitRightActivity")
            const left = child(b, "orbitLeftActivity")
            compare(center.activity, "")
            verify(!time.visible)
            Media.active = true
            tryCompare(center, "activity", "music")
            tryVerify(() => time.visible)
            mouseClick(child(b, "orbitPlayPause"))
            tryVerify(() => Media.playing)
            Transfers.jobs = [{ title: "Copy", done: 2, total: 5, finished: false }]
            Transfers.activeCount = 1
            tryCompare(center, "activity", "transfer")
            compare(center.progress, 40)
            tryCompare(right, "kind", "music")
            Sharing.active = true
            tryCompare(center, "activity", "sharing")
            tryCompare(right, "kind", "transfer")
            tryCompare(left, "kind", "music")
            Menus.orbitSharingOpen = true
            tryCompare(center, "activity", "")
            compare(right.kind, "transfer")
            compare(left.kind, "music")
            Menus.orbitSharingOpen = false
            Tasks.setProperty(0, "attentionTitle", "Build complete")
            Tasks.setProperty(0, "attention", true)
            tryCompare(center, "activity", "attention")
            compare(center.urgentTitle, "Build complete")
            Tasks.setProperty(0, "attention", false)
            Menus.orbitNotificationWidth = 430
            tryCompare(center, "activity", "")
            verify(time.visible)
            tryCompare(right, "kind", "sharing")
            Menus.orbitNotificationWidth = 0
            tryCompare(center, "activity", "sharing")
            Apps.launchStarted("Test")
            tryCompare(center, "activity", "launch")
            Menus.orbitVolume({ volume: 0.6, muted: false, microphone: false, app: null })
            tryCompare(center, "activity", "volume")
            Menus.orbitVolume(null)
            Menus.orbitFeedback("Finished", false)
            tryCompare(center, "activity", "done")
            tryCompare(center, "activity", "sharing")
            Sharing.active = false
            Transfers.activeCount = 0
            Media.active = false
            tryCompare(center, "activity", "")
            verify(!time.visible)
        }

        function test_orbit_islands_data() {
            return [{ tag: "standard", compact: false }, { tag: "compact", compact: true }]
        }
        function test_orbit_islands(data) {
            const style = Styles.taskbar
            style.position = data.compact ? "bottom" : "top"
            style.orbit = true
            style.compact = data.compact
            style.height = data.compact ? 44 : 64
            style.floating = true
            style.fit = true
            style.edge = 2
            style.margin = data.compact ? 4 : 12
            style.buttonHeight = 32
            Config.clockDate = true
            addApps(8)
            addTray(20)
            showTray(20)
            const b = bar(960)
            verify(b.orbit)
            const clock = child(b, "taskbarClock")
            const app = child(b, "orbitActiveApp")
            const strip = child(b, "taskbarApps")
            const tray = child(b, "taskbarTray")
            verify(!strip.visible)
            verify(child(b, "orbitDate").visible)
            verify(Math.abs(clock.x + clock.width / 2 - b.width / 2) <= 1)
            Tasks.setProperty(2, "windowActive", true)
            tryCompare(app, "text", "App 2")
            Tasks.setProperty(2, "windowActive", false)
            Tasks.setProperty(6, "windowActive", true)
            tryCompare(app, "text", "App 6")
            verify(Relay.holdText("private text"))
            const satellite = child(b, "orbitSatellite")
            tryVerify(() => satellite.visible)
            compare(satellite.height, style.height - 2 * style.margin)
            compare(satellite.mapToItem(b.contentItem, 0, 0).y, style.margin)
            verify(satellite.mapToItem(b.contentItem, satellite.width, 0).x < tray.x)
            mouseClick(satellite)
            tryCompare(Shell, "startMenuOpen", true)
            mouseClick(satellite, 20, 20, Qt.RightButton)
            tryVerify(() => Menus.entries.length > 0)
            Menus.entries[Menus.entries.length - 1].action()
            tryVerify(() => !satellite.visible)
            verify(Relay.holdText("another item"))
            Shell.superHeld()
            tryVerify(() => !b.orbit && strip.visible)
            verify(satellite.mapToItem(b.contentItem, satellite.width, 0).x < clock.x)
            Shell.superReleased()
            tryVerify(() => b.orbit && !strip.visible)
            b.width = 600
            tryVerify(() => !b.orbit && strip.visible)
            verify(satellite.mapToItem(b.contentItem, satellite.width, 0).x < clock.x)
            b.width = 1280
            tryVerify(() => b.orbit && !strip.visible)
        }

        // A vertical bar gives AM/PM a line of its own, still on a 12-hour
        // clock, in the format's own case (Shell.now(): 23:59:59).
        function test_vertical_clock_keeps_twelve_hours_data() {
            return [{ tag: "upper", format: "h:mm AP", time: "11:59", meridiem: "PM" },
                    { tag: "lower", format: "h:mm ap", time: "11:59", meridiem: "pm" },
                    { tag: "24-hour", format: "HH:mm", time: "23:59", meridiem: "" }]
        }
        function test_vertical_clock_keeps_twelve_hours(data) {
            Config.clockFormat = data.format
            Styles.taskbar.position = "left"
            const b = createTemporaryObject(barComponent, null, { width: 56, height: 700 })
            verify(b)
            tryVerify(() => b.visible)
            const time = child(b, "taskbarTime")
            compare(time.text, data.time)
            const lines = time.parent.children.filter(c => c.visible && c.text !== undefined).map(c => c.text)
            compare(lines.indexOf(data.meridiem) > 0, data.meridiem !== "", JSON.stringify(lines))
        }

        // The battery sits between the system icons and the clock on every
        // edge and style, and takes no room without one.
        function test_battery_button_data() {
            return layouts().concat([{ tag: "top", position: "top" }, { tag: "side left", position: "left" },
                                     { tag: "side right", position: "right" }])
        }
        function test_battery_button(data) {
            configure(data)
            Styles.taskbar.position = data.position || "bottom"
            const vertical = Styles.taskbar.vertical
            const b = createTemporaryObject(barComponent, null, { width: vertical ? 56 : 1200, height: vertical ? 700 : 48, primary: true })
            verify(b)
            tryVerify(() => b.visible)
            tryCompare(b.contentItem, "width", b.width)
            tryCompare(b.contentItem, "height", b.height)
            Shell.primaryScreen = b.screenName
            const battery = child(b, "battery"), icons = child(b, "systemIcons"), clock = child(b, "taskbarClock")
            const start = item => item.mapToItem(b.contentItem, 0, 0)[vertical ? "y" : "x"]
            const size = item => vertical ? item.height : item.width
            const reserved = () => vertical ? b.fixedTrayHeight : b.fixedTrayWidth
            verify(!battery.visible)
            compare(size(battery), 0)
            tryVerify(() => Math.abs(start(icons) + size(icons) + 2 - start(clock)) < 1)
            const before = reserved()
            Status.batteryPresent = true
            tryVerify(() => battery.visible)
            compare(size(battery), 32)
            compare(reserved(), before + 32)
            tryVerify(() => Math.abs(start(icons) + size(icons) - start(battery)) < 1)
            tryVerify(() => Math.abs(start(battery) + 34 - start(clock)) < 1)
            for (const button of [Qt.LeftButton, Qt.RightButton]) {
                Menus.entries = []
                mouseClick(battery, battery.width / 2, battery.height / 2, button)
                compare(Menus.entries[0].header, "On battery · 80%")
                compare(Menus.entries.filter(e => e.radio).map(e => e.checked), [false, true, false])
            }
            Menus.entries.find(e => e.radio && !e.checked).action()
            compare(Status.powerProfile, "power-saver")
        }

        function test_crowded_layout_data() { return layouts() }
        function test_crowded_layout(data) {
            configure(data)
            Config.clockFormat = "h:mm:ss AP"
            addApps(24)
            addTray(3)
            Transfers.jobs = [{ finished: false, total: 100, done: 40 }]
            Transfers.activeCount = 1
            Status.batteryPresent = true
            const b = bar(900)
            const apps = child(b, "taskbarApps")
            tryVerify(() => apps.overflowing)
            separated(b)
            const last = reachLast(b)
            mouseClick(last)
            compare(Tasks.activatedRows[0], 23)
            mouseClick(last, last.width / 2, last.height / 2, Qt.MiddleButton)
            compare(Tasks.launchedRows[0], 23)
            mouseClick(last, last.width / 2, last.height / 2, Qt.RightButton)
            verify(Menus.entries.some(e => e.text === "Close window"), "hidden apps keep their jump lists")
            const previous = child(b, "previousApps")
            while (previous.enabled)
                mouseClick(previous)
            compare(apps.contentX, 0)
            separated(b)
        }

        // Task View and Snap Assist close for it.
        function test_says_when_a_window_or_an_app_is_chosen() {
            addApps(2)
            const b = bar(1280)
            chosen.clear()
            const task = child(b, "taskButton-0")
            mouseClick(task)
            compare(chosen.count, 1)
            mouseClick(task, task.width / 2, task.height / 2, Qt.RightButton)
            const launch = Menus.entries.find(e => e.key === "taskbar.launch")
            compare(chosen.count, 1)
            launch.action()
            compare(Apps.launchedIds, ["app-0.desktop"])
            compare(chosen.count, 2)
            for (const [action, minimized, count] of [["minimize", false, 2], ["maximize", false, 2], ["close", false, 2],
                    ["restore", false, 2], ["restore", true, 3], ["move", false, 4], ["resize", false, 5]]) {
                Tasks.minimized = minimized
                b.windowActionByKey("app-0", action)
                compare(chosen.count, count, action)
            }
            Tasks.minimized = false
            compare(Tasks.windowActions.length, 7)
        }

        function test_changes_in_clock_tray_and_indicators_data() { return layouts() }
        function test_changes_in_clock_tray_and_indicators(data) {
            configure(data)
            addApps(20)
            const b = bar(1000)
            const apps = child(b, "taskbarApps")
            tryVerify(() => apps.width > 0)
            const initialWidth = apps.width
            reachLast(b)
            Config.clockFormat = "h:mm:ss AP"
            addTray(4)
            Transfers.activeCount = 1
            Transfers.jobs = [{ finished: false, total: 100, done: 40 }]
            Sharing.active = true
            Audio.microphoneUsers = [{ name: "Recorder" }]
            Notifications.history.count = 3
            tryVerify(() => apps.width < initialWidth)
            separated(b)
            reachLast(b)
            Config.taskView = false
            b.width = 1400
            Tray.clear()
            Transfers.activeCount = 0
            Sharing.active = false
            Audio.microphoneUsers = []
            tryVerify(() => !apps.overflowing)
            tryCompare(apps, "contentX", 0)
            verify(!child(b, "nextApps").visible)
            verify(!child(b, "previousApps").visible)
            separated(b)
        }

        function test_active_app_is_revealed_and_minimize_targets_stay_in_the_strip() {
            addApps(30)
            const b = bar(800)
            const apps = child(b, "taskbarApps")
            tryVerify(() => apps.overflowing)
            Tasks.setProperty(29, "windowActive", true)
            const last = child(b, "taskButton-29")
            tryVerify(() => apps.fullyVisible(last))
            for (const rect of Object.values(Tasks.geometries)) {
                verify(rect.width > 0)
                verify(rect.x >= b.buttonsLeft)
                verify(rect.x + rect.width <= b.buttonsRight)
            }
            Tasks.setProperty(29, "windowActive", false)
            Tasks.setProperty(0, "windowActive", true)
            tryCompare(apps, "contentX", 0)
        }

        function test_navigation_has_keyboard_and_accessible_names() {
            addApps(30)
            const b = bar(800)
            const apps = child(b, "taskbarApps")
            const next = child(b, "nextApps")
            tryVerify(() => next.enabled)
            const state = AccessibleProbe.state(next)
            compare(state.role, Accessible.Button)
            compare(state.name, "Next apps")
            const before = apps.contentX
            next.forceActiveFocus(Qt.TabFocusReason)
            keyClick(Qt.Key_Space)
            verify(apps.contentX > before)
            const previous = child(b, "previousApps")
            compare(AccessibleProbe.state(previous).name, "Previous apps")
            previous.forceActiveFocus(Qt.TabFocusReason)
            keyClick(Qt.Key_Space)
            compare(apps.contentX, 0)
        }

        function test_uncrowded_bar_keeps_its_alignment_and_start_does_not_scroll() {
            addApps(3)
            const b = bar(1280)
            const buttons = child(b, "taskbarButtons")
            const apps = child(b, "taskbarApps")
            tryVerify(() => buttons.width > 0)
            tryVerify(() => Math.abs(b.buttonsX - Math.round((b.width - buttons.width) / 2)) < 1)
            verify(!apps.overflowing)
            addApps(30)
            tryVerify(() => apps.overflowing)
            const start = child(b, "startButton")
            tryVerify(() => b.buttonsX <= b.buttonsRight - buttons.width + 1)
            const x = start.mapToItem(b.contentItem, 0, 0).x
            reachLast(b)
            compare(start.mapToItem(b.contentItem, 0, 0).x, x)
            mouseClick(start)
            verify(Shell.startMenuOpen)
        }

        function test_start_is_active_only_on_the_display_showing_it() {
            const b = bar(1280)
            const start = child(b, "startButton")
            Menus.startOutput = b.screenName
            verify(!start.active)
            Shell.startMenuOpen = true
            verify(start.active)
            Menus.startOutput = b.screenName + "-other"
            verify(!start.active)
            Menus.startOutput = b.screenName
            verify(start.active)
            Shell.startMenuOpen = false
            verify(!start.active)
        }

        function tap(item) {
            const finger = touchEvent(item)
            finger.press(0, item, item.width / 2, item.height / 2).commit()
            finger.release(0, item, item.width / 2, item.height / 2).commit()
            wait(25)
        }

        function test_tap_always_previews_a_group() {
            addApps(2)
            Tasks.setProperty(0, "windowCount", 2)
            const b = bar(1280)
            const first = child(b, "taskButton-0")
            for (const [active, attention, click] of [[false, false, "previews"], [true, false, "previews"],
                                                       [true, false, "next"], [false, true, "next"]]) {
                Tasks.setProperty(0, "windowActive", active)
                Tasks.setProperty(0, "attention", attention)
                Config.taskbarClickActive = click
                tap(first)
                verify(Menus.preview && Menus.preview.latched && Menus.preview.touch)
                compare(Menus.preview.button, first)
                compare(Menus.preview.screen, b.screenName)
                tap(first)
                compare(Menus.preview, null)
                compare(Tasks.activatedRows.length, 0)
            }
            tap(child(b, "taskButton-1"))
            compare(Tasks.activatedRows, [1])
        }

        function test_holding_a_task_opens_the_menu_on_release() {
            addApps(2)
            const b = bar(1280)
            const task = child(b, "taskButton-0")
            const finger = touchEvent(task)
            finger.press(0, task, 18, 18).commit()
            wait(620)
            compare(Menus.entries.length, 0)
            compare(Menus.preview, null)
            compare(Menus.tooltip, null)
            finger.release(0, task, 18, 18).commit()
            verify(Menus.entries.some(e => e.key === "taskbar.launch"))
            compare(Tasks.activatedRows.length, 0)
            wait(530)
            compare(Menus.preview, null)
            compare(Menus.tooltip, null)
            Menus.entries = []
            mouseMove(task, 18, 18)
            tryVerify(() => Menus.preview && Menus.preview.button === task)
            verify(!Menus.preview.latched)
            mouseMove(task, -10, 18)
            tryCompare(task, "hovered", false)
        }

        function test_mouse_returns_to_an_indicator_after_touch() {
            Sharing.active = true
            const b = bar(1000)
            const sharing = child(b, "screenSharing")
            tap(sharing)
            Menus.entries = []
            wait(550)
            compare(Menus.tooltip, null)
            mouseMove(sharing, sharing.width / 2, sharing.height / 2)
            tryVerify(() => Menus.tooltip && Menus.tooltip.owner === "screenSharing")
            mouseMove(sharing, -10, 10)
            tryCompare(Menus, "tooltip", null)
        }

        function test_touching_the_battery_shows_only_the_menu_on_release() {
            Status.batteryPresent = true
            const b = bar(1000)
            const battery = child(b, "battery")
            const finger = touchEvent(battery)
            finger.press(0, battery, 16, 16).commit()
            wait(600)
            compare(Menus.tooltip, null)
            compare(Menus.entries.length, 0)
            finger.release(0, battery, 16, 16).commit()
            compare(Menus.entries[0].header, "On battery · 80%")
            mouseMove(battery, 16, 16)
            tryVerify(() => Menus.tooltip && Menus.tooltip.owner === "battery")
            mouseMove(battery, -10, 10)
            tryCompare(Menus, "tooltip", null)
        }

        function test_dragging_away_suppresses_previews_and_tooltips() {
            addApps(1)
            Sharing.active = true
            const b = bar(1000)
            for (const name of ["taskButton-0", "screenSharing"]) {
                const item = child(b, name)
                mouseMove(item, 10, 10)
                mousePress(item, 10, 10)
                mouseMove(item, 10, -40, -1, Qt.LeftButton)
                wait(600)
                compare(Menus.preview, null)
                compare(Menus.tooltip, null)
                mouseRelease(item, 10, -40)
                wait(600)
                compare(Menus.preview, null)
                compare(Menus.tooltip, null)
            }
        }

        function test_holding_an_empty_part_and_the_clock() {
            const b = bar(1280)
            const finger = touchEvent(b.contentItem)
            finger.press(0, b.contentItem, 160, 20).commit()
            wait(600)
            finger.release(0, b.contentItem, 160, 20).commit()
            verify(Menus.entries.some(e => e.icon === "configure"))
            Menus.entries = []
            const clock = child(b, "taskbarClock")
            finger.press(0, clock, 20, 20).commit()
            wait(600)
            finger.release(0, clock, 20, 20).commit()
            verify(Menus.entries.some(e => e.icon === "clock"))
            Menus.entries = []
            const start = child(b, "startButton")
            finger.press(0, start, 20, 20).commit()
            wait(600)
            finger.release(0, start, 20, 20).commit()
            verify(Menus.entries.some(e => e.key === "winx.system"))
            verify(!Shell.startMenuOpen)
        }

        function test_multiwindow_click_and_shortcuts() {
            addApps(16)
            Tasks.setProperty(0, "windowCount", 2)
            Tasks.setProperty(0, "windowActive", true)
            const b = bar(800)
            const first = child(b, "taskButton-0")
            mouseClick(first, 18, 18, Qt.BackButton)
            compare(Menus.preview, null)
            compare(Tasks.activatedRows, [])
            mouseClick(first)
            verify(Menus.preview.latched)
            compare(Menus.preview.button, first)
            mouseClick(first)
            compare(Menus.preview, null)
            compare(Tasks.activatedRows.length, 0)
            Config.taskbarClickActive = "next"
            mouseClick(first)
            compare(Tasks.activatedRows, [0])

            Shell.primaryScreen = b.screenName
            Shell.superHeld()
            compare(first.shortcutNumber, "1")
            compare(child(b, "taskButton-9").shortcutNumber, "0")
            compare(child(b, "taskButton-10").shortcutNumber, "")
            Shell.superHintsHidden()
            compare(first.shortcutNumber, "")
            Shell.taskbarAppRequested(9, "new", b.screenName)
            compare(Tasks.launchedRows, [9])
        }

        // After a round of edges the row is laid out as before: the time to
        // the right, the drawer's button in the bar's middle (the real
        // shell's round trip is TaskbarEdges in test_shell.py).
        function test_back_on_a_row_after_other_edges() {
            Config.clockDate = true
            addTray(2)
            showTray(1)
            const b = bar(1200)
            const time = child(b, "taskbarTime")
            const button = child(b, "trayOverflowButton")
            const check = () => {
                compare(time.x + time.width, time.parent.width)
                const middle = button.mapToItem(b.contentItem, 0, button.height / 2).y
                compare(middle, b.height / 2)
            }
            check()
            for (const edge of ["left", "right", "top", "bottom"]) {
                Styles.taskbar.position = edge
                b.height = Styles.taskbar.vertical ? 700 : 48
                b.width = Styles.taskbar.vertical ? 56 : 1200
                verify(waitForRendering(b.contentItem))
            }
            tryCompare(time.parent, "width", time.parent.implicitWidth)
            check()
        }

        // Super+N on the app in front with one window: minimized, as a click
        // (docs/taskbar.md §7.3); with several, the previews instead.
        function test_super_number_toggles_the_app_in_front() {
            addApps(2)
            Tasks.setProperty(0, "windowActive", true)
            Tasks.setProperty(1, "windowActive", true)
            Tasks.setProperty(1, "windowCount", 2)
            const b = bar(900)
            Shell.primaryScreen = b.screenName
            Shell.taskbarAppRequested(0, "activate", b.screenName)
            compare(Tasks.activatedRows, [0])
            Shell.taskbarAppRequested(1, "activate", b.screenName)
            compare(Tasks.activatedRows, [0])
            verify(Menus.preview && Menus.preview.cycling)
        }

        function test_failed_cycle_send_discards_the_previous_choice() {
            addApps(1)
            Tasks.setProperty(0, "windowCount", 2)
            const b = bar(900)
            Shell.primaryScreen = b.screenName
            const task = child(b, "taskButton-0")
            task.recordCycleChoice("first", true)
            compare(task.pendingCycleWindow, "first")
            task.recordCycleChoice("second", false)
            Shell.taskbarAppRequested(0, "activate", b.screenName)
            compare(Tasks.activatedRows, [0])
            compare(Menus.preview, null)
        }

        function test_unconfirmed_cycle_choice_only_affects_immediate_reopens() {
            addApps(1)
            Tasks.setProperty(0, "windowCount", 2)
            const b = bar(900)
            Shell.primaryScreen = b.screenName
            const task = child(b, "taskButton-0")
            task.recordCycleChoice("second", true)
            Shell.taskbarAppRequested(0, "activate", b.screenName)
            compare(Menus.preview.startingWindow, "second")
            Menus.preview = null
            // The compositor got the command but never granted focus.
            tryCompare(task, "pendingCycleWindow", "", 1500)
            Shell.taskbarAppRequested(0, "activate", b.screenName)
            compare(Tasks.activatedRows, [0])
            compare(Menus.preview, null)
        }

        function test_attention_and_badge_roles() {
            addApps(1)
            Tasks.setProperty(0, "attention", true)
            Tasks.setProperty(0, "badgeCount", "99+")
            Tasks.setProperty(0, "progress", 0.4)
            Notifications.silenced = true
            const b = bar(1000)
            const task = child(b, "taskButton-0")
            verify(task.needsAttention)
            verify(task.attentionLit)
            verify(!task.flashAttention)
            compare(task.countBadge, "99+")
            compare(task.progressValue, 0.4)
            Tasks.setProperty(0, "attention", false)
            tryCompare(task, "needsAttention", false)
            Notifications.silenced = false
        }

        function test_oversized_tray_keeps_room_for_an_app() {
            addApps(24)
            addTray(40)
            showTray(40)
            const b = bar(800)
            const apps = child(b, "taskbarApps")
            verify(apps.viewportWidth >= Styles.taskbar.buttonWidth)
            verify(b.hiddenTrayIcons.length > 0)
            separated(b)
            reachLast(b)
            mouseClick(child(b, "trayOverflowButton"))
            compare(Menus.trayOverflow.bar, b)
        }

        function test_hidden_tray_icon_activates_before_the_panel_closes() {
            addTray(1)
            const b = bar(1000)
            const overflow = createTemporaryObject(overflowComponent, null)
            mouseClick(child(b, "trayOverflowButton"))
            tryVerify(() => overflow.visible)
            mouseClick(child(overflow, "trayOverflowIcon-0"))
            compare(Tray.activatedRow, 0)
            tryCompare(overflow, "visible", false)
        }

        // On every edge: 8 from the taskbar for its own items, 8 past the
        // drawer for the drawer's, and on the screen past a drawer as tall.
        function test_tooltip_rests_past_the_drawer_data() {
            return ["bottom", "top", "left", "right"].map(edge => ({ tag: edge }))
        }
        function test_tooltip_rests_past_the_drawer(data) {
            Styles.taskbar.position = data.tag
            const vertical = Styles.taskbar.vertical
            addTray(6)
            showTray(1)
            const b = createTemporaryObject(barComponent, null,
                vertical ? { width: 56, height: 700 } : { width: 1000 })
            verify(b)
            tryVerify(() => b.visible && b.hiddenTrayIcons.length === 5)
            const overflow = createTemporaryObject(overflowComponent, null)
            const tooltip = createTemporaryObject(tooltipComponent, null)
            Menus.trayOverflow = { bar: b, center: 300, screen: b.screen.name }
            tryVerify(() => overflow.visible)
            const icon = child(overflow, "trayOverflowIcon-0")
            const panel = findChild(tooltip, "tooltip")
            verify(panel)
            // From the window's edge at the bar to the tooltip; the window has
            // a whole size, a line of text need not.
            const gap = () => {
                const p = panel.mapToItem(null, 0, 0)
                return data.tag === "bottom" ? tooltip.height - p.y - panel.height : data.tag === "top" ? p.y
                    : data.tag === "left" ? p.x : tooltip.width - p.x - panel.width
            }
            Menus.tooltip = { owner: b, text: "Task view", center: 300, screen: b.screen.name }
            tryVerify(() => tooltip.visible)
            fuzzyCompare(gap(), 8, 1)
            Menus.tooltip = null
            tryCompare(tooltip, "visible", false)
            // Five icons, two rows: 172x84, 12 from the bar.
            compare(icon.tooltipBeyond, 12 + (vertical ? 172 : 84))
            Menus.tooltip = { owner: icon, text: "Tray", center: 300, screen: b.screen.name, beyond: icon.tooltipBeyond }
            tryVerify(() => tooltip.visible)
            fuzzyCompare(gap(), icon.tooltipBeyond + 8, 1)
            Menus.tooltip = { owner: b, text: "Far", center: 300, screen: b.screen.name, beyond: 100000 }
            const room = vertical ? tooltip.screen.width : tooltip.screen.height
            verify(gap() + (vertical ? panel.width : panel.height) + Styles.taskbar.thickness <= room)
            Menus.tooltip = null
            Menus.trayOverflow = null
            tryCompare(overflow, "visible", false)
        }

        function test_tray_icons_chosen_one_by_one() {
            addTray(7)
            Tray.setProperty(1, "passive", true)
            Tray.setProperty(6, "attention", true)
            // Chosen in their own order; a passive one waits in the drawer,
            // one asking for attention comes out after them; an app not
            // running keeps its key.
            Config.taskbarTrayShown = ["tray-2", "gone", "tray-1", "tray-0"]
            const b = bar(1000)
            compare(b.trayIcons.shown.map(item => item.row), [2, 0, 6])
            compare(b.hiddenTrayIcons.map(item => item.row), [1, 3, 4, 5])
            Config.taskbarTrayShown = []
            tryCompare(b.hiddenTrayIcons, "length", 6)
            compare(b.trayIcons.shown.map(item => item.row), [6])
            // New icons go in the drawer.
            addTray(8)
            tryCompare(b.hiddenTrayIcons, "length", 7)
        }

        function test_tray_icon_dragged_into_and_out_of_the_drawer() {
            addTray(3)
            Config.taskbarTrayShown = ["gone", "tray-0", "tray-1"]
            const b = bar(1000)
            tryCompare(b.trayIcons.shown, "length", 2)
            const first = child(b, "trayIcon-0")
            const button = child(b, "trayOverflowButton")
            const from = first.mapToItem(b.contentItem, first.width / 2, first.height / 2)
            mousePress(b.contentItem, from.x, from.y)
            mouseMove(b.contentItem, from.x - 10, from.y, -1, Qt.LeftButton)
            waitForRendering(b.contentItem)
            const to = button.mapToItem(b.contentItem, button.width / 2, button.height / 2)
            mouseMove(b.contentItem, to.x, to.y, -1, Qt.LeftButton)
            compare(b.draggedTrayKey, "tray-0")
            mouseRelease(b.contentItem, to.x, to.y)
            tryCompare(Config, "taskbarTrayShown", ["gone", "tray-1"])
            compare(b.draggedTrayKey, "")
            // From the drawer onto the taskbar, before the shown icon.
            tryCompare(b.trayIcons.shown, "length", 1)
            waitForRendering(b.contentItem)
            const shown = child(b, "trayIcon-0")
            compare(shown.entry.key, "tray-1")
            const at = shown.mapToItem(b.contentItem, 2, shown.height / 2)
            b.trayDropped("tray-2", at.x, at.y, true)
            tryCompare(Config, "taskbarTrayShown", ["gone", "tray-2", "tray-1"])
            // Dragged up, towards the drawer.
            b.trayDropped("tray-1", at.x, -20, true)
            tryCompare(Config, "taskbarTrayShown", ["gone", "tray-2"])
        }

        function test_tray_icon_dragged_out_of_the_drawer() {
            addTray(2)
            showTray(1)
            const b = bar(1000)
            const overflow = createTemporaryObject(overflowComponent, null)
            mouseClick(child(b, "trayOverflowButton"))
            tryVerify(() => overflow.visible)
            const icon = child(overflow, "trayOverflowIcon-0")
            compare(icon.entry.key, "tray-1")
            mousePress(icon, 10, 10)
            mouseMove(icon, 10, 20, -1, Qt.LeftButton)
            mouseMove(icon, 10, 40, -1, Qt.LeftButton)
            verify(icon.dragging)
            compare(b.draggedTrayKey, "tray-1")
            mouseRelease(icon, 10, 40)
            compare(b.draggedTrayKey, "")
        }

        function test_holding_a_tray_icon_never_shows_a_tooltip() {
            addTray(1)
            showTray(1)
            const b = bar(1000)
            const icon = child(b, "trayIcon-0")
            const finger = touchEvent(icon)
            finger.press(0, icon, 8, 10).commit()
            wait(610)
            compare(Menus.tooltip, null)
            compare(Tray.menuRequest, null)
            finger.release(0, icon, 8, 10).commit()
            compare(Tray.menuRequest.row, 0)
            verify(Tray.menuRequest.always)
            compare(Tray.activatedRow, -1)
            wait(550)
            compare(Menus.tooltip, null)
            // Return directly to the point where the finger lifted.
            mouseMove(icon, 8, 10)
            tryVerify(() => Menus.tooltip && Menus.tooltip.owner === icon)
            mouseMove(icon, -10, 10)
            tryCompare(Menus, "tooltip", null)
        }

        function test_tray_menu_moves_an_icon() {
            addTray(2)
            showTray(1)
            const b = bar(1000)
            mouseClick(child(b, "trayIcon-0"), 5, 5, Qt.RightButton)
            compare(Tray.menuRequest.row, 0)
            verify(Tray.menuRequest.always)
            Tray.menuReady(100, 100, [])
            tryVerify(() => Menus.entries.length > 0)
            const entry = Menus.entries.find(e => e.key === "tray.drawer")
            verify(entry)
            entry.action()
            compare(Config.taskbarTrayShown, [])
            Tray.menuReady(101, 100, [])
            const show = Menus.entries.find(e => e.key === "tray.drawer")
            verify(show)
            show.action()
            compare(Config.taskbarTrayShown, ["tray-1"])
        }

        // The app's entries act on the icon the menu came from, whatever row
        // it has by then.
        function test_tray_menu_entries_name_their_icon() {
            addTray(2)
            showTray(2)
            bar(1000)
            Tray.activatedEntries = []
            Tray.menuReady(101, 100, [{ id: 7, label: "Quit", icon: "", enabled: true, separator: false,
                checkable: false, checked: false, radio: false, children: [] }])
            tryVerify(() => Menus.entries.some(e => e.text === "Quit"))
            const quit = Menus.entries.find(e => e.text === "Quit")
            Tray.remove(0)
            quit.action()
            compare(Tray.activatedEntries, [[101, 7]])
        }

        function test_removing_apps_clamps_scroll_and_restores_the_unclipped_row() {
            addApps(30)
            const b = bar(800)
            const apps = child(b, "taskbarApps")
            reachLast(b)
            Tasks.remove(2, 28)
            tryVerify(() => !apps.overflowing)
            tryCompare(apps, "contentX", 0)
            verify(apps.fullyVisible(child(b, "taskButton-1")))
        }

        function test_secondary_bar_only_reserves_its_clock() {
            addApps(30)
            const b = bar(800, false)
            const apps = child(b, "taskbarApps")
            tryVerify(() => apps.width > 0)
            const initialWidth = apps.width
            addTray(6)
            Transfers.activeCount = 1
            Sharing.active = true
            Audio.microphoneUsers = [{ name: "Recorder" }]
            compare(apps.width, initialWidth)
            Config.clockFormat = "h:mm:ss AP"
            tryVerify(() => apps.width < initialWidth)
            separated(b)
            reachLast(b)
        }
    }
}
