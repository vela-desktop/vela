# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Several outputs: hot plugged and unplugged, each with its own scale; the
windows of an output that goes away move to another and return to their place
when the output comes back (vela_views_check_outputs); scale and position
chosen as Settings > Display does (wlr-output-management)."""

import os
import re
import signal
import subprocess
import unittest

from harness import BUILD, Session, tool


class NarrowOutput(unittest.TestCase):
    def test_fullscreen_on_one_unit_output(self):
        with Session(size="1x900@60") as vela:
            window = vela.open_window(command=[tool("vela-pattern"), "--fullscreen-parent", "640", "480"])
            self.assertEqual(vela.wait_still(window), (0, 0, 1, 900))
            vela.command("test-output add 1920x1080")
            vela.wait_for(lambda s: len(s["outputs"]) == 2, what="a neighbor at x=1")
            self.assertEqual(vela.wait_still(window), (0, 0, 1, 900))


class Outputs(unittest.TestCase):
    def setUp(self):
        self.vela = Session(scale="HEADLESS-1=1,HEADLESS-2=1.5", size="1920x1080@60")
        self.vela.start()

    def tearDown(self):
        self.vela.stop()

    def add_second(self):
        self.vela.command("test-output add 1920x1080")
        return self.vela.wait_for(lambda s: len(s["outputs"]) == 2, what="two outputs")

    def open_transient_pair(self, maximized=False):
        # The child is a real xdg_toplevel with set_parent, NOT an xdg_popup.
        # Wait for the mapped parent before moving it during the delay.
        options = [tool("vela-pattern"), "--transient-delay", "4000"]
        if maximized:
            options.append("--transient-maximized")
        options += ["360", "260"]
        parent = self.vela.open_window(command=options)
        return parent

    def move_window_to_second(self, window, output):
        start = self.vela.state().window(window)
        grab_x, grab_y = start["x"] + 50, start["y"] + 50
        target_x, target_y = output["x"] + 200, output["y"] + 200
        self.vela.input("move", grab_x, grab_y, "keydown", "super", "down", "sleep", "50",
                        "move", (grab_x + target_x) // 2, (grab_y + target_y) // 2, "sleep", "50",
                        "move", target_x, target_y, "sleep", "100", "up", "keyup", "super")
        self.vela.wait_for(lambda s: s.window(window)["output"] == "HEADLESS-2",
                           what="transient parent moved to output B")

    def child_of(self, parent):
        state = self.vela.wait_for(
            lambda s: any(w["id"] != parent for w in s.windows),
            timeout=10, what="mapped XDG transient child")
        child = next(w["id"] for w in state.windows if w["id"] != parent)
        return state, child

    def test_state_reports_each_outputs_mode_and_refresh(self):
        # For Vela Report's live state (docs/reporting.md §5).
        self.add_second()
        outputs = {o["name"]: o for o in self.vela.state()["outputs"]}
        for name in ("HEADLESS-1", "HEADLESS-2"):
            self.assertEqual((outputs[name]["modeWidth"], outputs[name]["modeHeight"]), (1920, 1080))
            self.assertFalse(outputs[name]["adaptiveSync"])
            # Which cursor each output shows (docs/renderer.md, "Hardware
            # cursor"). wlroots' headless outputs accept any cursor buffer as
            # if they had a cursor plane; the dedicated cursor buffers are
            # only for DRM outputs.
            cursor, buffers = outputs[name]["cursor"], outputs[name]["cursorBuffers"]
            self.assertIn((cursor, buffers), (("none", "none"), ("none", "ordinary"), ("hardware", "ordinary")))
        self.assertIn("hardware", [outputs[name]["cursor"] for name in outputs])
        self.assertEqual(outputs["HEADLESS-1"]["refreshMhz"], 60000) # 1920x1080@60
        self.assertEqual(outputs["HEADLESS-2"]["refreshMhz"], 0) # added without a refresh rate
        self.assertEqual(outputs["HEADLESS-2"]["w"], 1280) # logical, at 1.5

    def test_transient_follows_parent_not_cursor_and_uses_output_scale(self):
        state = self.add_second()
        second = next(o for o in state["outputs"] if o["name"] == "HEADLESS-2")
        parent = self.open_transient_pair()
        self.move_window_to_second(parent, second)
        # Leave the pointer on A: a child must still map on its parent's B.
        self.vela.input("move", 100, 100)
        state, child = self.child_of(parent)
        self.assertEqual(state.window(child)["output"], "HEADLESS-2")
        # A same-client transient still opens in the middle of the output,
        # even though its parent is off center.
        x, y, w, h = self.vela.wait_still(child)
        self.assertEqual((x, y), (second["x"] + (second["w"] - w) // 2, second["y"] + (second["h"] - h) // 2))

    def test_initially_maximized_transient_uses_parent_output_dimensions(self):
        state = self.add_second()
        second = next(o for o in state["outputs"] if o["name"] == "HEADLESS-2")
        log = self.vela.next_client_log()
        parent = self.open_transient_pair(maximized=True)
        self.move_window_to_second(parent, second)
        self.vela.input("move", 100, 100)
        state, child = self.child_of(parent)
        dialog = state.window(child)
        self.assertEqual(dialog["output"], "HEADLESS-2")
        self.assertTrue(dialog["maximized"])
        self.assertEqual((dialog["x"], dialog["y"], dialog["w"], dialog["h"]),
                         (second["x"], second["y"], second["w"], second["h"]))
        with open(log, encoding="utf-8") as handle:
            client_log = handle.read()
        configures = [
            (int(width), int(height))
            for width, height in re.findall(r"^vela-pattern: transient configure (\d+)x(\d+)$", client_log, re.MULTILINE)
        ]
        self.assertTrue(configures, f"no transient configure logged:\n{client_log}")
        self.assertEqual(configures[0], (second["w"], second["h"]))

    def start_delayed_maximized_on_second(self):
        state = self.add_second()
        second = next(o for o in state["outputs"] if o["name"] == "HEADLESS-2")
        self.vela.input("move", second["x"] + 200, second["y"] + 200)
        log = self.vela.next_client_log()
        with open(log, "w", encoding="utf-8") as handle:
            proc = subprocess.Popen(
                [tool("vela-pattern"), "--maximized", "--first-commit-delay", "400", "360", "260"],
                env=self.vela.client_env,
                stdout=handle,
                stderr=subprocess.STDOUT,
            )
        self.vela.clients.append(proc)
        expected_configure = f"vela-pattern: initial configure {second['w']}x{second['h']}"
        self.vela.wait_for_client_log(log, lambda text: expected_configure in text, expected_configure)
        return second, log

    def test_initially_maximized_window_keeps_initial_output_when_cursor_moves(self):
        second, log = self.start_delayed_maximized_on_second()
        # Move the cursor back to HEADLESS-1 before the first buffer commits.
        self.vela.input("move", 100, 100)
        state = self.vela.wait_for(lambda s: len(s.windows) == 1, what="initially maximized window mapped")
        window = state.windows[0]
        self.assertEqual(window["output"], "HEADLESS-2")
        self.assertTrue(window["maximized"])
        self.assertEqual(
            (window["x"], window["y"], window["w"], window["h"]),
            (second["x"], second["y"], second["w"], second["h"]),
        )
        with open(log, encoding="utf-8") as handle:
            client_log = handle.read()
        configures = [
            (int(width), int(height))
            for width, height in re.findall(
                r"^vela-pattern: initial configure (\d+)x(\d+)$", client_log, re.MULTILINE
            )
        ]
        self.assertTrue(configures, f"no initial configure logged:\n{client_log}")
        self.assertEqual(configures[0], (second["w"], second["h"]))
        self.assertNotIn("1920x1080 logical", client_log)

    def test_initially_maximized_window_falls_back_when_initial_output_unplugs(self):
        self.start_delayed_maximized_on_second()
        self.vela.command("test-output remove HEADLESS-2")
        self.vela.wait_for(lambda s: len(s["outputs"]) == 1, what="HEADLESS-2 removed")
        state = self.vela.wait_for(
            lambda s: len(s.windows) == 1
            and s.windows[0]["output"] == "HEADLESS-1"
            and (s.windows[0]["w"], s.windows[0]["h"]) == (1920, 1080),
            what="initially maximized window fell back to HEADLESS-1",
        )
        window = state.windows[0]
        self.assertTrue(window["maximized"])
        self.assertEqual((window["x"], window["y"], window["w"], window["h"]), (0, 0, 1920, 1080))

    def test_stationary_window_redraws_at_each_committed_scale(self):
        log = self.vela.next_client_log()
        self.vela.open_window(320, 240)
        for scale in (1.25, 1.5, 1.75, 2, 1):
            with self.subTest(scale=scale):
                start = os.path.getsize(log)
                self.vela.randr("--output", "HEADLESS-1", "--scale", scale)
                expected = f"scale {round(120 * scale)}/120, buffer {round(320 * scale)}x{round(240 * scale)}"
                self.vela.wait_for_client_log(log, lambda text: expected in text[start:], expected)

    def test_fullscreen_follows_scale_changes(self):
        window = self.vela.open_window(command=[tool("vela-pattern"), "--fullscreen-parent", "640", "480"])
        for scale in (1.25, 1.5, 1, 2):
            if scale == 2:
                # The old frame's center lands on the second output at
                # 200%. The pointer there cannot identify the first either.
                self.add_second()
                self.vela.input("move", 2100, 300)
            self.vela.randr("--output", "HEADLESS-1", "--scale", scale)
            self.vela.wait_for(lambda s: s.output["scale"] == scale and s.window(window)["fullscreen"]
                               and s.window(window)["output"] == "HEADLESS-1"
                               and all(s.window(window)[k] == s.output[k] for k in ("x", "y", "w", "h")),
                               what=f"fullscreen geometry at scale {scale}")

    def test_fullscreen_scale_rollback_before_client_commit(self):
        log = self.vela.next_client_log()
        window = self.vela.open_window(command=[tool("vela-pattern"), "--fullscreen-parent", "640", "480"])
        client = self.vela.clients[-1]
        start = os.path.getsize(log)
        client.send_signal(signal.SIGSTOP)
        try:
            self.vela.randr("--output", "HEADLESS-1", "--scale", 1.5)
            self.vela.randr("--output", "HEADLESS-1", "--scale", 1)
        finally:
            client.send_signal(signal.SIGCONT)
        # The old frame already fills the screen. Wait until the client
        # has drawn both configures before checking the final geometry.
        self.vela.wait_for_client_log(log, lambda text: "1920x1080 logical" in
                                      text[start:].partition("1280x720 logical")[2],
                                      "the fullscreen client drawing the rollback after the resize")
        self.assertEqual(self.vela.wait_still(window), (0, 0, 1920, 1080))

    def test_fullscreen_survives_swapping_outputs(self):
        self.vela.command("test-output add 1920x900")
        self.vela.wait_for(lambda s: len(s["outputs"]) == 2, what="second output")
        self.vela.randr("--output", "HEADLESS-2", "--scale", 1)
        command = [tool("vela-pattern"), "--fullscreen-parent", "640", "480"]
        self.vela.input("move", 500, 300)
        first = self.vela.open_window(command=command)
        self.vela.input("move", 2400, 300)
        second = self.vela.open_window(command=command)
        # The two outputs trade origins. Each client must keep its own
        # height even while the other output occupies its old coordinates.
        self.vela.randr("--output", "HEADLESS-2", "--pos", "-1920,0")
        self.assertEqual(self.vela.wait_still(first), (1920, 0, 1920, 1080))
        self.assertEqual(self.vela.wait_still(second), (0, 0, 1920, 900))

    def test_restore_after_scaling_keeps_the_window_reachable(self):
        window = self.vela.open_window(320, 240, decorated=True)
        frame = self.vela.state().window(window)
        self.vela.input("move", frame["x"] + 50, frame["y"] + 50, "keydown", "super", "down",
                        "move", 1580, 780, "up", "keyup", "super")
        self.vela.wait_for(lambda s: s.window(window)["x"] > 1400, what="near the bottom right")
        self.vela.keys("super+up")
        self.vela.wait_for(lambda s: s.window(window)["w"] == 1920, what="maximized")
        self.vela.randr("--output", "HEADLESS-1", "--scale", "1.5")
        self.vela.wait_for(lambda s: s.window(window)["w"] == 1280, what="maximized at 150%")
        self.vela.keys("super+down")
        state = self.vela.wait_for(lambda s: s.window(window)["w"] == frame["w"], what="normal size")
        restored = state.window(window)
        self.assertLessEqual(restored["x"] + restored["w"], state.output["w"])
        self.assertLessEqual(restored["y"] + restored["h"], state.output["h"])

    def test_restore_fits_after_scaling_even_when_center_remains_visible(self):
        window = self.vela.open_window(1600, 900, decorated=True)
        self.vela.keys("super+up")
        self.vela.wait_for(lambda s: s.window(window)["w"] == 1920, what="maximized")
        self.vela.randr("--output", "HEADLESS-1", "--scale", 1.5)
        self.vela.wait_for(lambda s: s.window(window)["w"] == 1280, what="maximized at 150%")
        self.vela.keys("super+down")
        self.vela.wait_for(lambda s: not s.window(window)["maximized"], what="restored")
        self.assertEqual(self.vela.wait_still(window), (0, 0, 1280, 720))

    def test_recovered_window_covers_fullscreen(self):
        self.add_second()
        self.vela.randr("--output", "HEADLESS-2", "--pos", "0,1080")
        self.vela.input("move", 400, 1200)
        game = self.vela.open_focused(command=[tool("vela-pattern"), "--fullscreen-parent", "640", "480"])
        self.vela.input("move", 400, 300)
        window = self.vela.open_focused(command=[tool("vela-pattern"), "--keep-size", "400", "1160"])
        x, y, w, h = self.vela.wait_still(window)
        # During the drag this window clears the lower monitor, allowing
        # its fullscreen game back in front. Recovery overlaps it again.
        with self.vela.input_session() as send:
            send("move", x + 150, y + 200, "keydown", "super", "down", "move", x + 150, 100)
            self.vela.wait_for(lambda s: s.window(window)["y"] == -100, what="above the lower monitor")
            send("up", "keyup", "super")
        self.assertEqual(self.vela.wait_still(window), (x, 0, w, h))
        self.vela.input("move", x + 50, 1120, "click")
        state = self.vela.state()
        self.assertTrue(state.window(game)["fullscreen"])
        self.assertEqual(state["focused"], window)

    def straddle_upper_output(self):
        window = self.vela.open_focused(400, 300, decorated=True)
        self.add_second()
        self.vela.randr("--output", "HEADLESS-2", "--scale", "1", "--pos", "0,-1080")
        x, y, w, h = self.vela.wait_still(window)
        self.vela.input("move", x + 150, y + 200, "keydown", "super", "down",
                        "move", x + 150, 1200, "up", "keyup", "super")
        # The title is on the upper output, the center on the lower one.
        self.assertEqual(self.vela.wait_still(window), (x, 1000, w, h))
        return window, (x, 0, w, h)

    def test_title_reachable_after_upper_output_removed(self):
        window, expected = self.straddle_upper_output()
        self.vela.randr("--output", "HEADLESS-2", "--off")
        self.assertEqual(self.vela.wait_still(window), expected)

    def test_restore_after_upper_output_removed(self):
        window, expected = self.straddle_upper_output()
        self.vela.keys("super+up")
        self.vela.wait_for(lambda s: s.window(window)["maximized"], what="maximized on the lower output")
        self.vela.randr("--output", "HEADLESS-2", "--off")
        self.vela.keys("super+down")
        self.vela.wait_for(lambda s: not s.window(window)["maximized"], what="restored")
        self.assertEqual(self.vela.wait_still(window), expected)

    def test_restore_preserves_a_frame_spanning_two_outputs(self):
        self.add_second()
        window = self.vela.open_window(400, 300)
        x, y, w, h = self.vela.wait_still(window)
        self.vela.input("move", x + w // 2, y + h // 2, "keydown", "super", "down",
                        "move", 1800, 400, "sleep", 100, "up", "keyup", "super")
        normal = self.vela.wait_still(window)
        self.assertTrue(normal[0] < 1920 < normal[0] + normal[2])
        self.vela.keys("super+up")
        self.vela.wait_for(lambda s: s.window(window)["maximized"], what="maximized")
        self.vela.keys("super+down")
        self.vela.wait_for(lambda s: not s.window(window)["maximized"], what="restored")
        self.assertEqual(self.vela.wait_still(window), normal)

    def test_resnap_uses_the_restored_center_before_the_client_redraws(self):
        self.add_second()
        window = self.vela.open_focused(400, 300)
        x, y, w, h = self.vela.wait_still(window)
        self.vela.input("move", x + w // 2, y + h // 2, "keydown", "super", "down",
                        "move", 1800, 400, "sleep", 100, "up", "keyup", "super")
        normal = self.vela.wait_still(window)
        # A stale 960-wide tile at the restored position would have its
        # center on the second output instead of the first.
        self.assertLess(normal[0] + w // 2, 1920)
        self.assertGreater(normal[0] + 480, 1920)
        self.vela.keys("super+Left")
        self.assertEqual(self.vela.wait_still(window), (0, 0, 960, 1080))
        client = self.vela.clients[-1]
        client.send_signal(signal.SIGSTOP)
        try:
            self.vela.input("key", "super+Right", "key", "super+Right")
            self.vela.wait_for(lambda s: s.window(window)["snap"] == [6, 0, 12, 12], what="resnapped")
        finally:
            client.send_signal(signal.SIGCONT)
        self.assertEqual(self.vela.wait_still(window), (960, 0, 960, 1080))
        self.vela.keys("super+Left")
        self.assertEqual(self.vela.wait_still(window), normal)

    def test_hotplug_with_its_own_scale(self):
        state = self.add_second()
        scales = {output["name"]: output["scale"] for output in state["outputs"]}
        self.assertEqual(scales, {"HEADLESS-1": 1, "HEADLESS-2": 1.5})
        second = next(o for o in state["outputs"] if o["name"] == "HEADLESS-2")
        self.assertEqual((second["w"], second["h"]), (1280, 720)) # 1920x1080 at 150%
        self.vela.command("test-output remove HEADLESS-2")
        self.vela.wait_for(lambda s: len(s["outputs"]) == 1, what="one output again")

    def test_unplugging_the_middle_output_closes_the_gap(self):
        state = self.add_second()
        second = next(o for o in state["outputs"] if o["name"] == "HEADLESS-2")
        self.vela.command("test-output add 1920x1080")
        state = self.vela.wait_for(lambda s: len(s["outputs"]) == 3, what="three outputs")
        third = next(o for o in state["outputs"] if o["name"] == "HEADLESS-3")
        self.assertEqual(third["x"], second["x"] + second["w"])

        self.vela.command("test-output remove HEADLESS-2")
        state = self.vela.wait_for(lambda s: len(s["outputs"]) == 2 and any(
            o["name"] == "HEADLESS-3" and o["x"] == second["x"] for o in s["outputs"]),
            what="third output fills the gap left by the middle one")
        third = next(o for o in state["outputs"] if o["name"] == "HEADLESS-3")
        self.assertEqual(third["y"], 0)

    def test_resize_stops_when_its_own_output_is_unplugged(self):
        self.add_second()
        self.vela.input("move", 2600, 400)
        window = self.vela.open_window(300, 200)
        x, y, w, h = self.vela.wait_still(window)
        self.assertGreaterEqual(x, 1920)
        with self.vela.input_session() as send:
            send("move", x + w - 20, y + h - 20, "keydown", "super", "down", "right", "rel", 30, 20)
            self.vela.wait_for(lambda s: s.window(window)["w"] == w + 30, what="resizing on the second output")
            self.vela.command("test-output remove HEADLESS-2")
            self.vela.wait_for(lambda s: len(s["outputs"]) == 1 and s.window(window)["x"] < 1920,
                               what="the resizing window rescued")
            rescued = self.vela.wait_still(window)
            send("move", 1200, 600, "up", "right", "keyup", "super")
        self.assertEqual(self.vela.wait_still(window), rescued)

    def test_resize_follows_the_output_when_the_middle_monitor_is_unplugged(self):
        self.add_second()
        self.vela.command("test-output add 1920x1080")
        state = self.vela.wait_for(lambda s: len(s["outputs"]) == 3, what="three outputs")
        third = next(o for o in state["outputs"] if o["name"] == "HEADLESS-3")
        window = self.vela.open_window(300, 200)
        frame = self.vela.state().window(window)
        self.vela.input("move", frame["x"] + 50, frame["y"] + 50, "keydown", "super", "down",
                        "sleep", "50", "move", third["x"] + 200, third["y"] + 200,
                        "sleep", "50", "up", "keyup", "super")
        state = self.vela.wait_for(lambda s: s.window(window)["output"] == third["name"])
        frame = state.window(window)
        grab_x, grab_y = frame["x"] + frame["w"] - 20, frame["y"] + frame["h"] - 20
        with self.vela.input_session() as send:
            send("move", grab_x, grab_y, "keydown", "super", "down", "right",
                 "move", grab_x + 30, grab_y + 20)
            try:
                self.vela.wait_for(lambda s: s.window(window)["w"] == frame["w"] + 30)
                self.vela.command("test-output remove HEADLESS-2")
                moved = self.vela.wait_for(lambda s: len(s["outputs"]) == 2
                                           and s.window(window)["x"] < frame["x"])
                dx = moved.window(window)["x"] - frame["x"]
                send("rel", 30, 20)
                self.vela.wait_for(lambda s: s.window(window)["w"] == frame["w"] + 60
                                   and s.window(window)["x"] == frame["x"] + dx,
                                   what="the ongoing resize continues from the translated window")
            finally:
                send("up", "right", "keyup", "super")

    def test_resize_continues_when_only_the_pointer_moves_on_hotplug(self):
        self.add_second()
        self.vela.command("test-output add 1920x1080")
        state = self.vela.wait_for(lambda s: len(s["outputs"]) == 3, what="three outputs")
        third = next(o for o in state["outputs"] if o["name"] == "HEADLESS-3")
        window = self.vela.open_window(300, 200)
        frame = self.vela.state().window(window)
        self.vela.input("move", frame["x"] + 50, frame["y"] + 50, "keydown", "super", "down",
                        "sleep", "50", "move", 150, 200, "sleep", "50", "up", "keyup", "super")
        state = self.vela.wait_for(lambda s: s.window(window)["x"] == 100, what="the window near the left edge")
        frame = state.window(window)
        grab_x, grab_y = frame["x"] + frame["w"] - 20, frame["y"] + frame["h"] - 20
        target_x = third["x"] + 100
        width = frame["w"] + target_x - grab_x
        with self.vela.input_session() as send:
            send("move", grab_x, grab_y, "keydown", "super", "down", "right", "move", target_x, grab_y)
            try:
                wide = self.vela.wait_for(lambda s: s.window(window)["w"] == width,
                                          what="the resize pointer on the third output")
                self.assertEqual(wide.window(window)["output"], "HEADLESS-1")
                self.vela.command("test-output remove HEADLESS-2")
                self.vela.wait_for(lambda s: any(o["name"] == third["name"] and o["x"] == 1920 for o in s["outputs"]),
                                   what="the pointer's output shifts left")
                send("rel", 30, 0)
                self.vela.wait_for(lambda s: s.window(window)["w"] == width + 30
                                   and s.window(window)["x"] == frame["x"],
                                   what="the resize continues after only the pointer moves")
            finally:
                send("up", "right", "keyup", "super")

    def check_keyboard_cancel_after_unplug(self, mode):
        self.add_second()
        self.vela.input("move", 2600, 400)
        window = self.vela.open_window(300, 200)
        self.assertGreaterEqual(self.vela.state().window(window)["x"], 1920)
        self.vela.keyboard_interaction(mode)
        self.vela.command("test-output remove HEADLESS-2")
        self.vela.wait_for(lambda s: len(s["outputs"]) == 1 and s.window(window)["x"] < 1920,
                           what="rescued to the first output")
        rescued = self.vela.wait_still(window)
        self.assertTrue(0 <= rescued[0] <= 1920 - rescued[2])
        self.vela.command("workspace new switch")
        self.vela.wait_for(lambda s: s["workspace"] == 1, what="second desktop")
        self.assertIsNone(self.vela.state()["keyboardInteraction"])
        self.vela.command("workspace switch 0")
        self.vela.wait_for(lambda s: s["workspace"] == 0, what="first desktop")
        self.assertEqual(self.vela.wait_still(window), rescued)

    def test_cancel_move_after_unplug(self):
        self.check_keyboard_cancel_after_unplug("move")

    def test_cancel_resize_after_unplug(self):
        self.check_keyboard_cancel_after_unplug("resize")

    def test_cancel_move_after_leaving_the_unplugged_output(self):
        self.add_second()
        self.vela.input("move", 2600, 400)
        window = self.vela.open_window(300, 200)
        x, y, w, h = self.vela.wait_still(window)
        self.assertGreaterEqual(x, 1920)
        self.vela.keyboard_interaction("move")
        # Only the position saved for Escape is still on the second output.
        self.vela.input("move", 800, 400)
        self.vela.wait_for(lambda s: s.window(window)["x"] < 1920 - w, what="moved to the first output")
        self.vela.command("test-output remove HEADLESS-2")
        self.vela.wait_for(lambda s: len(s["outputs"]) == 1, what="one output left")
        self.vela.keys("Escape")
        self.vela.wait_for(lambda s: s["keyboardInteraction"] is None, what="move cancelled")
        self.assertEqual(self.vela.wait_still(window), (x - 1920, y, w, h))

    def test_cancel_move_when_only_the_destination_disappears(self):
        self.add_second()
        window = self.vela.open_window(300, 200)
        before = self.vela.wait_still(window)
        self.vela.keyboard_interaction("move")
        self.vela.input("move", 2600, 400)
        self.vela.wait_for(lambda s: s.window(window)["x"] >= 1920, what="moved to the second output")
        self.vela.randr("--output", "HEADLESS-2", "--off")
        self.assertEqual(self.vela.wait_still(window), before)
        self.assertIsNone(self.vela.state()["keyboardInteraction"])
        self.vela.randr("--output", "HEADLESS-2", "--on")
        self.assertEqual(self.vela.wait_still(window), before)

    def test_minimize_after_unplug_during_active_keyboard_resize(self):
        self.add_second()
        self.vela.input("move", 2600, 400)
        window = self.vela.open_window(300, 200)
        x, y, w, h = self.vela.wait_still(window)
        self.vela.keyboard_interaction("resize")
        self.vela.keys("Left", "Left")
        self.vela.wait_for(lambda s: s.window(window)["w"] == w + 10, what="left edge moved")
        self.vela.command("test-output remove HEADLESS-2")
        self.vela.wait_for(lambda s: len(s["outputs"]) == 1 and s.window(window)["x"] < 1920,
                           what="rescued after resize")
        self.vela.command(f"window {window} minimize")
        self.vela.wait_for(lambda s: s.window(window)["minimized"], what="minimized")
        self.assertIsNone(self.vela.state()["keyboardInteraction"])
        self.vela.command(f"window {window} restore")
        self.vela.wait_for(lambda s: s["focused"] == window, what="restored")
        self.assertEqual(self.vela.wait_still(window), (x - 1920, y, w, h))

    def test_cancel_move_after_layout_shift(self):
        self.add_second()
        window = self.vela.open_window(300, 200)
        x, y, w, h = self.vela.wait_still(window)
        self.vela.keyboard_interaction("move")
        self.vela.keys("Right")
        self.vela.wait_for(lambda s: s.window(window)["x"] == x + 10, what="first step")
        self.vela.randr("--output", "HEADLESS-2", "--pos", "-1280,0")
        self.vela.keys("Right")
        self.vela.wait_for(lambda s: s.window(window)["x"] == x + 1280 + 20, what="second step after translation")
        self.vela.keys("Escape")
        self.vela.wait_for(lambda s: s["keyboardInteraction"] is None, what="move cancelled")
        self.assertEqual(self.vela.wait_still(window), (x + 1280, y, w, h))

    def test_windows_are_rescued_and_come_back(self):
        state = self.add_second()
        second = next(o for o in state["outputs"] if o["name"] == "HEADLESS-2")
        window = self.vela.open_window(300, 200)
        # Super+drag: the window onto the second output.
        start = self.vela.state().window(window)
        grab_x, grab_y = start["x"] + 50, start["y"] + 50
        target_x, target_y = second["x"] + 200, second["y"] + 200
        self.vela.input("move", grab_x, grab_y, "keydown", "super", "down", "sleep", "50",
                        "move", (grab_x + target_x) // 2, (grab_y + target_y) // 2, "sleep", "50",
                        "move", target_x, target_y, "sleep", "100", "up", "keyup", "super")
        state = self.vela.wait_for(lambda s: s.window(window)["output"] == "HEADLESS-2", what="on the second output")
        placed = state.window(window)
        # The output turns off (Settings > Display, wlr-output-management): the
        # window moves to the first one, entirely inside.
        self.vela.randr("--output", "HEADLESS-2", "--off")
        state = self.vela.wait_for(lambda s: s.window(window)["output"] == "HEADLESS-1", what="rescued to the first output")
        rescued, first = state.window(window), state.output
        self.assertGreaterEqual(rescued["x"], first["x"])
        self.assertLessEqual(rescued["x"] + rescued["w"], first["x"] + first["w"])
        # The output comes back: the window returns where it was.
        self.vela.randr("--output", "HEADLESS-2", "--on")
        state = self.vela.wait_for(lambda s: s.window(window)["output"] == "HEADLESS-2", what="back on its output")
        back = state.window(window)
        self.assertEqual((back["x"], back["y"]), (placed["x"], placed["y"]))

    def test_restore_after_rescue_keeps_the_window_reachable(self):
        state = self.add_second()
        second = next(o for o in state["outputs"] if o["name"] == "HEADLESS-2")
        window = self.vela.open_window(300, 200, decorated=True)
        self.move_window_to_second(window, second)
        normal = self.vela.state().window(window)
        self.vela.keys("super+up")
        self.vela.wait_for(lambda s: s.window(window)["w"] == second["w"], what="maximized on the second output")
        self.vela.randr("--output", "HEADLESS-2", "--off")
        self.vela.wait_for(lambda s: s.window(window)["w"] == s.output["w"], what="maximized on the surviving output")
        self.vela.keys("super+down")
        state = self.vela.wait_for(lambda s: s.window(window)["w"] == normal["w"], what="restored normal size")
        frame = state.window(window)
        # The reported output alone is insufficient: it falls back to the
        # cursor's output even for a window outside the layout.
        self.assertEqual((frame["x"], frame["y"]), (normal["x"] - second["x"], normal["y"] - second["y"]))
        self.assertEqual(frame["h"], normal["h"])
        self.vela.randr("--output", "HEADLESS-2", "--on")
        state = self.vela.wait_for(lambda s: s.window(window)["output"] == "HEADLESS-2", what="returned home")
        self.assertEqual((state.window(window)["x"], state.window(window)["y"]), (normal["x"], normal["y"]))

    def test_restore_after_return_to_larger_output(self):
        self.vela.command("test-output add 2560x1440")
        self.vela.wait_for(lambda s: len(s["outputs"]) == 2, what="second output")
        self.vela.randr("--output", "HEADLESS-2", "--scale", 1)
        self.vela.input("move", 2400, 300)
        window = self.vela.open_window(2200, 1200, decorated=True)
        normal = self.vela.state().window(window)
        self.assertEqual(normal["w"], 2200)
        self.vela.command(f"window {window} maximize")
        self.vela.wait_for(lambda s: s.window(window)["w"] == 2560, what="maximized on the larger output")
        self.vela.randr("--output", "HEADLESS-2", "--off")
        self.vela.wait_for(lambda s: s.window(window)["w"] == 1920, what="rescued to the smaller output")
        self.vela.randr("--output", "HEADLESS-2", "--on")
        self.vela.wait_for(lambda s: s.window(window)["w"] == 2560, what="back on the larger output")
        self.vela.command(f"window {window} restore")
        self.assertEqual(self.vela.wait_still(window), tuple(normal[k] for k in ("x", "y", "w", "h")))

    def test_rescued_decorated_window_uses_the_whole_height(self):
        self.add_second()
        window = self.vela.open_window(480, 900, decorated=True)
        self.vela.command("test-output remove HEADLESS-1")
        state = self.vela.wait_for(lambda s: len(s["outputs"]) == 1 and s.window(window)["h"] <= s.output["h"],
                                   what="decorated frame fitted to the smaller output")
        frame = state.window(window)
        self.assertEqual((frame["y"], frame["h"]), (state.output["y"], state.output["h"]))

    def test_scale_and_position_like_settings(self):
        self.add_second()
        # The second one at 200% and above the first, right-aligned.
        self.vela.randr("--output", "HEADLESS-2", "--scale", "2", "--pos", "960,-540")
        state = self.vela.wait_for(lambda s: any(o["name"] == "HEADLESS-2" and o["scale"] == 2 for o in s["outputs"]),
                                   what="the second output at 200%")
        second = next(o for o in state["outputs"] if o["name"] == "HEADLESS-2")
        # Output coordinates are rebased to the first nonnegative desktop
        # quadrant, but the relative "above and right-aligned" arrangement stays.
        self.assertEqual((second["x"], second["y"], second["w"], second["h"]), (960, 0, 960, 540))
        primary = next(o for o in state["outputs"] if o["name"] == "HEADLESS-1")
        self.assertEqual((primary["x"], primary["y"]), (0, 540))
        listed = dict(line.split(" ", 1) for line in self.vela.randr().splitlines())
        self.assertEqual(listed["HEADLESS-2"], "1920x1080@0.000 960,0 2.0000")
        # A window maximized there fills exactly its pixels.
        window = self.vela.open_window(300, 200)
        start = self.vela.state().window(window)
        grab_x, grab_y = start["x"] + 50, start["y"] + 50
        self.vela.input("move", grab_x, grab_y, "keydown", "super", "down", "sleep", "50",
                        "move", 1200, 300, "sleep", "100", "up", "keyup", "super")
        self.vela.wait_for(lambda s: s.window(window)["output"] == "HEADLESS-2", what="on the second output")
        self.vela.keys("super+up")
        self.vela.wait_for(lambda s: s.window(window)["maximized"], what="maximized")
        # The state flag precedes the client's configure acknowledgement and
        # resized buffer. Check the final geometry after those have arrived.
        state = self.vela.wait_for(lambda s: s.window(window)["w"] == second["w"],
                                   what="the maximized client's resized buffer")
        maximized = state.window(window)
        self.assertEqual((maximized["x"], maximized["w"]), (960, 960))

    def test_qhd_maximize_and_edge_snap_use_its_own_geometry(self):
        # The resolutions from #301, at 100% scale and with distinct positions.
        self.vela.command("test-output add 1920x1200")
        self.vela.wait_for(lambda s: len(s["outputs"]) == 2, what="the laptop panel")
        self.vela.randr("--output", "HEADLESS-2", "--scale", "1")
        self.vela.command("test-output add 2560x1440")
        state = self.vela.wait_for(lambda s: len(s["outputs"]) == 3, what="the QHD output")
        qhd = next(o for o in state["outputs"] if o["name"] == "HEADLESS-3")
        x, y = qhd["x"], qhd["y"]
        self.assertEqual((qhd["w"], qhd["h"]), (2560, 1440))

        def drag(window, target_x, target_y, preview=None):
            frame = self.vela.state().window(window)
            grab_x, grab_y = frame["x"] + 50, frame["y"] + 50
            with self.vela.input_session() as send:
                send("move", grab_x, grab_y, "keydown", "super", "down", "sleep", "50",
                     "move", x + 700, y + 700, "sleep", "50", "move", target_x, target_y)
                try:
                    if preview is not None:
                        self.vela.wait_for(lambda s: s["snapPreview"] == list(preview),
                                           what=f"the snap preview fills QHD geometry {preview}")
                finally:
                    send("up", "keyup", "super")

        def check(window, expected):
            self.vela.wait_for(lambda s: tuple(s.window(window)[k] for k in ("x", "y", "w", "h")) == expected,
                               what=f"window fills QHD geometry {expected}")

        window = self.vela.open_window(300, 200)
        drag(window, x + 900, y + 700)
        self.vela.wait_for(lambda s: s.window(window)["output"] == "HEADLESS-3")
        self.vela.keys("super+up")
        check(window, (x, y, 2560, 1440))

        for target, expected in (
            ((x + 2, y + 700), (x, y, 1280, 1440)),
            ((x + 2557, y + 700), (x + 1280, y, 1280, 1440)),
            ((x + 1280, y + 2), (x, y, 2560, 1440)),
        ):
            with self.subTest(target=target):
                window = self.vela.open_window(300, 200)
                drag(window, *target, preview=expected)
                check(window, expected)

    def test_above_layout_normalizes_origin_without_moving_window_to_other_monitor(self):
        # Reproduces Isaac's original topology: secondary 1920x1080 located
        # at y=-1080 above primary 1920x1080 at (0,0). XWayland and Wine
        # cannot use the negative monitor origin as a valid X11 root extent.
        window = self.vela.open_window(300, 200)
        before = self.vela.state().window(window)
        self.assertEqual(before["output"], "HEADLESS-1")
        self.add_second()
        self.vela.randr("--output", "HEADLESS-2", "--scale", "1", "--pos", "0,-1080")
        state = self.vela.wait_for(lambda s: any(
            o["name"] == "HEADLESS-1" and o["y"] == 1080 for o in s["outputs"]),
            what="negative request rebased to zero")
        positions = {o["name"]: (o["x"], o["y"]) for o in state["outputs"]}
        self.assertEqual(positions, {"HEADLESS-1": (0, 1080), "HEADLESS-2": (0, 0)})
        self.assertEqual((state.window(window)["x"], state.window(window)["y"]),
                         (before["x"], before["y"] + 1080))
        self.assertEqual(state.window(window)["output"], "HEADLESS-1")
        listed = dict(line.split(" ", 1) for line in self.vela.randr().splitlines())
        self.assertIn("0,1080", listed["HEADLESS-1"])
        self.assertIn("0,0", listed["HEADLESS-2"])
        # Move the same display right of the primary: the layout no longer needs
        # the shift, both return to y = 0 and the window with its output.
        self.vela.randr("--output", "HEADLESS-2", "--pos", "1920,1080")
        state = self.vela.wait_for(lambda s: any(
            o["name"] == "HEADLESS-1" and o["y"] == 0 for o in s["outputs"]),
            what="restored nonnegative side-by-side output layout")
        self.assertEqual((state.window(window)["x"], state.window(window)["y"]),
                         (before["x"], before["y"]))
        self.assertEqual(state.window(window)["output"], "HEADLESS-1")

    def settings_preview(self, disable=None):
        executable = os.path.join(BUILD, "settings", "vela-displays-test")
        if not os.path.exists(executable):
            self.skipTest("native Settings backend test client not built")
        command = [executable, "--preview-client", self.vela.display]
        if disable:
            command.append(disable)
        process = subprocess.Popen(command, env=self.vela.client_env,
                                   stdout=subprocess.DEVNULL, stderr=self.vela.log)
        self.vela.clients.append(process)
        if disable:
            self.vela.wait_for(lambda s: any(o["name"] == disable and not o["enabled"] for o in s["outputs"]),
                               what="native Settings disable preview applied")
        else:
            self.vela.wait_for(lambda s: s.output["scale"] == 1.5,
                               what="native Settings preview applied")
        return process

    def test_unplugging_the_disabled_output_cancels_its_preview(self):
        self.add_second()
        settings = self.settings_preview(disable="HEADLESS-2")
        self.vela.command("test-output remove HEADLESS-2")
        self.assertEqual(settings.wait(timeout=5), 0)
        self.assertEqual([o["name"] for o in self.vela.state()["outputs"]], ["HEADLESS-1"])

    def test_settings_rollback_restores_disabled_left_output_windows(self):
        self.add_second()
        self.vela.input("move", 2600, 400)
        right = self.vela.open_window(300, 200)
        before = self.vela.wait_still(right)
        self.assertGreaterEqual(before[0], 1920)
        self.vela.input("move", 500, 300)
        left = self.vela.open_window(command=[tool("vela-pattern"), "--fullscreen-parent", "640", "480"])
        self.assertEqual(self.vela.wait_still(left), (0, 0, 1920, 1080))
        settings = self.settings_preview(disable="HEADLESS-1")
        self.assertEqual(self.vela.wait_still(left), (0, 0, 1280, 720))
        settings.kill()
        settings.wait(2)
        self.vela.wait_for(lambda s: all(o["enabled"] for o in s["outputs"]), what="both outputs enabled")
        self.assertEqual(self.vela.wait_still(left), (0, 0, 1920, 1080))
        self.assertEqual(self.vela.wait_still(right), before)

    def test_settings_rollback_returns_maximized_window_to_smaller_output(self):
        self.vela.randr("--output", "HEADLESS-1", "--scale", 2.5)
        self.add_second()
        self.vela.randr("--output", "HEADLESS-2", "--scale", 1)
        self.vela.input("move", 300, 200)
        window = self.vela.open_window(300, 200, decorated=True)
        self.vela.keys("super+up")
        self.assertEqual(self.vela.wait_still(window), (0, 0, 768, 432))
        settings = self.settings_preview(disable="HEADLESS-1")
        self.assertEqual(self.vela.wait_still(window), (0, 0, 1920, 1080))
        # Until the resize is acknowledged, the old center lies on the right.
        settings.kill()
        settings.wait(2)
        self.vela.wait_for(lambda s: all(o["enabled"] for o in s["outputs"]), what="both outputs enabled")
        self.assertEqual(self.vela.wait_still(window), (0, 0, 768, 432))

    def test_settings_crash_reverts_native_preview(self):
        before = self.vela.state().output
        settings = self.settings_preview()
        settings.kill()
        settings.wait(2)
        state = self.vela.wait_for(lambda s: s.output["scale"] == before["scale"],
                                   what="compositor recovery after Settings SIGKILL")
        for key in ("x", "y", "w", "h", "scale"):
            self.assertEqual(state.output[key], before[key])

    def test_settings_hang_reverts_native_preview(self):
        before = self.vela.state().output
        settings = self.settings_preview()
        os.kill(settings.pid, signal.SIGSTOP)
        try:
            state = self.vela.wait_for(lambda s: s.output["scale"] == before["scale"], timeout=20,
                                       what="compositor deadline with Settings stopped")
            for key in ("x", "y", "w", "h", "scale"):
                self.assertEqual(state.output[key], before[key])
        finally:
            os.kill(settings.pid, signal.SIGCONT)

    def test_unplugged_output_rescues_windows(self):
        state = self.add_second()
        second = next(o for o in state["outputs"] if o["name"] == "HEADLESS-2")
        window = self.vela.open_window(300, 200)
        start = self.vela.state().window(window)
        self.vela.input("move", start["x"] + 50, start["y"] + 50, "keydown", "super", "down", "sleep", "50",
                        "move", second["x"] + 200, second["y"] + 200, "sleep", "100", "up", "keyup", "super")
        self.vela.wait_for(lambda s: s.window(window)["output"] == "HEADLESS-2")
        # Unplugged entirely: the window stays reachable on the first.
        self.vela.command("test-output remove HEADLESS-2")
        state = self.vela.wait_for(lambda s: len(s["outputs"]) == 1 and s.window(window)["output"] == "HEADLESS-1",
                                   what="rescued to the first output")
        rescued, first = state.window(window), state.output
        self.assertGreaterEqual(rescued["y"], first["y"])
        self.assertLessEqual(rescued["y"] + rescued["h"], first["y"] + first["h"])

    def test_all_disabled_configuration_is_rejected(self):
        result = subprocess.run([tool("vela-randr"), "--output", "HEADLESS-1", "--off"],
                                env=self.vela.client_env, capture_output=True, text=True, timeout=10)
        self.assertNotEqual(result.returncode, 0)
        state = self.vela.state()
        self.assertEqual(len(state["outputs"]), 1)
        self.assertEqual(state["outputs"][0]["name"], "HEADLESS-1")

    def test_unplugging_last_enabled_output_reenables_disabled_output(self):
        self.add_second()
        self.vela.randr("--output", "HEADLESS-1", "--off")
        self.vela.wait_for(lambda s: [o["name"] for o in s["outputs"] if o["enabled"]] == ["HEADLESS-2"],
                           what="HEADLESS-1 disabled")
        self.vela.command("test-output remove HEADLESS-2")
        state = self.vela.wait_for(lambda s: [o["name"] for o in s["outputs"] if o["enabled"]] == ["HEADLESS-1"],
                                   what="HEADLESS-1 automatically re-enabled")
        self.assertEqual([o["name"] for o in state["outputs"] if o["enabled"]], ["HEADLESS-1"])

    def test_vrr_not_marked_unsupported_while_screens_off(self):
        self.vela.command("test-power off")
        self.vela.wait_for(lambda s: all(not o["powered"] for o in s["outputs"]), what="screens off")
        conf = os.path.join(self.vela.env["XDG_CONFIG_HOME"], "vela", "vela.conf")
        os.makedirs(os.path.dirname(conf), exist_ok=True)
        with open(conf, "a", encoding="utf-8") as cfg:
            cfg.write("\nvariable-refresh = always\n")
        self.vela.command("reload-config")
        self.vela.wait_for_log("Settings: reloading vela.conf")
        self.assertNotIn("VRR not supported", self.vela.log_text())


if __name__ == "__main__":
    unittest.main()
