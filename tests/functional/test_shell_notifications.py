# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""The real Qt shell's notifications: toasts, the notification center, their
clicks and actions, as the D-Bus server reports them.

One of the real shell's modules (RealShell in test_shell.py sets it up), so
each stays well within its CTest timeout.
"""

from contextlib import contextmanager
import os
import re
import shutil
import subprocess
import time
import unittest

from harness import Image, TIME_SCALE

import test_shell


class Notifications(test_shell.RealShell):
    @contextmanager
    def notification_signal_monitor(self):
        """Monitor the private D-Bus server; drain the log after stopping gdbus."""
        if not shutil.which("gdbus"):
            self.skipTest("gdbus required for desktop notification")
        path = os.path.join(self.vela.directory, f"notification-signals-{time.monotonic_ns()}.log")
        with open(path, "w+") as log:
            monitor = subprocess.Popen([
                "gdbus", "monitor", "--session", "--dest", "org.freedesktop.Notifications",
                "--object-path", "/org/freedesktop/Notifications",
            ], env=self.vela.client_env, stdout=log, stderr=subprocess.STDOUT)

            def stop():
                if monitor.poll() is None:
                    monitor.terminate()
                try:
                    monitor.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    monitor.kill()
                    monitor.wait(timeout=3)

            def finish():
                stop()
                log.seek(0)
                return log.read()
            try:
                time.sleep(0.3)  # Subscribe before Notify() can emit a signal.
                yield finish
            finally:
                stop()

    @staticmethod
    def notification_closed_events(signals):
        """Extract notification IDs and freedesktop close reasons, not just signal counts."""
        return [(int(notification_id), int(reason)) for notification_id, reason in re.findall(
            r"NotificationClosed[^\n]*?\(\s*(?:uint32\s+)?(\d+)\s*,\s*(?:uint32\s+)?(\d+)\s*\)",
            signals)]

    @staticmethod
    def notification_action_events(signals):
        """Extract (notification ID, action key) from each ActionInvoked signal."""
        return [(int(notification_id), action) for notification_id, action in re.findall(
            r"ActionInvoked[^\n]*?\(\s*(?:uint32\s+)?(\d+)\s*,\s*['\"]([^'\"]+)['\"]", signals)]

    def open_notification_center(self, send):
        """Open the center with the session's keyboard; return its layer and panel origin.

        NotificationCenter.qml: the window is room + 360 + 12 wide, and while
        it is not cut by the output's height the panels start room units from
        its top and left edges."""
        send("key", "super+n", "sleep", 900)
        state = self.vela.wait_for(lambda s: self.layer(s, "vela-notification-center"),
                                   timeout=8, what="notification center open")
        center = self.layer(state, "vela-notification-center")
        room = center["w"] - 372
        self.assertGreaterEqual(room, 0)
        return center, center["x"] + room, center["y"] + room

    def notification_center_after_removal(self, previous):
        """The bottom-anchored center gets shorter as cards go: its top moves down."""
        state = self.vela.wait_for(
            lambda s: (c := self.layer(s, "vela-notification-center")) and c["h"] < previous["h"],
            timeout=8, what="notification center shrank after removing a card")
        center = self.layer(state, "vela-notification-center")
        room = center["w"] - 372
        return center, center["x"] + room, center["y"] + room

    def assert_center_stays_open(self, send):
        # Closing animates before the layer unmaps: give it time to finish.
        send("sleep", 500)
        self.assertTrue(self.mapped(self.vela.state(), "vela-notification-center"),
                        "the notification center closed")

    # The first history card, from the panel's origin: one app section header
    # ("Vela functional test") above it, then the summary, body and actions.
    CARD_BODY = (145, 100)
    # The card's first action button: the list's 8 + the card's 12 + the 28
    # icon + 12 spacing = 60 to its left edge, then at least "Reply" + 20
    # padding wide.
    CARD_FIRST_ACTION = (80, 145)

    def test_right_click_dismisses_the_hovered_notification(self):
        """Only the clicked toast closes, with reason 2 and no default action."""
        with self.notification_signal_monitor() as capture:
            first = self.send_notification("First toast")
            second = self.send_notification("Second toast")
            state = self.vela.wait_for(
                lambda s: (p := self.layer(s, "vela-notifications")) and p["h"] > 160,
                timeout=8, what="two notification popups")
            popup = self.layer(state, "vela-notifications")
            initial_height = popup["h"]
            time.sleep(0.3)  # Allow the toast entrance animation to finish.

            # The first toast is at the top of the bottom-anchored stack.
            self.vela.input("move", popup["x"] + 75, popup["y"] + 55,
                            "sleep", 100, "click", "right")
            remaining_state = self.vela.wait_for(
                lambda s: (p := self.layer(s, "vela-notifications"))
                and p["h"] < initial_height - 20,
                timeout=8, what="only the selected toast dismissed")

            # Recompute coordinates: the bottom-anchored window moved downward.
            remaining = self.layer(remaining_state, "vela-notifications")
            self.vela.input("move", remaining["x"] + 75, remaining["y"] + 55,
                            "sleep", 100, "click", "right")
            self.vela.wait_for(
                lambda s: not self.mapped(s, "vela-notifications"),
                timeout=8, what="remaining toast dismissed")
            self.check_desktop()
            signals = capture()

        self.assertEqual(self.notification_closed_events(signals),
                         [(first, 2), (second, 2)], signals)
        self.assertEqual(self.notification_action_events(signals), [], signals)

    def test_a_dismissed_toast_moves_out(self):
        """It slides and fades out; the app hears at once that it closed, and
        a click meanwhile does nothing (#452)."""
        self.slow_animations()
        with self.notification_signal_monitor() as capture, self.input_session() as send:
            kept = self.send_notification("Kept toast")
            alone = self.vela.wait_for(lambda s: self.layer(s, "vela-notifications"), timeout=8, what="a popup")
            alone = self.layer(alone, "vela-notifications")["h"]
            gone = []
            for attempt in range(4):
                gone.append(self.send_notification("Dismissed toast"))
                state = self.vela.wait_for(
                    lambda s: (p := self.layer(s, "vela-notifications")) and p["h"] > alone + 40,
                    timeout=8, what="two notification popups")
                time.sleep(1.2) # the entrance, slowed
                popup = self.layer(state, "vela-notifications")
                # The newest is the bottom one.
                x, y = popup["x"] + 100, popup["y"] + popup["h"] - 40
                region = (popup["x"], popup["y"] + popup["h"] // 2 + 8, popup["w"], popup["h"] // 2 - 8)
                send("move", x, y, "sleep", 500)

                def capture_region(name):
                    path = os.path.join(self.vela.directory, name)
                    self.vela.screenshot(path, region=region)
                    return path
                before = capture_region("toast-before.png")
                # The left click finds it on its way out.
                clicked = time.monotonic()
                send("click", "right", "click", "left")
                height = self.layer(self.vela.state(), "vela-notifications")["h"]
                # The exit lasts 600 ms: what a busy machine captures later
                # can't tell it from none.
                shots = [before]
                while len(shots) < 8:
                    path = capture_region(f"toast-{len(shots)}.png")
                    if time.monotonic() - clicked > 0.55:
                        break
                    shots.append(path)
                self.vela.wait_for(
                    lambda s: (p := self.layer(s, "vela-notifications")) and p["h"] < popup["h"] - 20,
                    timeout=8, what="the window shrank once the toast was out")
                if len(shots) > 3:
                    break
            self.assertGreater(len(shots), 2, "no two captures landed in the exit")
            time.sleep(0.3)
            self.check_desktop()
            signals = capture()

        self.assertEqual(self.notification_closed_events(signals), [(toast, 2) for toast in gone], signals)
        self.assertEqual(self.notification_action_events(signals), [], signals)
        self.assertNotIn(kept, gone)
        self.assertEqual(height, popup["h"], "the window keeps its height while a toast leaves")
        images = [Image.read(path) for path in shots]
        self.assertGreater(len({b"".join(image.rows) for image in images}), 2, "the toast vanished at once")

    def test_right_click_notification_keeps_hovered_timeout_paused(self):
        """Hover prevents expiry; right-click then closes with reason 2, not reason 1."""
        with self.notification_signal_monitor() as capture:
            # Hover the popups before the short notification exists: Notify()
            # then never starts its timer, however slow the runner is.
            anchor = self.send_notification("Hover anchor")
            state = self.vela.wait_for(
                lambda s: self.layer(s, "vela-notifications"),
                timeout=8, what="anchor notification appeared")
            popup = self.layer(state, "vela-notifications")
            one_toast = popup["h"]
            self.vela.input("move", popup["x"] + 100, popup["y"] + popup["h"] - 40, "sleep", 200)

            short = self.send_notification("Hover timeout", expire_timeout=1500)
            state = self.vela.wait_for(
                lambda s: (p := self.layer(s, "vela-notifications")) and p["h"] > one_toast + 40,
                timeout=8, what="short-timeout notification appeared under the pointer")
            # Longer than its timeout: it must still be there, as the pointer
            # never left the popups (the stack grows upward around it).
            time.sleep(2.5)
            popup = self.layer(self.vela.state(), "vela-notifications")
            self.assertIsNotNone(popup, "both toasts expired while the pointer was hovering")
            self.assertGreater(popup["h"], one_toast + 40, "a toast expired while the pointer was hovering")

            # The newest toast is the bottom one: right-click it, then the anchor.
            self.vela.input("move", popup["x"] + 100, popup["y"] + popup["h"] - 40,
                            "sleep", 100, "click", "right")
            state = self.vela.wait_for(
                lambda s: (p := self.layer(s, "vela-notifications")) and p["h"] < one_toast + 20,
                timeout=8, what="hovered short-timeout toast dismissed by right click")
            remaining = self.layer(state, "vela-notifications")
            self.vela.input("move", remaining["x"] + 100, remaining["y"] + remaining["h"] - 40,
                            "sleep", 100, "click", "right")
            self.vela.wait_for(
                lambda s: not self.mapped(s, "vela-notifications"),
                timeout=8, what="anchor toast dismissed by right click")
            self.check_desktop()
            signals = capture()

        self.assertEqual(self.notification_closed_events(signals), [(short, 2), (anchor, 2)], signals)
        self.assertEqual(self.notification_action_events(signals), [], signals)

    def test_notifications_expire_after_the_hovered_last_toast_is_dismissed(self):
        """The popups unmap under the pointer: later notifications must still expire."""
        with self.notification_signal_monitor() as capture:
            dismissed = self.send_notification("Dismissed while hovered")
            state = self.vela.wait_for(
                lambda s: self.layer(s, "vela-notifications"),
                timeout=8, what="notification appeared")
            popup = self.layer(state, "vela-notifications")
            self.vela.input("move", popup["x"] + 100, popup["y"] + popup["h"] - 40,
                            "sleep", 200, "click", "right")
            self.vela.wait_for(
                lambda s: not self.mapped(s, "vela-notifications"),
                timeout=8, what="hovered toast dismissed")
            # Away from where the next popup appears.
            self.vela.input("move", 400, 300, "sleep", 200)

            # Long enough to be seen before it expires, even on slow runners.
            self.send_notification("Expires normally", expire_timeout=int(2000 * TIME_SCALE))
            self.vela.wait_for(
                lambda s: self.mapped(s, "vela-notifications"),
                timeout=8, what="next notification appeared")
            self.vela.wait_for(
                lambda s: not self.mapped(s, "vela-notifications"),
                timeout=8, what="next notification expired (hover state was released)")
            self.check_desktop()
            signals = capture()

        # Expiry moves it to the center without a NotificationClosed signal.
        self.assertEqual(self.notification_closed_events(signals), [(dismissed, 2)], signals)

    def test_right_click_notification_nested_controls(self):
        """Right-click on a link, action button, or close button still dismisses the toast."""
        with self.notification_signal_monitor() as capture:
            ids = []
            for target in ("link", "action", "close"):
                notification_id = self.send_notification(
                    f"Nested {target}", "['default', 'Open', 'reply', 'Reply']",
                    "<a href='https://example.invalid/'>Visit link</a>")
                ids.append(notification_id)
                state = self.vela.wait_for(
                    lambda s: self.layer(s, "vela-notifications"),
                    timeout=8, what=f"{target} popup appeared")
                popup = self.layer(state, "vela-notifications")
                time.sleep(0.3)
                if target == "link":
                    x, y = popup["x"] + 80, popup["y"] + 82
                elif target == "action":
                    # First secondary action button, 41 px above the popup bottom.
                    x, y = popup["x"] + 68, popup["y"] + popup["h"] - 41
                else:
                    # Close button at the top-right of the toast.
                    x, y = popup["x"] + popup["w"] - 32, popup["y"] + 32
                self.vela.input("move", x, y, "sleep", 130, "click", "right")
                self.vela.wait_for(
                    lambda s: not self.mapped(s, "vela-notifications"),
                    timeout=8, what=f"right-click on {target} dismissed toast")
            self.check_desktop()
            signals = capture()

        self.assertEqual(self.notification_closed_events(signals),
                         [(notification_id, 2) for notification_id in ids], signals)
        self.assertEqual(self.notification_action_events(signals), [], signals)

    def test_right_click_notification_center_history_and_action_button(self):
        """Dismiss precise history IDs without invoking actions or closing the center."""
        with self.notification_signal_monitor() as capture, self.input_session() as send:
            first = self.send_notification(
                "Older history entry", "['default', 'Open', 'reply', 'Reply']")
            second = self.send_notification(
                "Newer history entry", "['default', 'Open', 'reply', 'Reply']")
            center, left, top = self.open_notification_center(send)
            # The newest history card comes first.
            send("move", left + self.CARD_BODY[0], top + self.CARD_BODY[1],
                 "sleep", 130, "click", "right")
            center, left, top = self.notification_center_after_removal(center)
            self.assert_center_stays_open(send)
            # The older card is now first: right-click its nested Reply button.
            send("move", left + self.CARD_FIRST_ACTION[0], top + self.CARD_FIRST_ACTION[1],
                 "sleep", 130, "click", "right")
            self.notification_center_after_removal(center)
            self.assert_center_stays_open(send)
            self.check_desktop()
            signals = capture()

        self.assertEqual(self.notification_closed_events(signals),
                         [(second, 2), (first, 2)], signals)
        self.assertEqual(self.notification_action_events(signals), [], signals)

    def test_notification_center_scrolled_history_right_click(self):
        """A long history still scrolls; right-click dismisses a card scrolled into view."""
        with self.notification_signal_monitor() as capture, self.input_session() as send:
            ids = [self.send_notification(f"History #{n}", "['default', 'Open', 'reply', 'Reply']")
                   for n in range(12)]
            center, left, _ = self.open_notification_center(send)
            # Twelve cards exceed the panel: the window is cut to the output's
            # height, so the panels no longer start `room` below its top.
            # Stay in the list's middle third.
            x = left + self.CARD_BODY[0]
            y = center["y"] + center["h"] // 3
            send("move", x, y, "sleep", 300)
            before = self.vela.pixels()
            send("scroll", 6, "sleep", 450)
            # The pointer has not moved: only the list's content can differ.
            self.assertNotEqual(before.rows, self.vela.pixels().rows, "History did not scroll")

            # Hover pixels vary with Qt RHI; use the rendered card's body.
            # Compare two interior strips with the surrounding panel, without
            # depending on any particular theme color or a rounded corner.
            # Pick the middle of a continuous card run, not its edge, a 6px
            # gap or the app-name section heading.
            image = self.vela.pixels()

            def card_row(row):
                outside = image.at(left + 3, row)
                return all(max(abs(a - b) for a, b in zip(image.at(left + offset, row), outside)) >= 4
                           for offset in (18, 300))

            runs, run = [], []
            for sample_y in range(max(12, y - 70), min(image.height - 12, y + 71)):
                if all(card_row(sample_y + delta) for delta in (-8, 0, 8)):
                    run.append(sample_y)
                elif run:
                    runs.append(run)
                    run = []
            if run:
                runs.append(run)
            candidates = [run for run in runs if len(run) >= 18]
            self.assertTrue(candidates, "no visible history card in the scrolled list")
            best = max(candidates, key=len)
            target_y = best[len(best) // 2]
            send("move", x, target_y, "sleep", 150)
            # Still cut to the output's height with eleven cards: the D-Bus
            # signal below, not the window's size, proves the removal.
            send("click", "right")
            self.assert_center_stays_open(send)
            self.check_desktop()
            signals = capture()

        closed = self.notification_closed_events(signals)
        self.assertEqual(len(closed), 1, signals)
        self.assertIn(closed[0][0], ids, signals)
        self.assertEqual(closed[0][1], 2, signals)
        self.assertEqual(self.notification_action_events(signals), [], signals)

    def test_left_click_notification_center_secondary_action_preserved(self):
        """The secondary action button still invokes its action on a left click."""
        with self.notification_signal_monitor() as capture, self.input_session() as send:
            notification_id = self.send_notification(
                "History action", "['default', 'Open', 'reply', 'Reply']")
            center, left, top = self.open_notification_center(send)
            send("move", left + self.CARD_FIRST_ACTION[0], top + self.CARD_FIRST_ACTION[1],
                 "sleep", 130, "click", "left")
            self.notification_center_after_removal(center)
            self.assert_center_stays_open(send)
            self.check_desktop()
            signals = capture()

        self.assertEqual(self.notification_closed_events(signals), [(notification_id, 2)], signals)
        self.assertEqual(self.notification_action_events(signals), [(notification_id, "reply")], signals)

    def test_left_click_notification_center_default_and_plain_cards(self):
        """Default action closes the center; a plain card ignores left clicks."""
        with self.notification_signal_monitor() as capture, self.input_session() as send:
            actionable = self.send_notification("Default history action")
            _, left, top = self.open_notification_center(send)
            send("move", left + self.CARD_BODY[0], top + self.CARD_BODY[1],
                 "sleep", 130, "click", "left")
            self.vela.wait_for(
                lambda s: not self.mapped(s, "vela-notification-center"),
                timeout=8, what="default action closes notification center")

            plain = self.send_notification("Plain history entry", actions="[]")
            center, left, top = self.open_notification_center(send)
            send("move", left + self.CARD_BODY[0], top + self.CARD_BODY[1],
                 "sleep", 130, "click", "left")
            self.assert_center_stays_open(send)
            self.assertEqual(self.layer(self.vela.state(), "vela-notification-center")["h"], center["h"],
                             "a left click removed the plain history entry")
            send("click", "right")
            self.notification_center_after_removal(center)
            self.assert_center_stays_open(send)
            self.check_desktop()
            signals = capture()

        self.assertEqual(self.notification_closed_events(signals),
                         [(actionable, 2), (plain, 2)], signals)
        self.assertEqual(self.notification_action_events(signals), [(actionable, "default")], signals)

    def test_left_click_notifications_preserve_default_action_semantics(self):
        """Left-click default actions still invoke once; plain toasts only dismiss."""
        with self.notification_signal_monitor() as capture:
            ids = []
            for summary, actions in (("Actionable toast", "['default', 'Open']"),
                                     ("Plain toast", "[]")):
                notification_id = self.send_notification(
                    summary, actions, "Clicking must preserve the original behavior")
                ids.append(notification_id)
                state = self.vela.wait_for(
                    lambda s: self.layer(s, "vela-notifications"),
                    timeout=8, what=f"{summary} appeared")
                popup = self.layer(state, "vela-notifications")
                self.vela.input("move", popup["x"] + 75, popup["y"] + 55,
                                "sleep", 150, "click", "left")
                self.vela.wait_for(
                    lambda s: not self.mapped(s, "vela-notifications"),
                    timeout=8, what=f"{summary} closed")
            self.check_desktop()
            signals = capture()

        self.assertEqual(self.notification_closed_events(signals),
                         [(notification_id, 2) for notification_id in ids], signals)
        self.assertEqual(self.notification_action_events(signals), [(ids[0], "default")], signals)

    def test_selected_primary_controls_notification_remap_and_keyboard_follows_pointer(self):
        """Notifications follow the selected output; keyboard panels follow the pointer."""
        if not shutil.which("gdbus"):
            self.skipTest("gdbus required for desktop notification")

        self.secondary_output(transform="normal", side="right")
        conf_path = os.path.join(self.vela.env["XDG_CONFIG_HOME"], "Vela", "vela-shell.conf")
        with open(conf_path, "w") as conf:
            conf.write("[display]\nprimaryOutput=HEADLESS-2\n")
        # Allow Config's QFileSystemWatcher/debounce to deliver the update.
        time.sleep(0.5)

        main = next(o for o in self.vela.state()["outputs"] if o["name"] == "HEADLESS-1")
        with self.input_session() as send:
            send("move", main["x"] + 200, main["y"] + 200, "key", "super+v")
            self.vela.wait_for(
                lambda s: (layer := self.layer(s, "vela-clipboard")) and layer["output"] == "HEADLESS-1"
                          and s["focusedLayer"] == "vela-clipboard",
                timeout=8, what="clipboard focused on the pointer's output")
            send("key", "Escape")
            self.vela.wait_for(lambda s: not self.mapped(s, "vela-clipboard"), what="clipboard closed")

        self.send_notification("Hotplug notification", body="Must remain actionable after remapping")
        self.vela.wait_for(
            lambda s: (layer := self.layer(s, "vela-notifications")) and layer["output"] == "HEADLESS-2",
            timeout=8, what="popup on explicitly selected output")

        self.vela.randr("--output", "HEADLESS-2", "--off")
        self.vela.wait_for(
            lambda s: (layer := self.layer(s, "vela-notifications")) and layer["output"] == "HEADLESS-1",
            timeout=8, what="existing popup remapped to fallback")
        self.vela.randr("--output", "HEADLESS-2", "--on")
        state = self.vela.wait_for(
            lambda s: (layer := self.layer(s, "vela-notifications")) and layer["output"] == "HEADLESS-2",
            timeout=8, what="existing popup remapped back to preferred")
        popup = self.layer(state, "vela-notifications")
        # The existing QML delegate must retain its default action after remap.
        self.vela.input("move", popup["x"] + 75, popup["y"] + 55,
                        "sleep", 100, "click", "left")
        self.vela.wait_for(lambda s: not self.mapped(s, "vela-notifications"),
                           timeout=8, what="notification action dismissed the popup")
        self.check_desktop()


if __name__ == "__main__":
    unittest.main()
