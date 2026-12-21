# SPDX-License-Identifier: GPL-3.0-or-later
"""Optional window management and unchanged Simple defaults."""

import os
import unittest

from harness import Session, tool


class WindowManagement(unittest.TestCase):
    def setUp(self):
        self.vela = Session()
        self.vela.start()

    def tearDown(self):
        self.vela.stop()

    def configure(self, **keys):
        path = self.vela.config_path()
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as config:
            for key, value in keys.items():
                config.write(f"{key.replace('_', '-')}={value}\n")
        self.vela.command("reload-config")
        self.vela.state()

    def test_switch_placement_live(self):
        out = self.vela.state().output
        center = (out["x"] + (out["w"] - 400) // 2, out["y"] + (out["h"] - 300) // 2)
        first = self.vela.open_window(400, 300)
        self.assertEqual(self.vela.wait_still(first)[:2], center)
        self.vela.close_window(first)
        self.configure(window_placement="smart", window_gap=20)
        second = self.vela.open_window(400, 300)
        self.assertEqual(self.vela.wait_still(second)[:2], (out["x"] + 20, out["y"] + 20))
        self.vela.close_window(second)
        self.configure(window_placement="simple", window_gap=20, window_placement_shortcuts="yes")
        third = self.vela.open_focused(400, 300)
        self.assertEqual(self.vela.wait_still(third)[:2], center)
        self.vela.keys("super+s")
        self.vela.wait_for(lambda s: (s.window(third)["x"], s.window(third)["y"])
            == (out["x"] + 20, out["y"] + 20))

    def test_smart_placement_and_shortcuts(self):
        self.configure(window_placement="smart", window_gap=12, window_placement_shortcuts="yes")
        out = self.vela.state().output
        first = self.vela.open_window(400, 300)
        second = self.vela.open_focused(400, 300)
        a, b = self.vela.wait_still(first), self.vela.wait_still(second)
        self.assertEqual(a[:2], (out["x"] + 12, out["y"] + 12))
        self.assertEqual(b[:2], (a[0] + a[2] + 12, a[1]))
        self.vela.keys("super+c")
        centered = (out["x"] + (out["w"] - 400 + 1) // 2, out["y"] + (out["h"] - 300 + 1) // 2)
        self.vela.wait_for(lambda s: (s.window(second)["x"], s.window(second)["y"]) == centered)
        self.vela.keys("super+s")
        self.vela.wait_for(lambda s: (s.window(second)["x"], s.window(second)["y"]) == b[:2])

    def test_gaps_opt_in_and_live_reload(self):
        out = self.vela.state().output
        window = self.vela.open_focused()
        self.vela.keys("super+Up")
        self.vela.wait_for(lambda s: s.window(window)["maximized"] and s.window(window)["w"] == out["w"])
        self.configure(window_placement="smart", window_gap=20, window_gaps_maximized="yes", window_gaps_tiled="yes")
        self.vela.wait_for(lambda s: s.window(window)["w"] == out["w"] - 40)
        self.assertEqual(self.vela.wait_still(window), (out["x"] + 20, out["y"] + 20, out["w"] - 40, out["h"] - 40))
        self.vela.keys("super+Down")
        self.vela.keys("super+Left")
        self.vela.wait_for(lambda s: s.window(window)["snap"] == [0, 0, 6, 12])
        self.assertEqual(self.vela.wait_still(window), (out["x"] + 20, out["y"] + 20, out["w"] // 2 - 30, out["h"] - 40))
        self.configure(window_placement="simple", window_gap=20, window_gaps_maximized="yes", window_gaps_tiled="yes")
        self.vela.wait_for(lambda s: s.window(window)["w"] == out["w"] // 2)
        self.assertEqual(self.vela.wait_still(window), (out["x"], out["y"], out["w"] // 2, out["h"]))

    def test_gapped_restore_keeps_client_shadow_origin(self):
        self.configure(window_placement="smart", window_gap=16,
                       window_gaps_tiled="yes", window_gaps_maximized="yes")
        window = self.vela.open_focused(command=[tool("vela-pattern"), "--shadow-margins", "401", "301"])
        before = self.vela.wait_still(window)
        self.assertEqual(before[2:], (401, 301))
        out = self.vela.state().output
        for enter, leave, size in (("Left", "Right", (out["w"] // 2 - 24, out["h"] - 32)),
                                   ("Up", "Down", (out["w"] - 32, out["h"] - 32))):
            with self.subTest(enter=enter):
                self.vela.keys(f"super+{enter}")
                self.assertEqual(self.vela.wait_still(window),
                                 (out["x"] + 16, out["y"] + 16, *size))
                self.vela.keys(f"super+{leave}")
                self.assertEqual(self.vela.wait_still(window), before)

    def test_custom_shortcut_takes_precedence(self):
        shell = self.vela.fake_shell()
        self.configure(window_placement="simple", window_placement_shortcuts="yes")
        with open(self.vela.config_path("shortcuts.conf"), "w") as config:
            config.write("Super+s=command true\n")
        self.vela.command("reload-config")
        self.vela.state()
        window = self.vela.open_focused(400, 300)
        before = self.vela.wait_still(window)
        self.vela.keys("super+s")
        shell.wait_for("shortcut ", containing="Super+s")
        self.assertEqual(self.vela.wait_still(window), before)

    def test_fullscreen_is_not_gapped(self):
        self.configure(window_placement="smart", window_gap=32,
                       window_gaps_tiled="yes", window_gaps_maximized="yes",
                       window_placement_shortcuts="yes")
        out = self.vela.state().output
        window = self.vela.open_focused(command=[tool("vela-pattern"), "--fullscreen-parent", "640", "480"])
        self.vela.wait_for(lambda s: s.window(window)["fullscreen"])
        expected = (out["x"], out["y"], out["w"], out["h"])
        self.assertEqual(self.vela.wait_still(window), expected)
        self.vela.keys("super+s", "super+c")
        self.assertEqual(self.vela.wait_still(window), expected)
        self.assertTrue(self.vela.state().window(window)["fullscreen"])

    def test_destination_workspace_toggle(self):
        self.configure(window_placement="smart")
        first = self.vela.open_window(400, 300)
        self.vela.wait_still(first)
        self.vela.command("workspace new")
        self.vela.command(f"window {first} move-to 1")
        self.vela.wait_for(lambda s: s.window(first)["workspace"] == 1)
        self.vela.wait_still(first)
        second = self.vela.open_window(400, 300)
        self.vela.wait_still(second)
        self.vela.command(f"window {second} move-to 1")
        s = self.vela.wait_for(lambda s: s.window(second)["workspace"] == 1)
        a, b = s.window(first), s.window(second)
        self.assertEqual((b["x"], b["y"]), (a["x"] + a["w"] + 16, a["y"]))
        self.configure(window_placement="smart", window_place_on_workspace="no")
        third = self.vela.open_window(400, 300)
        before = self.vela.wait_still(third)
        self.vela.command(f"window {third} move-to 1")
        self.vela.wait_for(lambda s: s.window(third)["workspace"] == 1)
        self.assertEqual(self.vela.wait_still(third), before)
