# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""The real shell, on the display where the gesture started (docs/touch.md §5.7–§5.8)."""

import os
import time

from harness import TIME_SCALE
import test_shell
from test_touch import device_point


class TouchShell(test_shell.RealShell):
    def config(self, *settings):
        os.makedirs(os.path.dirname(self.vela.config_path()), exist_ok=True)
        with open(self.vela.config_path(), "a", encoding="utf-8") as file:
            file.writelines(line + "\n" for line in settings)
        self.vela.command("reload-config")

    def edge(self, x, y, transform=0):
        self.vela.touch("screen", "down", 0, *device_point(x, y, transform))
        self.vela.touch("screen", "move", 0, *device_point(0.5, 0.5, transform))
        self.vela.touch("screen", "up", 0)

    def panel_on(self, name, output):
        self.vela.wait_for(lambda s: self.layer(s, name) and self.layer(s, name)["output"] == output
                           and s["focusedLayer"] == name, what=f"{name} focused on {output}")

    def check_panel(self, name, key, x, y):
        self.vela.open_focused()
        self.secondary_output("normal", side="right")
        self.config("touchscreen-output=HEADLESS-2", "touchscreen-edge-top=quick-settings")
        self.vela.touch("add", "screen")
        self.vela.wait_for_log("screen mapped to HEADLESS-2")
        with self.input_session() as send:
            send("key", key)
            self.panel_on(name, "HEADLESS-1")
            self.edge(x, y)
            self.panel_on(name, "HEADLESS-2")
            self.edge(x, y)
            self.vela.wait_for(lambda s: not self.mapped(s, name), what=f"{name} closed by the same gesture")
            # Leave the window and pointer on 1. The next open still goes to 2.
            self.edge(x, y)
            self.panel_on(name, "HEADLESS-2")
            self.config("touchscreen-output=HEADLESS-1")
            self.vela.wait_for_log("screen mapped to HEADLESS-1")
            self.edge(x, y)
            self.panel_on(name, "HEADLESS-1")
            send("key", "Escape")
            self.vela.wait_for(lambda s: not self.mapped(s, name), what=f"{name} closed with Escape")
        self.check_desktop()

    def test_move_start_to_the_touched_screen(self):
        self.check_panel("vela-start-menu", "super", 0.5, 1)

    def test_move_quick_settings_to_the_touched_screen(self):
        self.check_panel("vela-quick-settings", "super+a", 0.5, 0)

    def test_move_notifications_to_the_touched_screen(self):
        self.check_panel("vela-notification-center", "super+n", 1, 0.5)

    def test_move_task_view_to_the_touched_screen(self):
        self.check_panel("vela-task-view", "super+Tab", 0, 0.5)

    def test_start_changes_display_during_exit(self):
        self.secondary_output("90", scale=1.25, side="right")
        self.config("touchscreen-output=HEADLESS-2", "animation-duration=300")
        self.vela.touch("add", "screen")
        with self.input_session() as send:
            send("key", "super")
            self.panel_on("vela-start-menu", "HEADLESS-1")
            send("key", "Escape")
            self.edge(0.5, 1, 1)
            self.panel_on("vela-start-menu", "HEADLESS-2")
            time.sleep(0.8 * TIME_SCALE)
            self.panel_on("vela-start-menu", "HEADLESS-2")
        self.check_desktop()

    def test_three_fingers_on_the_desktop_after_a_shell_restart(self):
        self.vela.touch("add", "screen")
        for restart in (False, True):
            if restart:
                self.shell.terminate()
                self.shell.wait(timeout=5 * TIME_SCALE)
                self.vela.wait_for(lambda s: not self.mapped(s, "vela-taskbar"), what="the old shell gone")
                self.start_shell()
            with self.input_session() as send:
                for i in range(3):
                    self.vela.touch("screen", "down", i, 0.4 + i * 0.05, 0.7)
                for i in range(3):
                    self.vela.touch("screen", "move", i, 0.4 + i * 0.05, 0.4)
                for i in range(3):
                    self.vela.touch("screen", "up", i)
                self.panel_on("vela-task-view", "HEADLESS-1")
                send("key", "Escape")
                self.vela.wait_for(lambda s: not self.mapped(s, "vela-task-view"), what="Task View closed")
            self.check_desktop()
