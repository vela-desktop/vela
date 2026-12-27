# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""A click on a notification opens the app that sent it (#449).

The real shell and a real app (tools/vela-notifier), on Wayland and on X11:
the click is what lets the app raise its window, and nothing else does.
"""

import os
import re
import subprocess
import time
import unittest

from harness import tool

import test_shell


class NotificationClient(test_shell.RealShell):
    def prepare_shell(self):
        if not os.path.exists(tool("vela-notifier")):
            self.skipTest("vela-notifier not built (needs Qt Gui and D-Bus)")

    # ------------------------------------------------------------ the app --

    def start_app(self, platform, *options):
        """vela-notifier on "wayland" or "xcb"; its window's identifier."""
        env = dict(self.vela.client_env, QT_QPA_PLATFORM=platform, QT_WAYLAND_RECONNECT="0")
        env.pop("QT_WAYLAND_SHELL_INTEGRATION", None)
        if platform == "xcb":
            if not os.path.exists(tool("vela-x11")) or "Xwayland not available" in self.vela.log_text():
                self.skipTest("needs vela-x11 and Xwayland")
            env["DISPLAY"] = self.vela.wait_for_log(
                "Xwayland on DISPLAY=", lambda line: line.split("DISPLAY=")[1].split()[0])
        self.app_env = env
        self.app_log = os.path.join(self.vela.directory, f"notifier-{platform}.log")
        before = {w["id"] for w in self.vela.state().windows}
        with open(self.app_log, "w") as log:
            self.app = subprocess.Popen([tool("vela-notifier"), *options], env=env, stdin=subprocess.PIPE,
                                        stdout=log, stderr=subprocess.STDOUT, text=True)
        self.addCleanup(self.app.stdin.close)
        self.vela.clients.append(self.app)
        state = self.vela.wait_for(lambda s: {w["id"] for w in s.windows} - before, timeout=15,
                                   what=f"the {platform} app's window")
        window = next(iter({w["id"] for w in state.windows} - before))
        self.vela.wait_still(window)
        return window

    def app_events(self):
        with open(self.app_log, encoding="utf-8", errors="replace") as log:
            return log.read()

    def notify(self, summary):
        """The app sends a notification: its identifier."""
        sent = len(re.findall(r"^notified ", self.app_events(), re.MULTILINE))
        self.app.stdin.write(summary + "\n")
        self.app.stdin.flush()
        self.vela.wait_for(lambda _: len(re.findall(r"^notified ", self.app_events(), re.MULTILINE)) > sent,
                           read_state=False, timeout=8, what="the notification sent")
        return int(re.findall(r"^notified (\d+)", self.app_events(), re.MULTILINE)[-1])

    def cover(self):
        """Another app takes the focus."""
        window = self.vela.open_window(500, 400)
        self.vela.wait_for(lambda s: s["focused"] == window, what="the other app focused")
        return window

    def click_popup(self):
        state = self.vela.wait_for(lambda s: self.layer(s, "vela-notifications"), timeout=8, what="a popup")
        time.sleep(0.4)  # the entrance
        popup = self.layer(state, "vela-notifications")
        self.vela.input("move", popup["x"] + 100, popup["y"] + popup["h"] - 40, "sleep", 150, "click", "left")

    def popup_point(self, left=100):
        self.vela.wait_for(lambda s: self.layer(s, "vela-notifications"), timeout=8, what="a popup")
        time.sleep(0.4)  # entrance
        state = self.vela.state()
        popup = self.layer(state, "vela-notifications")
        return (popup["x"] + left) / state.output["w"], (popup["y"] + popup["h"] - 40) / state.output["h"]

    def add_touch(self):
        self.vela.touch("add", "screen")
        self.vela.wait_for_log(".get_touch(")

    def assert_touch_serial(self, offset, contact=0):
        # A pointer click would open the app too. Require the actual
        # wl_touch down and its own serial, even if a mouse intervened.
        trace = self.vela.log_text()[offset:]
        # Qt and the serial observer see the same down on separate proxies.
        downs = list(dict.fromkeys(re.findall(r"wl_touch[#@]\d+\.down\((\d+),", trace)))
        self.assertGreater(len(downs), contact)
        token = re.search(rf"(xdg_activation_token_v1[#@]\d+)\.set_serial\({downs[contact]},", trace)
        self.assertIsNotNone(token)
        self.assertNotIn(f"{token[1]}.set_surface(", trace)

    def touch_popup(self, left=100, hover=False):
        x, y = self.popup_point(left)
        if hover:
            output = self.vela.state().output
            self.vela.input("move", round(x * output["w"]), round(y * output["h"]), "sleep", 100)
        focused = self.vela.state()["focused"]
        offset = len(self.vela.log_text())
        self.vela.touch("screen", "down", 0, x, y)
        self.assertEqual(self.vela.state()["focused"], focused)
        self.vela.touch("screen", "up", 0)
        self.vela.wait_for(lambda _: ".set_serial(" in self.vela.log_text()[offset:], read_state=False,
                           what="a notification activation token")
        self.assert_touch_serial(offset)

    def assert_opened(self, window, notification, action="default"):
        self.vela.wait_for(lambda s: s["focused"] == window and not s.window(window)["minimized"],
                           timeout=5, what="the notification's app in front")
        self.vela.wait_for(lambda _: f"closed {notification} 2" in self.app_events(), read_state=False,
                           what="the notification closed")
        events = [line for line in self.app_events().splitlines()
                  if re.match(rf"(token|action|closed) {notification}\b", line)]
        self.assertEqual(events, [f"token {notification}", f"action {notification} {action}",
                                  f"closed {notification} 2"])


