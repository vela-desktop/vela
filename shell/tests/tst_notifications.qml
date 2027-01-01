// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

import QtQuick
import QtTest
import Vela.Controls
import Vela.Test
import "../qml"
import Vela.Shell.Test as ShellTest
import "../../common/tests/colors.js" as Colors
import "notifications.js" as Data

// Notifications in the default look: the toasts (NotificationToast.qml) and
// the notification center's list (NotificationList.qml). Their shape and
// colors against the live Theme and Styles, what a click, a right click,
// an action and Close ask for, and what a screen reader hears.
Item {
    id: root
    width: 760
    height: 700

    readonly property QtObject style: ShellTest.Styles.notifications

    ListModel { id: history }
    NotificationList {
        id: list
        x: 380
        width: 360
        height: 700
        style: root.style
        timeFormat: "HH:mm"
        model: history
    }
    SignalSpy { id: listInvoked; target: list; signalName: "invoked" }
    SignalSpy { id: listDismissed; target: list; signalName: "dismissed" }

    Component {
        id: islandComponent
        OrbitNotification {
            width: preferredWidth
            height: implicitHeight
            repliesEnabled: true
            saverAvailable: true
            batteryPercent: 10
        }
    }

    Component {
        id: toastComponent
        NotificationToast {
            width: 356
            notificationId: 7
            appName: "Mail"
            icon: ""
            summary: "Ada Lovelace"
            body: "The engine's notes"
            actions: [{ key: "reply", label: "Reply" }, { key: "read", label: "Mark as read" }]
            hasDefaultAction: true
            critical: false
        }
    }

    TestCase {
        name: "Notifications"
        when: windowShown

        function init() {
            mouseMove(root, 5, 690)
            history.clear()
            for (const n of Data.history())
                history.append(n)
            listInvoked.clear()
            listDismissed.clear()
            waitForRendering(list)
        }

        function toast(properties) {
            const t = createTemporaryObject(toastComponent, root, Object.assign({ x: 12, y: 12 }, properties || {}))
            verify(t)
            return t
        }

        function notice(properties) {
            return Object.assign({
                summary: "Ada Lovelace", body: "The engine's notes", appName: "Mail", icon: "",
                hasDefaultAction: true, critical: false, leaving: false, replyRevision: 0, transferComplete: false,
                replyPlaceholder: "To Ada", lowBattery: false, actions: [{ key: "read", label: "Mark read" }]
            }, properties || {})
        }

        function test_orbit_success_expands_to_full_transfer_details() {
            const card = createTemporaryObject(islandComponent, root, { notice: notice({ transferComplete: true }) })
            compare(card.width, 250)
            const before = card.height
            mouseMove(card, 120, 20)
            tryCompare(card, "expanded", true)
            compare(card.width, 430)
            verify(card.height > before)
        }

        function test_orbit_hover_and_actions() {
            const card = createTemporaryObject(islandComponent, root, { notice: notice() })
            const invoked = createTemporaryObject(spy, root, { target: card, signalName: "invoked" })
            const dismissed = createTemporaryObject(spy, root, { target: card, signalName: "dismissed" })
            verify(!card.expanded)
            compare(card.width, 398)
            const before = card.height
            mouseMove(card, 120, 25)
            tryCompare(card, "expanded", true)
            compare(card.width, 430)
            verify(card.height > before)
            waitForRendering(card)
            verify(!findChild(card, "orbitReply").visible)
            mouseClick(findButton(card, "Open"))
            mouseClick(findButton(card, "Mark read"))
            compare(invoked.count, 2)
            compare(invoked.signalArguments[0][0], "default")
            compare(invoked.signalArguments[1][0], "read")
            mouseClick(findButton(card, "Dismiss"))
            compare(dismissed.count, 1)
            card.notice = notice({ leaving: true })
            mouseClick(findButton(card, "Open"))
            compare(invoked.count, 2)
        }

        function test_orbit_reply_belongs_to_one_message() {
            const card = createTemporaryObject(islandComponent, root, { notice: notice({ replyRevision: 1 }) })
            const replied = createTemporaryObject(spy, root, { target: card, signalName: "replied" })
            mouseMove(card, 120, 25)
            const field = findChild(card, "orbitReply")
            tryCompare(field, "visible", true)
            compare(field.placeholderText, "To Ada")
            waitForRendering(card)
            verify(!card.editing)
            mouseClick(field)
            verify(card.editing)
            keyClick(Qt.Key_Return)
            compare(replied.count, 0)
            keyClick(Qt.Key_A)
            keyClick(Qt.Key_Return)
            compare(replied.count, 1)
            compare(replied.signalArguments[0][0], 1)
            compare(replied.signalArguments[0][1], "a")
            card.notice = notice({ replyRevision: 2 })
            compare(field.text, "")
            verify(!card.editing)
            mouseClick(field)
            keyClick(Qt.Key_B)
            card.repliesEnabled = false
            verify(!field.visible)
            compare(field.text, "")
            verify(!card.editing)
        }

        function test_orbit_energy_saver() {
            const card = createTemporaryObject(islandComponent, root, { notice: notice({ lowBattery: true }) })
            const saved = createTemporaryObject(spy, root, { target: card, signalName: "saveEnergy" })
            const button = findButton(card, "Enable energy saver")
            verify(button.visible)
            mouseMove(card, 270, 20)
            waitForRendering(card)
            verify(!card.expanded)
            compare(card.width, 348)
            mouseClick(button)
            compare(saved.count, 1)
            card.saverAvailable = false
            verify(!button.visible)
            card.notice = notice()
            card.saverAvailable = true
            verify(!button.visible)
        }

        // --- toasts ---

        function test_toast_look() {
            verify(!Theme.expressive)
            const t = toast()
            compare(t.radius, Theme.radiusOverlay)
            compare(t.border.width, 1)
            verify(Colors.same(t.border.color, Theme.stroke))
            verify(Colors.same(t.color, Theme.popup))
            const critical = toast({ critical: true, y: 200 })
            compare(critical.border.width, 1)
            verify(Colors.same(critical.border.color, Qt.rgba(1, 0.35, 0.35, 0.6)))
        }

        function test_toast_comes_in_from_the_right() {
            const t = toast()
            const slide = t.transform[0]
            if (Theme.motion > 0)
                verify(slide.x > 0 || t.opacity < 1, "it moves in")
            tryCompare(t, "opacity", 1, 5000)
            tryCompare(slide, "x", 0, 5000)
        }

        function test_toast_leaves_to_the_right() {
            const t = toast()
            const slide = t.transform[0]
            const gone = createTemporaryObject(spy, root, { target: t, signalName: "gone" })
            const invoked = createTemporaryObject(spy, root, { target: t, signalName: "invoked" })
            const dismissed = createTemporaryObject(spy, root, { target: t, signalName: "dismissed" })
            tryCompare(t, "opacity", 1, 5000)
            tryCompare(slide, "x", 0, 5000)
            t.leaving = true
            compare(t.opacity, 1, "it doesn't vanish")
            mouseClick(t, 200, 20)
            mouseClick(t, 200, 20, Qt.RightButton)
            mouseClick(findButton(t, "Reply"))
            compare(gone.count, 0)
            tryCompare(gone, "count", 1, 5000)
            compare(t.opacity, 0)
            compare(slide.x, 60 * Theme.motion)
            compare(invoked.count + dismissed.count, 0, "on its way out it takes no input")
        }

        // Pressed when it starts to leave (a fifth one pushes it out), released
        // on its way: the notification is already in the center.
        function test_toast_leaves_under_a_press() {
            const links = "Read <a href=\"https://example.org\">the engine's notes in full</a>"
            for (const target of ["tile", "action", "close", "link"]) {
                const t = toast({ body: target === "link" ? links : "The engine's notes" })
                const spies = ["invoked", "dismissed", "linkActivated"].map(
                    name => createTemporaryObject(spy, root, { target: t, signalName: name }))
                const asked = () => spies.reduce((sum, s) => sum + s.count, 0)
                tryCompare(t, "opacity", 1, 5000)
                tryCompare(t.transform[0], "x", 0, 5000)
                const text = textsOf(t).find(x => x.text === links)
                const [item, x, y] = target === "tile" ? [t, 200, 20]
                    : target === "action" ? [findButton(t, "Reply"), 30, 15]
                    : target === "close" ? [findButton(t, "", "Close"), 12, 12] : [text, 70, 8]
                mouseClick(item, x, y)
                compare(asked(), 1, `${target}: a click counts`)
                mousePress(item, x, y)
                t.leaving = true
                mouseRelease(item, x, y)
                compare(asked(), 1, `${target}: released on its way out`)
                t.destroy()
            }
        }

        // Dismissed while it still comes in.
        function test_toast_turns_back() {
            const t = toast()
            const gone = createTemporaryObject(spy, root, { target: t, signalName: "gone" })
            t.leaving = true
            tryCompare(gone, "count", 1, 5000)
            compare(t.opacity, 0)
        }

        function test_toast_click_invokes_or_dismisses() {
            const t = toast()
            const invoked = createTemporaryObject(spy, root, { target: t, signalName: "invoked" })
            const dismissed = createTemporaryObject(spy, root, { target: t, signalName: "dismissed" })
            tryCompare(t, "opacity", 1, 5000)
            mouseClick(t, 200, 20)
            compare(invoked.count, 1)
            compare(invoked.signalArguments[0][0], "default")
            compare(dismissed.count, 0)
            mouseClick(t, 200, 20, Qt.RightButton)
            compare(dismissed.count, 1)
            compare(invoked.count, 1, "a right click invokes nothing")
            const plain = toast({ hasDefaultAction: false, y: 200 })
            const plainDismissed = createTemporaryObject(spy, root, { target: plain, signalName: "dismissed" })
            mouseClick(plain, 200, 20)
            compare(plainDismissed.count, 1, "no default action: a click dismisses")
        }

        function test_toast_actions_and_close() {
            const t = toast()
            const invoked = createTemporaryObject(spy, root, { target: t, signalName: "invoked" })
            const dismissed = createTemporaryObject(spy, root, { target: t, signalName: "dismissed" })
            tryCompare(t, "opacity", 1, 5000)
            const reply = findButton(t, "Reply")
            verify(reply)
            mouseClick(reply)
            compare(invoked.signalArguments[0][0], "reply")
            mouseClick(findButton(t, "Mark as read"))
            compare(invoked.signalArguments[1][0], "read")
            const close = findButton(t, "", "Close")
            verify(close)
            compare(close.opacity, 0)
            mouseMove(t, 200, 20)
            tryCompare(close, "opacity", 1, 5000)
            compare(AccessibleProbe.state(close).name, "Close")
            mouseClick(close)
            compare(dismissed.count, 1)
            compare(invoked.count, 2, "Close invokes nothing")
        }

        function test_right_click_over_a_button_only_dismisses() {
            const t = toast()
            const invoked = createTemporaryObject(spy, root, { target: t, signalName: "invoked" })
            const dismissed = createTemporaryObject(spy, root, { target: t, signalName: "dismissed" })
            tryCompare(t, "opacity", 1, 5000)
            const reply = findButton(t, "Reply")
            mouseClick(reply, reply.width / 2, reply.height / 2, Qt.RightButton)
            compare(dismissed.count, 1)
            compare(invoked.count, 0)
        }

        function test_toast_swipe() {
            const t = toast()
            const invoked = createTemporaryObject(spy, root, { target: t, signalName: "invoked" })
            const dismissed = createTemporaryObject(spy, root, { target: t, signalName: "dismissed" })
            tryCompare(t.transform[0], "x", 0, 5000)
            const finger = touchEvent(root)
            for (const distance of [50, -45, 170]) {
                finger.press(0, root, 120, 45).commit()
                for (const step of [0.25, 0.6, 1])
                    finger.move(0, root, 120 + step * distance, 45).commit()
                compare(dismissed.count, 0)
                finger.release(0, root, 120 + distance, 45).commit()
                compare(invoked.count, 0)
                if (distance < 100)
                    tryCompare(t.transform[0], "x", 0, 5000)
            }
            compare(dismissed.count, 1)
        }

        function test_touch_on_an_invisible_close_button_opens_the_notification() {
            const t = toast()
            const invoked = createTemporaryObject(spy, root, { target: t, signalName: "invoked" })
            const dismissed = createTemporaryObject(spy, root, { target: t, signalName: "dismissed" })
            tryCompare(t.transform[0], "x", 0, 5000)
            const close = findButton(t, "", "Close")
            compare(close.opacity, 0)
            const finger = touchEvent(t)
            finger.press(0, close, 12, 12).commit()
            finger.release(0, close, 12, 12).commit()
            compare(invoked.count, 1)
            compare(dismissed.count, 0)
        }

        function test_toast_texts() {
            const t = toast({ body: "" })
            const texts = textsOf(t)
            verify(texts.some(x => x.text === "Mail" && Colors.same(x.color, Theme.textSecondary)))
            const summary = texts.find(x => x.text === "Ada Lovelace")
            compare(summary.font.weight, Theme.weightEmphasis)
            verify(Colors.same(summary.color, Theme.text))
            verify(!texts.find(x => x.text === "" && x.textFormat === Text.StyledText).visible, "no body, no line")
        }

        // --- the notification center's list ---

        function test_runs_under_their_app() {
            const c = Data.cards(list)
            compare(Object.keys(c).length, 6)
            // The default look: every card the style's corners, all four.
            for (const id in c) {
                compare(c[id].radius, style.cardRadius)
                for (const corner of ["topLeftRadius", "topRightRadius", "bottomLeftRadius", "bottomRightRadius"])
                    compare(c[id][corner], style.cardRadius, `card ${id}: ${corner}`)
            }
            compare(list.spacing, 6)
            compare(Data.gap(c[1], c[2]), 6)
            compare(Data.gap(c[2], c[3]), 6)
            compare(Data.gap(c[5], c[6]), 6)
            // Between two apps, the next one's name.
            verify(Data.gap(c[3], c[4]) > 6 + 10, "Calendar's name between Mail and Calendar")
            verify(c[1].first && !c[1].last)
            verify(!c[2].first && !c[2].last)
            verify(!c[3].first && c[3].last)
            verify(c[4].first && c[4].last)
        }

        function test_card_states_and_actions() {
            const c = Data.cards(list)
            verify(Colors.same(c[1].color, Theme.control))
            mouseMove(c[1], 100, 10)
            tryVerify(() => Colors.same(c[1].color, Theme.subtleHover), 5000)
            mouseClick(c[1], 100, 10)
            compare(listInvoked.count, 1)
            compare(listInvoked.signalArguments[0][0], 1)
            compare(listInvoked.signalArguments[0][1], "default")
            mouseClick(c[2], 100, 10)
            compare(listInvoked.count, 1, "no default action: a click does nothing")
            compare(listDismissed.count, 0)
            mouseClick(c[2], 100, 10, Qt.RightButton)
            compare(listDismissed.count, 1)
            compare(listDismissed.signalArguments[0][0], 2)
            // Close, with the mouse over the card.
            mouseMove(c[3], 100, 10)
            const close = findButton(c[3], "", "")
            tryVerify(() => close.visible, 5000)
            mouseClick(close)
            compare(listDismissed.count, 2)
            compare(listDismissed.signalArguments[1][0], 3)
        }

        function test_hold_a_card_without_an_action() {
            const card = Data.cards(list)[2]
            const f = touchEvent(card)
            f.press(0, card, 100, 12).commit()
            wait(600)
            compare(listDismissed.count, 0)
            f.release(0, card, 100, 12).commit()
            compare(listDismissed.count, 1)
            compare(listDismissed.signalArguments[0][0], 2)
            compare(listInvoked.count, 0)
        }

        function test_flick_history() {
            list.height = 210
            try {
                waitForRendering(list)
                const f = touchEvent(list)
                f.press(0, list, 110, 150).commit()
                for (const y of [134, 116, 94, 70, 45]) {
                    wait(18)
                    f.move(0, list, 110, y).commit()
                }
                f.release(0, list, 110, 40).commit()
                tryVerify(() => list.contentY > list.originY + 45)
                compare(listDismissed.count, 0)
                compare(listInvoked.count, 0)
            } finally {
                list.cancelFlick()
                list.height = 700
                list.positionViewAtBeginning()
            }
        }

        function test_card_texts_and_accessibility() {
            const c = Data.cards(list)
            const texts = textsOf(c[1])
            verify(texts.some(x => x.text === "09:30"), "the time, in the list's format")
            compare(texts.find(x => x.text === "Ada").font.weight, Font.DemiBold)
            const state = AccessibleProbe.state(c[1])
            compare(state.role, Accessible.ListItem)
            compare(state.name, "Ada")
            compare(state.description, "The draft")
        }

        function test_empty_list() {
            history.clear()
            const empty = textsOf(list).find(x => x.text === "No new notifications")
            tryVerify(() => empty.visible, 5000)
            history.append(Data.history()[0])
            tryVerify(() => !empty.visible, 5000)
        }

        // --- helpers ---

        function walk(item, test) {
            if (test(item))
                return item
            for (let i = 0; i < item.children.length; ++i) {
                const found = walk(item.children[i], test)
                if (found)
                    return found
            }
            return null
        }
        function findButton(item, text, name) {
            return walk(item, x => x.clicked !== undefined && x.text === text
                && (name === undefined || x.Accessible.name === name))
        }
        function textsOf(item) {
            const out = []
            walk(item, x => { if (x.textFormat !== undefined && x.text !== undefined && x.font !== undefined) out.push(x); return false })
            return out
        }
    }
    Component { id: spy; SignalSpy {} }
}
