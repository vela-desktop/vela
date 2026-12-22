# SPDX-License-Identifier: GPL-3.0-or-later
"""Optional window management and unchanged Simple defaults."""

import json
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

    def test_snap_assist_gap_update(self):
        shell = self.vela.fake_shell()
        self.configure(window_placement="smart", window_gap=16, window_gaps_tiled="yes")
        self.vela.open_window(400, 300)
        self.vela.open_focused(400, 300)
        self.vela.keys("super+Left")
        offer = json.loads(shell.wait_for("snap-assist ", containing='"gap":16').split(" ", 1)[1])
        self.assertEqual(offer["grid"]["scale"], 1)
        self.assertEqual(offer["grid"]["x"][6], 960)
        shell.clear()

        # Maximized-only changes must not invalidate an unchanged tile gap.
        self.configure(window_placement="smart", window_gap=16,
                       window_gaps_tiled="yes", window_gaps_maximized="yes")
        shell.barrier()
        self.assertEqual(shell.received("snap-assist-gap "), [])

        self.configure(window_placement="smart", window_gap=20,
                       window_gaps_tiled="yes", window_gaps_maximized="yes")
        self.assertEqual(shell.wait_for("snap-assist-gap "), "snap-assist-gap 20")
        shell.clear()
        self.configure(window_placement="simple", window_gap=20,
                       window_gaps_tiled="yes", window_gaps_maximized="yes")
        self.assertEqual(shell.wait_for("snap-assist-gap "), "snap-assist-gap 0")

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


class SnapPreviewReload(unittest.TestCase):
    def test_gap_reload_updates_active_preview(self):
        with Session(env={"VELA_DEBUG_ANIMATION": "1"}) as vela:
            out = vela.state().output
            window = vela.open_focused(400, 300, decorated=True)
            x, y, _, _ = vela.wait_still(window)
            x, y = x + 200, y + 16
            center_x = out["x"] + out["w"] / 4
            center_y = out["y"] + out["h"] / 2

            def preview_at(cx):
                geometry = f"geometry {cx:.3f} {center_y:.3f}"
                return any("animation: snap-preview #" in line and geometry in line
                           for line in vela.log_text().splitlines())

            with vela.input_session() as send:
                send("move", x, y, "sleep", "50", "down", "sleep", "50", "move", x, y + 10,
                     "sleep", "50", "move", out["x"], int(center_y))
                vela.wait_for(lambda _: preview_at(center_x), read_state=False, what="the original snap preview")

                path = vela.config_path()
                os.makedirs(os.path.dirname(path), exist_ok=True)
                with open(path, "w") as config:
                    config.write("window-placement=smart\nwindow-gap=20\nwindow-gaps-tiled=yes\n")
                vela.command("reload-config")
                # The preview must move before any further pointer event.
                # A 20px exterior and 10px interior inset shift its center by 5px.
                vela.wait_for(lambda _: preview_at(center_x + 5), read_state=False,
                              what="the updated snap preview")
                send("up")
            self.assertEqual(vela.wait_still(window),
                             (out["x"] + 20, out["y"] + 20, out["w"] // 2 - 30, out["h"] - 40))


class SnapAssistPhysicalGrid(unittest.TestCase):
    def test_fractional_dividers_in_offer(self):
        with Session(scale=1.75) as vela:
            shell = vela.fake_shell()
            vela.open_window(400, 300)
            vela.open_focused(400, 300)
            vela.keys("super+Left")
            offer = json.loads(shell.wait_for("snap-assist ").split(" ", 1)[1])
            grid = offer["grid"]
            self.assertEqual(grid["scale"], 1.75)
            self.assertEqual(len(grid["x"]), 13)
            self.assertEqual(len(grid["y"]), 13)
            self.assertEqual(grid["x"][0], 0)
            # vela_snap_edge moves the midpoint by one pixel at this scale.
            self.assertEqual(grid["x"][6], 961)
            self.assertEqual(grid["x"][-1], 1920)
            self.assertEqual(grid["y"][0], 0)
            self.assertEqual(grid["y"][-1], 1080)

    def test_output_resize_invalidates_offer(self):
        with Session() as vela:
            shell = vela.fake_shell()
            vela.open_window(400, 300)
            vela.open_focused(400, 300)
            vela.keys("super+Left")
            offer = json.loads(shell.wait_for("snap-assist ").split(" ", 1)[1])
            shell.clear()
            vela.randr("--output", offer["output"], "--mode", "1367x769")
            self.assertEqual(shell.wait_for("snap-assist-output-changed "),
                             "snap-assist-output-changed " + offer["output"])