class NotificationActivation(NotificationClient):
    def check_popup_opens(self, platform, touch=False):
        app = self.start_app(platform)
        if touch:
            self.add_touch()
        invoke = self.touch_popup if touch else self.click_popup
        self.cover()
        notification = self.notify("Behind another window")
        invoke()
        self.assert_opened(app, notification)

        with self.subTest("minimized"):
            self.cover()
            self.vela.command(f"window {app} minimize")
            self.vela.wait_for(lambda s: s.window(app)["minimized"], what="the app minimized")
            notification = self.notify("Minimized")
            invoke()
            self.assert_opened(app, notification)

        with self.subTest("on another desktop"):
            self.vela.command("workspace new switch")
            self.cover()
            self.assertNotEqual(self.vela.state()["focused"], app)
            notification = self.notify("On another desktop")
            invoke()
            self.assert_opened(app, notification)

        with self.subTest("behind a fullscreen app"):
            fullscreen = self.vela.open_window(command=[tool("vela-pattern"), "--fullscreen-parent", "500", "400"])
            self.vela.wait_for(lambda s: s["focused"] == fullscreen and s.window(fullscreen)["fullscreen"],
                               what="a fullscreen app")
            notification = self.notify("Over a fullscreen app")
            invoke()
            self.assert_opened(app, notification)
        self.check_desktop()

    def test_popup_opens_a_wayland_app(self):
        self.check_popup_opens("wayland")

    def test_popup_opens_an_x11_app(self):
        self.check_popup_opens("xcb")

    def test_tapping_a_popup_opens_a_wayland_app(self):
        self.check_popup_opens("wayland", touch=True)

    def test_tapping_a_popup_opens_an_x11_app(self):
        self.check_popup_opens("xcb", touch=True)

    def test_tapping_an_action_button_under_the_pointer(self):
        app = self.start_app("wayland", "--button")
        self.cover()
        self.add_touch()
        notification = self.notify("Button")
        self.touch_popup(65, hover=True)
        self.assert_opened(app, notification, "reply")

    def test_an_ignored_touch_token_leaves_the_keyboard_where_it_was(self):
        self.start_app("wayland", "--ignore")
        other = self.cover()
        self.add_touch()
        notification = self.notify("Ignore")
        self.touch_popup()
        self.vela.wait_for(lambda _: f"closed {notification} 2" in self.app_events(), read_state=False,
                           what="the ignored action")
        self.assertIn(f"token {notification}", self.app_events())
        self.assertIn(f"action {notification} default", self.app_events())
        self.assertEqual(self.vela.state()["focused"], other)

    def test_an_app_requesting_activation_without_the_touch_token_only_gets_attention(self):
        app = self.start_app("wayland", "--without-token")
        other = self.cover()
        self.add_touch()
        notification = self.notify("Without a token")
        self.touch_popup()
        self.vela.wait_for(lambda _: f"closed {notification} 2" in self.app_events(), read_state=False,
                           what="the default action")
        self.assertIn(f"token {notification}", self.app_events())
        self.vela.wait_for(lambda _: app in self.vela.query("workspaces")["attention"],
                           read_state=False, what="attention only")
        self.assertEqual(self.vela.state()["focused"], other)

    def test_a_pointer_enter_during_a_tap_and_a_click_after_it(self):
        app = self.start_app("wayland")
        self.cover()
        self.add_touch()
        notification = self.notify("With a mouse")
        x, y = self.popup_point()
        output = self.vela.state().output
        self.vela.touch("screen", "down", 0, x, y)
        time.sleep(0.08)
        self.vela.input("move", round(x * output["w"]), round(y * output["h"]), "sleep", 100)
        self.vela.touch("screen", "up", 0)
        self.assert_opened(app, notification)
        self.vela.wait_for(lambda s: not self.mapped(s, "vela-notifications"), what="the popup gone")
        self.cover()
        notification = self.notify("Mouse alone")
        self.click_popup()
        self.assert_opened(app, notification)

    def test_a_click_on_the_desktop_during_a_tap_keeps_the_touch_serial(self):
        app = self.start_app("wayland")
        self.cover()
        self.add_touch()
        notification = self.notify("While clicking")
        x, y = self.popup_point()
        offset = len(self.vela.log_text())
        self.vela.touch("screen", "down", 0, x, y)
        time.sleep(0.08)
        self.vela.input("move", 700, 150, "sleep", 100, "click", "left", "sleep", 100)
        self.vela.touch("screen", "up", 0)
        self.assert_opened(app, notification)
        self.assert_touch_serial(offset)

    def test_swiping_a_touch_popup_sends_only_a_close(self):
        self.start_app("wayland", "--button")
        other = self.cover()
        self.add_touch()
        notification = self.notify("Swipe")
        x, y = self.popup_point(65)  # on the action, not the body
        width = self.vela.state().output["w"]
        # Cover both consecutive frames and a cancel once the toast has
        # followed the finger. Qt may report a release after that cancel.
        for dx, cancel in ((46, False), (-45, False), (170, True), (170, False)):
            self.vela.touch("screen", "down", 0, x, y)
            for step in (0.25, 0.6, 1):
                self.vela.touch("screen", "move", 0, x + dx * step / width, y)
                if cancel:
                    time.sleep(0.04)
            if cancel:
                self.vela.touch("screen", "cancel")
            else:
                self.vela.touch("screen", "up", 0)
            if dx < 100 or cancel:
                time.sleep(0.45)
                self.assertTrue(self.mapped(self.vela.state(), "vela-notifications"))
                self.assertNotIn("closed ", self.app_events())
        self.vela.wait_for(lambda _: f"closed {notification} 2" in self.app_events(), read_state=False,
                           what="a rightward swipe dismissing the popup")
        self.assertNotIn("action ", self.app_events())
        self.assertNotIn("token ", self.app_events())
        self.assertEqual(self.vela.state()["focused"], other)

    def test_finger_and_pointer_both_pause_popup_expiry(self):
        self.start_app("wayland", "--brief")
        self.add_touch()
        self.notify("Pause")
        x, y = self.popup_point()
        self.vela.touch("screen", "down", 0, x, y)
        time.sleep(1.6)
        self.assertTrue(self.mapped(self.vela.state(), "vela-notifications"))
        output = self.vela.state().output
        self.vela.input("move", round(x * output["w"]), round(y * output["h"]), "sleep", 100)
        self.vela.touch("screen", "cancel")
        time.sleep(1.6)
        self.assertTrue(self.mapped(self.vela.state(), "vela-notifications"))
        self.vela.input("move", 200, 200)
        self.vela.wait_for(lambda s: not self.mapped(s, "vela-notifications"), what="the timer resumed")
        self.assertNotIn("action ", self.app_events())
        self.assertNotIn("token ", self.app_events())

        self.notify("Cancel the last contact")
        x, y = self.popup_point()
        self.vela.touch("screen", "down", 0, x, y)
        self.vela.touch("screen", "cancel")
        self.vela.wait_for(lambda s: not self.mapped(s, "vela-notifications"), what="the timer after a cancel")
        self.assertNotIn("action ", self.app_events())
        self.assertNotIn("token ", self.app_events())

    def test_second_contact_on_action(self):
        app = self.start_app("wayland", "--button")
        self.cover()
        self.add_touch()
        notification = self.notify("Second contact")
        x, y = self.popup_point(6)
        first = len(self.vela.log_text())
        self.vela.touch("screen", "down", 0, x, y)
        self.vela.wait_for(lambda _: ".down(" in self.vela.log_text()[first:], read_state=False,
                           what="a contact in the margin")
        second = len(self.vela.log_text())
        self.vela.touch("screen", "down", 1, x + 59 / self.vela.state().output["w"], y)
        self.vela.touch("screen", "up", 1)
        self.vela.wait_for(lambda _: "action " in self.app_events(), read_state=False, what="the second tap")
        self.assert_touch_serial(second)
        self.assert_opened(app, notification, "reply")
        self.vela.touch("screen", "up", 0)

    def test_touch_after_cancel_uses_the_new_serial(self):
        app = self.start_app("wayland", "--button")
        self.cover()
        self.add_touch()
        notification = self.notify("Try again")
        x, y = self.popup_point(65)
        offset = len(self.vela.log_text())
        # Qt can still have the cancel queued when Wayland dispatches
        # the next down. Only the second press should count.
        self.vela.touch("screen", "down", 0, x, y)
        self.vela.touch("screen", "cancel")
        self.vela.touch("screen", "down", 0, x, y)
        self.vela.touch("screen", "up", 0)
        self.assert_opened(app, notification, "reply")
        self.assert_touch_serial(offset, contact=1)

    def test_tap_on_the_body_while_holding_an_action(self):
        app = self.start_app("wayland", "--button")
        self.cover()
        self.add_touch()
        notification = self.notify("Tap above the button")
        x, y = self.popup_point(65)
        offset = len(self.vela.log_text())
        self.vela.touch("screen", "down", 0, x, y)
        self.vela.touch("screen", "down", 1, x, y - 44 / self.vela.state().output["h"])
        self.vela.touch("screen", "up", 1)
        self.assert_opened(app, notification)
        self.assert_touch_serial(offset, contact=1)
        self.vela.touch("screen", "up", 0)

    def test_first_contact_on_action_in_the_same_frame(self):
        app = self.start_app("wayland", "--button")
        self.cover()
        self.add_touch()
        notification = self.notify("First contact")
        x, y = self.popup_point(6)
        offset = len(self.vela.log_text())
        self.vela.touch("screen", "down", 0, x + 59 / self.vela.state().output["w"], y, "defer")
        self.vela.touch("screen", "down", 1, x, y)
        self.vela.touch("screen", "up", 0)
        self.assert_opened(app, notification, "reply")
        self.assert_touch_serial(offset)
        self.vela.touch("screen", "up", 1)

    def test_margin_released_with_the_action(self):
        app = self.start_app("wayland", "--button")
        self.add_touch()
        for action in (0, 1):
            with self.subTest(action=action):
                self.cover()
                notification = self.notify("Both fingers lifted")
                x, y = self.popup_point(6)
                reply = x + 59 / self.vela.state().output["w"]
                offset = len(self.vela.log_text())
                for finger in (0, 1):
                    self.vela.touch("screen", "down", finger, reply if finger == action else x, y)
                self.vela.touch("screen", "up", action, "defer")
                self.vela.touch("screen", "up", 1 - action)
                self.assert_opened(app, notification, "reply")
                self.assert_touch_serial(offset, contact=action)
                self.vela.wait_for(lambda s: not self.mapped(s, "vela-notifications"), what="the popup gone")
        self.check_desktop()

    def test_motion_past_tolerance(self):
        os.makedirs(os.path.dirname(self.vela.config_path()), exist_ok=True)
        with open(self.vela.config_path(), "a", encoding="utf-8") as file:
            file.write("touch-tolerance=4\n")
        self.vela.command("reload-config")
        self.start_app("wayland", "--button")
        other = self.cover()
        self.add_touch()
        self.notify("Move")
        for left in (210, 65):
            x, y = self.popup_point(left)
            self.vela.touch("screen", "down", 0, x, y)
            self.vela.touch("screen", "move", 0, x + 6 / self.vela.state().output["w"], y)
            self.vela.touch("screen", "up", 0)
            time.sleep(0.35)
            self.assertNotIn("action ", self.app_events())
            self.assertNotIn("token ", self.app_events())
            self.assertTrue(self.mapped(self.vela.state(), "vela-notifications"))
        self.assertEqual(self.vela.state()["focused"], other)

    def test_hold_in_center(self):
        self.start_app("wayland")
        self.cover()
        notification = self.notify("Dismiss")
        with self.input_session() as send:
            _, left, top = self.open_notification_center(send)
            self.add_touch()
            output = self.vela.state().output
            self.vela.touch("screen", "down", 0, (left + 145) / output["w"], (top + 100) / output["h"])
            time.sleep(0.65)
            self.assertNotIn("closed ", self.app_events())
            self.vela.touch("screen", "up", 0)
            self.vela.wait_for(lambda _: f"closed {notification} 2" in self.app_events(), read_state=False,
                               what="a held notification dismissed on release")
            self.assertNotIn("token ", self.app_events())
            self.assertNotIn("action ", self.app_events())

    def test_expiry_waits_for_the_last_finger(self):
        self.start_app("wayland", "--brief")
        self.add_touch()
        self.notify("Two contacts")
        x, y = self.popup_point(6)  # transparent margin
        self.vela.touch("screen", "down", 0, x, y)
        self.vela.touch("screen", "down", 1, x + 0.05, y)
        self.vela.touch("screen", "up", 0)
        time.sleep(1.6)
        self.assertTrue(self.mapped(self.vela.state(), "vela-notifications"))
        self.vela.touch("screen", "cancel")
        self.vela.wait_for(lambda s: not self.mapped(s, "vela-notifications"), what="the timer after the last finger")
        self.assertNotIn("action ", self.app_events())

    def check_center_opens(self, platform, touch=False):
        app = self.start_app(platform)
        self.cover()
        notification = self.notify("In the center")
        with self.input_session() as send:
            _, left, top = self.open_notification_center(send)
            if touch:
                self.add_touch()
                output = self.vela.state().output
                offset = len(self.vela.log_text())
                self.vela.touch("screen", "down", 0, (left + 145) / output["w"], (top + 100) / output["h"])
                self.vela.touch("screen", "up", 0)
            else:
                send("move", left + 145, top + 100, "sleep", 150, "click", "left")
            self.assert_opened(app, notification)
            if touch:
                self.assert_touch_serial(offset)
        self.vela.wait_for(lambda s: not self.mapped(s, "vela-notification-center"), timeout=8,
                           what="the notification center closed")
        # The center closing doesn't give the keyboard back to the other app.
        self.assertEqual(self.vela.state()["focused"], app)
        self.check_desktop()

    def test_center_opens_a_wayland_app(self):
        self.check_center_opens("wayland")

    def test_center_opens_an_x11_app(self):
        self.check_center_opens("xcb")

    def test_tapping_the_center_opens_a_wayland_app(self):
        self.check_center_opens("wayland", touch=True)

    def test_simultaneous_contacts_in_the_center(self):
        app = self.start_app("wayland")
        self.cover()
        notification = self.notify("In the center")
        with self.input_session() as send:
            _, left, top = self.open_notification_center(send)
            self.add_touch()
            output = self.vela.state().output
            offset = len(self.vela.log_text())
            self.vela.touch("screen", "down", 0, (left + 145) / output["w"], (top + 100) / output["h"], "defer")
            self.vela.touch("screen", "down", 1, (left + 75) / output["w"], (top + 30) / output["h"])
            self.vela.touch("screen", "up", 0)
            self.assert_opened(app, notification)
            self.assert_touch_serial(offset)
            self.vela.touch("screen", "up", 1)
        self.check_desktop()

    def test_a_click_opens_an_x11_app_once(self):
        """Neither a notification nor an old click lets it take the focus."""
        app = self.start_app("xcb")
        xid = re.search(r"^window (\d+)", self.app_events(), re.MULTILINE).group(1)

        def ask():
            subprocess.run([tool("vela-x11"), "--activate", xid], env=self.app_env, check=True)
            time.sleep(0.3)
        other = self.cover()
        notification = self.notify("Not clicked yet")
        self.vela.wait_for(lambda s: self.layer(s, "vela-notifications"), timeout=8, what="a popup")
        ask()
        self.assertEqual(self.vela.state()["focused"], other, "a notification alone raised its app")

        self.click_popup()
        self.assert_opened(app, notification)
        self.vela.command(f"window {other} activate")
        self.vela.wait_for(lambda s: s["focused"] == other, what="the other app focused again")
        ask()
        self.assertEqual(self.vela.state()["focused"], other, "one click raised the app twice")


