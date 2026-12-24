# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""A click on a notification opens the app that sent it (#449).

The real shell and a real app (tools/vela-notifier), on Wayland and on X11:
the click is what lets the app raise its window, and nothing else does.
"""

import os
import re
import socket
import subprocess
import time
import unittest

from harness import tool

import test_shell


class NotificationActivation(test_shell.RealShell):
    def prepare_shell(self):
        if not os.path.exists(tool("vela-notifier")):
            self.skipTest("vela-notifier not built (needs Qt Gui and D-Bus)")

    # ------------------------------------------------------------ the app --

    def start_app(self, platform):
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
            self.app = subprocess.Popen([tool("vela-notifier")], env=env, stdin=subprocess.PIPE,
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

    def assert_opened(self, window, notification):
        self.vela.wait_for(lambda s: s["focused"] == window and not s.window(window)["minimized"],
                           timeout=5, what="the notification's app in front")
        self.vela.wait_for(lambda _: f"closed {notification} 2" in self.app_events(), read_state=False,
                           what="the notification closed")
        events = [line for line in self.app_events().splitlines()
                  if re.match(rf"(token|action|closed) {notification}\b", line)]
        self.assertEqual(events, [f"token {notification}", f"action {notification} default",
                                  f"closed {notification} 2"])

    # ----------------------------------------------------------- the cases --

    def check_popup_opens(self, platform):
        app = self.start_app(platform)
        self.cover()
        notification = self.notify("Behind another window")
        self.click_popup()
        self.assert_opened(app, notification)

        with self.subTest("minimized"):
            self.cover()
            self.vela.command(f"window {app} minimize")
            self.vela.wait_for(lambda s: s.window(app)["minimized"], what="the app minimized")
            notification = self.notify("Minimized")
            self.click_popup()
            self.assert_opened(app, notification)

        with self.subTest("on another desktop"):
            self.vela.command("workspace new switch")
            self.cover()
            self.assertNotEqual(self.vela.state()["focused"], app)
            notification = self.notify("On another desktop")
            self.click_popup()
            self.assert_opened(app, notification)

        with self.subTest("behind a fullscreen app"):
            fullscreen = self.vela.open_window(command=[tool("vela-pattern"), "--fullscreen-parent", "500", "400"])
            self.vela.wait_for(lambda s: s["focused"] == fullscreen and s.window(fullscreen)["fullscreen"],
                               what="a fullscreen app")
            notification = self.notify("Over a fullscreen app")
            self.click_popup()
            self.assert_opened(app, notification)
        self.check_desktop()

    def test_popup_opens_a_wayland_app(self):
        self.check_popup_opens("wayland")

    def test_popup_opens_an_x11_app(self):
        self.check_popup_opens("xcb")

    def check_center_opens(self, platform):
        app = self.start_app(platform)
        self.cover()
        notification = self.notify("In the center")
        with self.input_session() as send:
            _, left, top = self.open_notification_center(send)
            send("move", left + 145, top + 100, "sleep", 150, "click", "left")
            self.assert_opened(app, notification)
        self.vela.wait_for(lambda s: not self.mapped(s, "vela-notification-center"), timeout=8,
                           what="the notification center closed")
        # The center closing doesn't give the keyboard back to the other app.
        self.assertEqual(self.vela.state()["focused"], app)
        self.check_desktop()

    def test_center_opens_a_wayland_app(self):
        self.check_center_opens("wayland")

    def test_center_opens_an_x11_app(self):
        self.check_center_opens("xcb")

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

    def test_only_a_process_can_be_allowed(self):
        """The shell waits for an answer, also to a line the compositor refuses."""
        def answer(text):
            with socket.socket(socket.AF_UNIX) as connection:
                connection.settimeout(5)
                connection.connect(self.vela.socket_path)
                connection.sendall(f"allow-activation {text}\n".encode())
                return connection.makefile().readline()
        self.assertEqual(answer("1234"), "ok\n")
        for text in ("0", "1", "-5", "12x", "99999999999", ""):
            with self.subTest(text):
                self.assertEqual(answer(text), "invalid\n")


if __name__ == "__main__":
    unittest.main()
