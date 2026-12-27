# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Touchscreen gestures and visible feedback on mapped outputs (docs/touch.md §5.7)."""

import subprocess
import time

from harness import pattern_clicked, tool
from test_touch import TouchSession, add_screen, device_point


class Gestures(TouchSession):
    def swipe(self, origin, end, transform=0, device="screen"):
        self.vela.touch(device, "down", 0, *device_point(*origin, transform))
        self.vela.touch(device, "move", 0, *device_point(*end, transform))
        self.vela.touch(device, "up", 0)

    def fingers(self, count, dx, dy, device="screen", lift=True):
        for i in range(count):
            self.vela.touch(device, "down", i, 0.42 + i * 0.05, 0.5)
        for i in range(count):
            self.vela.touch(device, "move", i, 0.42 + i * 0.05 + dx, 0.5 + dy)
        if lift:
            for i in range(count):
                self.vela.touch(device, "up", i)

    def fullscreen(self, *options):
        window, log = self.pattern("--fullscreen-parent", *options)
        self.vela.wait_for(lambda s: s.window(window)["w"] == s.output["w"], what="the fullscreen app")
        self.vela.wait_still(window)
        return log

    def commands(self, command):
        self.shell.barrier()
        return self.shell.received(command)

    def test_default_edges_and_live_remapping(self):
        add_screen(self.vela)
        self.swipe((1, 0.5), (0.85, 0.5))
        self.swipe((0, 0.5), (0.15, 0.5))
        self.swipe((0.5, 1), (0.5, 0.85))
        self.swipe((0.5, 0), (0.5, 0.15))
        self.assertEqual(self.commands("notification-center"), ["notification-center"])
        self.assertEqual(self.commands("task-view"), ["task-view"])
        self.assertEqual(self.commands("toggle-start"), ["toggle-start"])
        self.assertFalse(self.commands("quick-settings"))
        self.write_config("touchscreen-edge-top=quick-settings", "touchscreen-edge-right=desktop",
                          "touchscreen-edge-left=no", "touchscreen-edge-bottom=keyboard")
        self.vela.command("reload-config")
        self.swipe((1, 0.5), (0.85, 0.5))
        self.swipe((0, 0.5), (0.15, 0.5))
        self.swipe((0.5, 1), (0.5, 0.85))
        self.swipe((0.5, 0), (0.5, 0.15))
        self.assertEqual(self.commands("show-desktop"), ["show-desktop"])
        self.assertEqual(self.commands("quick-settings"), ["quick-settings"])
        self.assertEqual(self.commands("task-view"), ["task-view"])
        self.assertEqual(self.commands("toggle-start"), ["toggle-start"])

    def test_edge_of_a_second_rotated_display_routes_to_that_display(self):
        window, _ = self.pattern()
        self.vela.command("test-output add 1920x1080")
        self.vela.wait_for(lambda s: len(s["outputs"]) == 2, what="a second output")
        self.write_config("touchscreen-output=HEADLESS-2")
        add_screen(self.vela)
        count = 0
        for rotation, transform in (("normal", 0), ("90", 1), ("180", 2), ("270", 3)):
            for scale in ("1", "1.25", "1.5"):
                with self.subTest(rotation=rotation, scale=scale):
                    self.vela.randr("--output", "HEADLESS-2", "--pos", "1920,0", "--transform", rotation,
                                    "--scale", scale)
                    self.vela.wait_for(lambda s: any(o["name"] == "HEADLESS-2" and o["transform"] == transform
                                      and o["scale"] == float(scale) and o["x"] == 1920 for o in s["outputs"]),
                                      what="the display layout")
                    self.swipe((0, 0.5), (0.15, 0.5), transform)  # internal edge
                    count += 1
                    self.assertEqual(len(self.commands("task-view")), count)
                    messages = self.shell.received()
                    outputs = [messages[i - 1] for i, line in enumerate(messages) if line == "task-view"]
                    self.assertEqual(outputs, ["active-output HEADLESS-2"] * count)
                    self.assertEqual(self.vela.state()["focused"], window)

    def test_native_replay_retains_motion_time_and_frames(self):
        log = self.fullscreen("--log-touch-times")
        add_screen(self.vela, log)
        self.vela.touch("screen", "down", 0, 0, 0.5)
        time.sleep(0.020)
        self.vela.touch("screen", "move", 0, 0.002, 0.506)
        time.sleep(0.020)
        self.vela.touch("screen", "move", 0, 0.003, 0.6)
        self.vela.touch("screen", "up", 0)
        self.wait_log(log, lambda t: t.count("touch-frame") >= 4, "four frames including the replay")
        text = self.log(log)
        stamps = [int(line.split()[-1]) for line in text.splitlines() if "touch-time " in line]
        self.assertEqual(len(stamps), 4, text)
        for first, last in zip(stamps[:2], stamps[1:3]):
            self.assertGreaterEqual((last - first) % 2**32, 18)
        self.assertNotIn("touch-cancel", text)
        self.assertFalse(self.commands("task-view"))

    def test_waiting_timer_releases_a_stationary_native_touch(self):
        log = self.fullscreen("--log-touch")
        add_screen(self.vela, log)
        self.vela.touch("screen", "down", 0, 0.5, 1)
        self.wait_log(log, lambda t: "touch-down" in t and "touch-frame" in t, "a held finger after 200 ms")
        self.vela.touch("screen", "move", 0, 0.5, 0.6)
        self.vela.touch("screen", "up", 0)
        self.wait_log(log, lambda t: "touch-up" in t, "the native release")
        self.assertFalse(self.commands("toggle-start"))

    def test_replayed_tap_on_an_emulated_app(self):
        self.write_config("touch-hold=no")
        log = self.fullscreen("--log-pointer")
        add_screen(self.vela)
        self.vela.touch("screen", "down", 0, 0.5, 0.999)
        time.sleep(0.060)
        self.vela.touch("screen", "up", 0)
        self.wait_log(log, pattern_clicked(), "a click after replay")
        self.assertFalse(self.commands("toggle-start"))

    def test_dismissed_edge_never_reaches_a_native_app(self):
        log = self.fullscreen("--log-touch")
        add_screen(self.vela, log)
        self.vela.touch("screen", "down", 0, 0, 0.5)
        self.vela.touch("screen", "cancel")
        self.vela.touch("screen", "down", 0, 1, 0.5)
        self.vela.touch("screen", "remove")
        add_screen(self.vela, log)
        self.vela.touch("screen", "down", 0, 0.5, 1)
        self.vela.randr("--output", "HEADLESS-1", "--scale", "1.25")
        self.vela.touch("screen", "up", 0)
        self.vela.touch("screen", "down", 0, 0.5, 0.5)
        self.vela.touch("screen", "up", 0)
        self.wait_log(log, lambda t: "touch-up" in t, "a fresh tap")
        self.assertEqual(self.log(log).count("touch-down"), 1)
        self.assertNotIn("touch-cancel", self.log(log))

    def test_fullscreen_tab_needs_the_same_edge_and_place(self):
        log = self.fullscreen("--log-touch")
        add_screen(self.vela, log)
        before = self.vela.pixels().at(8, 540)
        self.swipe((0, 0.5), (0.2, 0.5))
        self.assertFalse(self.commands("task-view"))
        self.vela.wait_for(lambda _: self.vela.pixels().at(8, 540) != before, read_state=False,
                           what="the fullscreen tab")
        self.swipe((0, 0.8), (0.2, 0.8))
        self.assertFalse(self.commands("task-view"))
        self.swipe((0, 0.8), (0.2, 0.8))
        self.assertEqual(self.commands("task-view"), ["task-view"])
        self.assertNotIn("touch-down", self.log(log))
        self.swipe((0, 0.5), (0.2, 0.5))
        self.vela.wait_for(lambda _: self.vela.pixels().at(8, 540) != before, read_state=False,
                           what="the next tab")
        self.vela.wait_for(lambda _: self.vela.pixels().at(8, 540) == before, read_state=False,
                           what="the tab to expire")
        self.swipe((0, 0.5), (0.2, 0.5))
        self.assertEqual(self.commands("task-view"), ["task-view"])

    def test_swipe_starts_on_the_tab_before_it_expires(self):
        log = self.fullscreen("--log-touch")
        add_screen(self.vela, log)
        # Bound the time the tab appeared by the synchronous commands.
        # Retry the setup only if scheduling missed the 200 ms edge wait.
        for _ in range(3):
            start = time.monotonic()
            self.swipe((0, 0.5), (0.2, 0.5))
            shown = time.monotonic()
            self.assertFalse(self.commands("task-view"))
            time.sleep(max(0, start + 1.920 - time.monotonic()))
            # A previous attempt that timed out can have replayed a
            # down and cancel to the app. Check only this attempt.
            offset = len(self.log(log))
            down = time.monotonic()
            self.vela.touch("screen", "down", 0, 8 / 1920, 0.5)
            on_tab = time.monotonic() < start + 2
            time.sleep(max(0, shown + 2.030 - time.monotonic()))
            if on_tab and time.monotonic() - down < 0.160:
                break
            self.vela.touch("screen", "cancel")
        else:
            self.fail("could not straddle the tab timeout inside the edge wait")
        self.vela.touch("screen", "move", 0, 0.055, 0.5)
        self.vela.touch("screen", "up", 0)
        self.assertEqual(self.commands("task-view"), ["task-view"])
        self.assertNotIn("touch-down", self.log(log)[offset:])

    def test_fullscreen_direct_and_disabled(self):
        self.write_config("touchscreen-edge-fullscreen=yes")
        log = self.fullscreen("--log-touch")
        add_screen(self.vela, log)
        self.swipe((1, 0.5), (0.8, 0.5))
        self.assertEqual(self.commands("notification-center"), ["notification-center"])
        self.assertNotIn("touch-down", self.log(log))
        self.write_config("touchscreen-edge-fullscreen=no")
        self.vela.command("reload-config")
        self.swipe((1, 0.5), (0.8, 0.5))
        self.wait_log(log, lambda t: "touch-up" in t, "the app's own swipe")
        self.assertIn("touch-motion", self.log(log))
        self.assertEqual(self.commands("notification-center"), ["notification-center"])

    def touch_wallpaper(self):
        log = self.vela.next_client_log()
        with open(log, "w", encoding="utf-8") as output:
            panel = subprocess.Popen([tool("vela-panel"), "wallpaper", "--namespace", "vela-wallpaper",
                                      "--log-touch"], env=self.vela.client_env, stderr=output)
        self.vela.clients.append(panel)
        self.vela.wait_for(lambda s: any(layer["namespace"] == "vela-wallpaper" and layer["mapped"]
                                       for layer in s["layers"]), what="the native wallpaper")
        return panel, log

    def test_layer_namespace_is_not_shell_identity(self):
        add_screen(self.vela)
        panel, log = self.touch_wallpaper()
        self.fingers(3, 0, -0.2)
        self.wait_log(log, lambda t: t.count("touch-up") == 3, "the third-party panel's fingers")
        self.assertNotIn("touch-cancel", self.log(log))
        self.assertFalse(self.commands("task-view"))

        # Only the test shell's own connection can surrender its points.
        self.vela.command(f"test-shell {panel.pid}")
        self.fingers(3, 0, -0.2)
        self.wait_log(log, lambda t: "touch-cancel" in t, "the shell's cancel")
        self.assertEqual(self.log(log).count("touch-down"), 6)
        self.assertEqual(self.log(log).count("touch-up"), 3)
        self.assertEqual(self.commands("task-view"), ["task-view"])

    def test_cancelling_the_shell_preserves_another_clients_finger(self):
        window, app = self.pattern("--log-touch")
        add_screen(self.vela, app)
        self.vela.touch("add", "other")
        panel, log = self.touch_wallpaper()
        self.vela.command(f"test-shell {panel.pid}")
        x, y, _, _ = self.frame(window)
        self.vela.touch("other", "down", 0, *self.at(x + 50, y + 100))
        self.wait_log(app, lambda t: "touch-down" in t, "the app's finger")
        for i in range(3):
            self.vela.touch("screen", "down", i, 0.1 + i * 0.03, 0.7)
        for i in range(3):
            self.vela.touch("screen", "move", i, 0.1 + i * 0.03, 0.4)
        for i in range(3):
            self.vela.touch("screen", "up", i)
        self.wait_log(log, lambda t: "touch-cancel" in t, "the shell's cancel")
        self.assertEqual(self.commands("task-view"), ["task-view"])
        self.vela.touch("other", "move", 0, *self.at(x + 100, y + 120))
        self.vela.touch("other", "up", 0)
        self.wait_log(app, lambda t: "touch-up" in t, "the other client's release")
        self.assertIn("touch-motion", self.log(app))
        self.assertNotIn("touch-cancel", self.log(app))

    def test_one_native_app_under_a_hand_vetoes_a_shell_gesture(self):
        window, app = self.pattern("--log-touch")
        add_screen(self.vela, app)
        panel, log = self.touch_wallpaper()
        self.vela.command(f"test-shell {panel.pid}")
        x, y, _, _ = self.frame(window)
        self.vela.touch("screen", "down", 0, 0.1, 0.7)
        self.vela.touch("screen", "down", 1, 0.2, 0.7)
        self.vela.touch("screen", "down", 2, *self.at(x + 50, y + 150))
        for i in range(3):
            self.vela.touch("screen", "move", i, (i + 1) * 0.1, 0.25)
        for i in range(3):
            self.vela.touch("screen", "up", i)
        self.wait_log(app, lambda t: "touch-up" in t, "the native release")
        self.wait_log(log, lambda t: t.count("touch-up") == 2, "the shell's releases")
        self.assertNotIn("touch-cancel", self.log(log) + self.log(app))
        self.assertFalse(self.commands("task-view"))

    def test_lock_during_a_swipe_or_a_deferred_down(self):
        add_screen(self.vela)
        self.vela.touch("add", "other")
        self.vela.touch("other", "down", 0, 1, 0.5)
        self.fingers(3, 0, -0.2, lift=False)
        self.vela.command("lock")
        self.vela.wait_for_log("vela-testlock: locked")
        self.vela.touch("other", "move", 0, 0.5, 0.5)
        self.vela.touch("other", "up", 0)
        for i in range(3):
            self.vela.touch("screen", "up", i)
        self.swipe((1, 0.5), (0.8, 0.5))
        self.assertFalse(self.commands("notification-center"))
        self.assertFalse(self.commands("task-view"))

    def test_a_prompt_cancels_a_swipe_even_if_it_closes_before_lift(self):
        self.pattern()
        focused, _ = self.pattern()
        add_screen(self.vela)
        self.fingers(3, 0.09, 0, lift=False)
        self.shell.wait_for("switcher-show")
        prompt = subprocess.Popen([tool("vela-panel"), "menu", "--modal"], env=self.vela.client_env)
        self.vela.clients.append(prompt)
        self.vela.wait_for(lambda s: s["focusedLayer"] == "vela-panel", what="the modal prompt")
        self.assertEqual(self.commands("switcher-hide"), ["switcher-hide"])
        prompt.terminate()
        prompt.wait(timeout=5)
        self.vela.wait_for(lambda s: s["focused"] == focused, what="the original window")
        for i in range(3):
            self.vela.touch("screen", "up", i)
        self.assertEqual(self.vela.state()["focused"], focused)

    def test_alt_alone_cannot_commit_a_touch_swipe(self):
        self.pattern()
        focused, _ = self.pattern()
        add_screen(self.vela)
        with self.vela.input_session() as send:
            self.fingers(3, 0.09, 0, lift=False)
            self.shell.wait_for("switcher-show")
            send("keydown", "alt", "keyup", "alt")
            self.assertFalse(self.commands("switcher-hide"))
            self.vela.touch("screen", "cancel")
            self.shell.wait_for("switcher-hide")
        self.assertEqual(self.vela.state()["focused"], focused)

    def test_remapping_cancels_the_app_switcher(self):
        self.pattern()
        focused, _ = self.pattern()
        add_screen(self.vela)
        self.fingers(3, 0.09, 0, lift=False)
        self.shell.wait_for("switcher-show")
        self.vela.randr("--output", "HEADLESS-1", "--scale", "1.25")
        self.shell.wait_for("switcher-hide")
        for i in range(3):
            self.vela.touch("screen", "up", i)
        self.assertEqual(self.vela.state()["focused"], focused)

    def test_native_app_keeps_all_three_and_four_fingers(self):
        log = self.fullscreen("--log-touch")
        add_screen(self.vela, log)
        self.fingers(3, 0, -0.2)
        self.fingers(4, 0, 0.2)
        self.wait_log(log, lambda t: t.count("touch-up") == 7, "all seven releases")
        text = self.log(log)
        for event in ("touch-down", "touch-motion"):
            self.assertEqual(text.count(event), 7)
        self.assertNotIn("touch-cancel", text)
        self.assertFalse(self.commands("task-view"))
        self.assertFalse(self.commands("show-desktop"))

    def test_emulated_app_sees_neither_scroll_nor_click(self):
        log = self.fullscreen("--log-pointer")
        add_screen(self.vela)
        self.fingers(3, 0, -0.2)
        self.fingers(4, 0, 0.2)
        self.assertEqual(self.commands("task-view"), ["task-view"])
        self.assertEqual(self.commands("show-desktop"), ["show-desktop"])
        self.assertNotIn("pointer-button", self.log(log))
        self.assertNotIn("pointer-axis", self.log(log))
        self.write_config("touchscreen-three-fingers=no", "touchscreen-four-fingers=no")
        self.vela.command("reload-config")
        self.fingers(3, 0, -0.2)
        self.fingers(4, 0, 0.2)
        self.assertEqual(self.commands("task-view"), ["task-view"])
        self.assertEqual(self.commands("show-desktop"), ["show-desktop"])

    def test_sideways_switch_and_cancel_over_emulated_windows(self):
        first, _ = self.pattern()
        second, _ = self.pattern()
        add_screen(self.vela)
        self.fingers(3, 0.09, 0, lift=False)
        self.shell.wait_for("switcher-show")
        self.vela.touch("screen", "cancel")
        self.shell.wait_for("switcher-hide")
        self.assertEqual(self.vela.state()["focused"], second)
        self.fingers(3, 0.09, 0)
        self.vela.wait_for(lambda s: s["focused"] == first, what="the other app")
        self.vela.command("workspace new switch")
        self.vela.wait_for(lambda s: s["workspace"] == 1, what="second desktop")
        self.fingers(4, 0.15, 0)
        self.vela.wait_for(lambda s: s["workspace"] == 0, what="back on the first desktop")

    def test_indicator_follows_each_finger_and_clears_on_cancel_and_lock(self):
        self.write_config("touch-indicator=yes")
        log = self.fullscreen("--log-touch")
        add_screen(self.vela, log)
        points = [(480, 540), (960, 540), (1440, 540)]
        background = self.vela.pixels()

        def visible(*indices):
            image = self.vela.pixels()
            return [i for i, p in enumerate(points) if image.at(*p) != background.at(*p)] == list(indices)

        self.vela.touch("screen", "down", 0, 0.25, 0.5)
        self.vela.touch("screen", "down", 1, 0.5, 0.5)
        self.vela.wait_for(lambda _: visible(0, 1), read_state=False, what="two finger indicators")
        self.vela.touch("screen", "move", 0, 0.75, 0.5)
        self.vela.touch("screen", "up", 1)
        self.vela.wait_for(lambda _: visible(2), read_state=False, what="only the moved finger")
        self.vela.touch("screen", "cancel")
        self.vela.wait_for(lambda _: visible(), read_state=False, what="no indicators after cancellation")
        self.vela.touch("screen", "down", 0, 0.25, 0.5)
        self.vela.command("lock")
        self.vela.wait_for_log("vela-testlock: locked")
        self.vela.touch("screen", "up", 0)
        self.vela.touch("screen", "down", 1, 0.5, 0.5)
        self.vela.wait_for(lambda _: self.vela.pixels().at(480, 540) == (16, 32, 64),
                           what="the lock without an old marker", read_state=False)
        self.assertEqual(self.vela.pixels().at(960, 540), (16, 32, 64))
        self.vela.touch("screen", "up", 1)