class ChangingDiscovery(NotificationClient):
    change_surfaces = True

    def without_blur(self):
        mark = len(self.vela.log_text())
        self.surfaces.change(b"m")
        self.vela.wait_for(lambda _: re.search(r"ext_background_effect_manager_v1[@#]\d+\.destroy\(",
                                               self.vela.log_text()[mark:]), read_state=False,
                           what="blur manager removed")
        app = self.start_app("wayland")
        self.cover()
        return app

    def test_synchronous_token_during_dismissal(self):
        app = self.without_blur()
        notification = self.notify("Dismiss immediately")
        mark = len(self.vela.log_text())
        self.click_popup()
        self.assert_opened(app, notification)
        trace = self.vela.log_text()[mark:]
        self.assertNotIn(".get_background_effect(", trace)
        self.assertEqual(trace.count(".get_activation_token("), 1)
        self.assertNotIn(".refresh(", trace[:trace.index(".get_activation_token(")])
        self.check_desktop()

    def hold_match(self):
        app = self.without_blur()
        self.slow_animations()
        notification = self.notify("A late match")
        state = self.vela.wait_for(lambda s: self.layer(s, "vela-notifications"), timeout=8, what="a popup")
        popup = self.layer(state, "vela-notifications")
        time.sleep(0.9 * test_shell.TIME_SCALE)
        mark = len(self.vela.log_text())
        self.surfaces.change(b"n")
        self.vela.wait_for(lambda _: re.search(r"vela_surface_watch_v1[@#]\d+\.surface\(nil\)",
                                               self.vela.log_text()[mark:]),
                           read_state=False, what="the popup's discovery key became ambiguous")
        return app, notification, popup

    def click_while_pending(self, send, popup):
        mark = len(self.vela.log_text())
        send("move", popup["x"] + 100, popup["y"] + popup["h"] - 40, "sleep", 100, "click", "left")
        self.vela.wait_for(lambda _: len(re.findall(r"wl_pointer[@#]\d+\.button\(",
                                                    self.vela.log_text()[mark:])) >= 2,
                           read_state=False, interval=0.005, what="popup press and release")
        self.assertNotIn(".get_activation_token(", self.vela.log_text()[mark:])
        return mark

    def test_delayed_match_uses_the_click(self):
        app, notification, popup = self.hold_match()
        with self.input_session() as send:
            mark = self.click_while_pending(send, popup)
            self.surfaces.change(b"r")
            self.assert_opened(app, notification)
        trace = self.vela.log_text()[mark:]
        serials = re.findall(r"wl_pointer[@#]\d+\.button\((\d+),", trace)
        request = re.findall(r"xdg_activation_token_v1[@#]\d+\.set_serial\((\d+),", trace)
        self.assertEqual(len(request), 1)
        self.assertIn(request[0], serials[:2])
        self.check_desktop()

    def test_another_press_does_not_replace_the_click(self):
        app, notification, popup = self.hold_match()
        with self.input_session() as send:
            mark = self.click_while_pending(send, popup)
            # A second press goes to the same process, before discovery
            # answers. It supersedes the compositor's pointer grab.
            send("click", "middle")
            self.vela.wait_for(lambda _: len(re.findall(r"wl_pointer[@#]\d+\.button\(",
                                                        self.vela.log_text()[mark:])) >= 4,
                               read_state=False, interval=0.005, what="a later click in the shell")
            self.assertNotIn(".get_activation_token(", self.vela.log_text()[mark:])
            self.surfaces.change(b"r")
            self.vela.wait_for(lambda _: f"closed {notification} 2" in self.app_events(),
                               read_state=False, what="one action after the second click")
        trace = self.vela.log_text()[mark:]
        serials = re.findall(r"wl_pointer[@#]\d+\.button\((\d+),", trace)
        request = re.findall(r"xdg_activation_token_v1[@#]\d+\.set_serial\((\d+),", trace)
        self.assertEqual(request, [serials[0]])
        self.assertEqual(self.app_events().count(f"action {notification} default"), 1)
        self.assertNotEqual(self.vela.state()["focused"], app)

    def test_hidden_popup_cannot_lend_a_later_surface(self):
        app = self.without_blur()
        first = self.notify("End this showing")
        self.vela.wait_for(lambda s: self.layer(s, "vela-notifications"), what="a popup")
        mark = len(self.vela.log_text())
        self.surfaces.change(b"n")
        self.vela.wait_for(lambda _: re.search(r"vela_surface_watch_v1[@#]\d+\.surface\(nil\)",
                                               self.vela.log_text()[mark:]),
                           read_state=False, what="a pending surface")
        self.click_popup()
        self.vela.wait_for(lambda s: not self.layer(s, "vela-notifications"), what="popup hidden")
        self.surfaces.change(b"r")
        self.vela.wait_for(lambda _: f"closed {first} 2" in self.app_events(),
                           read_state=False, what="completed even without a match")
        self.assertNotIn(".get_activation_token(", self.vela.log_text()[mark:])
        self.assertEqual(self.app_events().count(f"action {first} default"), 1)
        second = self.notify("A different showing")
        self.click_popup()
        self.assert_opened(app, second)
        self.assertNotIn(f"token {first}", self.app_events())
        self.check_desktop()

    def test_seat_gone_before_a_late_match(self):
        _, notification, popup = self.hold_match()
        with self.input_session() as send:
            mark = self.click_while_pending(send, popup)
            self.surfaces.change(b"sr")
            self.vela.wait_for(lambda _: f"closed {notification} 2" in self.app_events(),
                               read_state=False, what="one action without a token after losing the seat")
        self.assertNotIn(".get_activation_token(", self.vela.log_text()[mark:])
        self.assertEqual(self.app_events().count(f"action {notification} default"), 1)
        self.assertNotIn(f"token {notification}", self.app_events())
        self.check_desktop()


if __name__ == "__main__":
    unittest.main()
