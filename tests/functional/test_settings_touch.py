# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""The touch pages in real Settings, with Vela's test devices (docs/touch.md §5.10)."""

import os
from pathlib import Path
import signal
import time
import unittest

from harness import PrivateBus, Session, TIME_SCALE
from test_session import child_compositor
from test_settings_text import SETTINGS
from test_touch import TouchSession


@unittest.skipUnless(os.path.exists(SETTINGS), "Settings not built (VELA_BUILD_SHELL=OFF)")
class SettingsSession(TouchSession):
    supervise = False

    def setUp(self):
        bus = self.enterContext(PrivateBus())
        self.vela = Session(size="1920x1080@120", supervise=self.supervise,
                            env={"DBUS_SESSION_BUS_ADDRESS": bus.address})
        self.vela.start()
        self.shell = self.vela.fake_shell()
        self.vela.input("move", 20, 20)

    def open(self, page="touchscreen"):
        env = dict(self.vela.client_env, QT_QPA_PLATFORM="wayland", QT_WAYLAND_RECONNECT="1" if self.supervise else "0",
                   WAYLAND_DEBUG="client", LC_ALL="C.UTF-8")
        self.log_path = self.vela.next_client_log()
        self.window = self.vela.open_focused(command=[SETTINGS, "--page", page], env=env, timeout=15)
        self.x, self.y, _, _ = self.frame(self.window)
        self.sleep(0.35)

    def setting(self, key):
        path = Path(self.vela.config_path())
        if not path.exists():
            return None
        return dict(line.split("=", 1) for line in path.read_text(encoding="utf-8").splitlines()
                    if "=" in line and not line.startswith("#")).get(key)

    def saved(self, key, value):
        self.vela.wait_for(lambda _: self.setting(key) == value, read_state=False, what=f"{key}={value}")

    def check_page(self):
        self.assertIn(self.window, [w["id"] for w in self.vela.state().windows])
        self.assertNotRegex(self.log(self.log_path), r"(?m)Touch\w+\.qml:\d+.*(Error|Unable to assign|Binding loop)")

    def toggle(self):
        self.vela.input("move", self.x + 1040, self.y + 145, "click", "left")
        self.sleep(0.25)


class TouchSettings(SettingsSession):
    def test_hotplug_while_disabled_and_back_on_with_a_mouse(self):
        self.write_config("touchscreen=no")
        self.vela.command("reload-config")
        self.vela.pen("add", "pen")
        self.open()

        self.toggle()  # A pen alone does not make the touchscreen page available.
        self.assertEqual(self.setting("touchscreen"), "no")
        self.vela.touch("add", "screen")
        self.wait_log(self.log_path, lambda text: ".get_touch(" in text, "Qt's touch device")
        self.sleep(0.2)
        self.toggle()
        self.saved("touchscreen", "yes")
        self.vela.touch("add", "other")
        self.vela.touch("screen", "remove")
        self.tap("other", self.x + 1040, self.y + 145)
        self.saved("touchscreen", "no")
        self.vela.touch("other", "remove")
        self.sleep(0.25)
        self.toggle()
        self.assertEqual(self.setting("touchscreen"), "no")
        self.vela.touch("add", "screen")
        self.sleep(0.25)
        self.toggle()
        self.saved("touchscreen", "yes")
        self.check_page()

    def test_gesture_change_and_flick_to_accessibility(self):
        self.vela.touch("add", "screen")
        self.open()
        # With one output, Right edge is the first choice on the page.
        self.tap("screen", self.x + 980, self.y + 260)
        self.sleep(0.3)
        self.tap("screen", self.x + 970, self.y + 336)
        self.saved("touchscreen-edge-right", "quick-settings")
        self.sleep(0.25)
        self.vela.touch("screen", "down", 0, 1, 0.5)
        self.vela.touch("screen", "move", 0, 0.8, 0.5)
        self.vela.touch("screen", "up", 0)
        self.shell.barrier()
        self.assertEqual(self.shell.received("quick-settings"), ["quick-settings"])
        self.assertFalse(self.shell.received("notification-center"))

        # Flick to the link below the fold. Open Accessibility > Touch,
        # enable the indicator and move the press-and-hold slider.
        self.vela.touch("screen", "down", 0, *self.at(self.x + 514, self.y + 655))
        for y in range(635, 265, -20):
            self.vela.touch("screen", "move", 0, *self.at(self.x + 514, self.y + y))
            time.sleep(0.018 * TIME_SCALE)
        self.vela.touch("screen", "up", 0)
        self.sleep(0.45)
        self.tap("screen", self.x + 516, self.y + 666)
        self.sleep(0.4)
        self.tap("screen", self.x + 1040, self.y + 436)
        self.saved("touch-indicator", "yes")
        self.tap("screen", self.x + 936, self.y + 219)
        self.vela.wait_for(lambda _: int(self.setting("touch-hold-time") or 0) > 500, read_state=False,
                           what="a longer hold time")
        self.assertEqual(self.setting("touchscreen-edge-right"), "quick-settings")
        self.check_page()

    def test_disabled_at_startup_with_an_unplugged_display(self):
        self.write_config("touchscreen=no", "touchscreen-output=HEADLESS-2")
        self.vela.command("reload-config")
        self.vela.touch("add", "screen")
        self.open()
        self.vela.input("move", self.x + 1040, self.y + 145, "click", "left")
        self.saved("touchscreen", "yes")
        self.vela.command("test-output add 1920x1080")
        self.vela.wait_for_log("screen mapped to HEADLESS-2")
        self.assertEqual(self.setting("touchscreen-output"), "HEADLESS-2")
        self.check_page()


class ReconnectedSettings(SettingsSession):
    supervise = True

    def test_the_touch_page_follows_the_new_seat(self):
        self.write_config("touchscreen=no")
        self.vela.command("reload-config")
        self.vela.touch("add", "old")
        self.open()
        settings = self.vela.clients[-1]
        self.wait_log(self.log_path, lambda text: ".get_touch(" in text, "the original touchscreen")

        # Kill only this test supervisor's compositor. Settings stays
        # running while Qt recreates its window on the new connection.
        old = child_compositor(self.vela.process.pid)
        self.assertIsNotNone(old)
        os.kill(old, signal.SIGKILL)
        self.vela.wait_for_log("vela-supervise: restarting it")
        state = self.vela.wait_for(lambda s: len(s.windows) == 1 and s["focused"], timeout=15,
                                   what="Settings after the restart", reconnect=True)
        self.assertNotIn(child_compositor(self.vela.process.pid), (None, old))
        self.assertIsNone(settings.poll())
        self.window = state["focused"]
        self.x, self.y, _, _ = self.vela.wait_still(self.window)
        self.sleep(0.35)
        self.toggle()  # No touchscreen on the new compositor yet.
        self.assertEqual(self.setting("touchscreen"), "no")
        offset = len(self.log(self.log_path))
        self.vela.touch("add", "new")
        self.wait_log(self.log_path, lambda text: ".get_touch(" in text[offset:], "the new touchscreen")
        self.sleep(0.25)
        self.toggle()
        self.saved("touchscreen", "yes")
        self.vela.touch("new", "remove")
        self.sleep(0.25)
        self.toggle()
        self.assertEqual(self.setting("touchscreen"), "yes")
        self.check_page()
        self.vela.input("key", "alt+F4")
        self.assertEqual(settings.wait(timeout=10 * TIME_SCALE), 0)
