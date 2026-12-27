# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Super+Shift+Left/Right: the active window to another monitor, with its state,
its dialogs and, for a game, the pointer (vela_view_move_to_next_output)."""

import os
import subprocess
import unittest

from harness import Session, pattern_clicked, tool
from test_fullscreen_stack import game, panel

ORANGE = 255, 128, 0
LEFT, RIGHT = "super+shift+Left", "super+shift+Right"


def box(item):
    return tuple(item[k] for k in ("x", "y", "w", "h"))


class MoveToOutput(unittest.TestCase):
    def start(self, scale=1.0, second="1280x720", position=None, size="1280x720@60"):
        vela = Session(size=size, scale=f"HEADLESS-1=1,HEADLESS-2={scale}")
        vela.start()
        self.addCleanup(vela.stop)
        self.vela = vela
        vela.command(f"test-output add {second}")
        vela.wait_for(lambda s: len(s["outputs"]) == 2, what="two monitors")
        if position:
            vela.randr("--output", "HEADLESS-2", "--pos", position)
        self.refresh()

    def refresh(self):
        self.outputs = {o["name"]: o for o in self.vela.state()["outputs"]}
        self.first, self.second = self.outputs["HEADLESS-1"], self.outputs["HEADLESS-2"]

    def press(self, combo, window, output):
        self.vela.keys(combo)
        self.vela.wait_for(lambda s: s.window(window)["output"] == output, what=f"{combo}: on {output}")
        return self.vela.wait_still(window)

    def wait_log(self, log, line):
        self.vela.wait_for_client_log(log, lambda text: line in text.splitlines(), line)

    def test_fullscreen_goes_there_and_back(self):
        for x11 in (False, True):
            for scale, second in ((1, "1280x720"), (1.25, "1920x1080"), (1.5, "2560x1440")):
                with self.subTest(x11=x11, scale=scale):
                    self.start(scale, second)
                    panel(self.vela, "taskbar", "move-taskbar")
                    window = game(self.vela, x11)
                    self.assertEqual(self.vela.state().window(window)["output"], "HEADLESS-1")
                    covered = self.vela.pixels().at(200, 700)
                    frame = self.press(RIGHT, window, "HEADLESS-2")
                    for got, wanted in zip(frame, box(self.second)):
                        self.assertAlmostEqual(got, wanted, delta=1) # whole units at a fractional scale
                    self.assertTrue(self.vela.state().window(window)["fullscreen"])
                    self.assertEqual(self.vela.state()["focused"], window)
                    # The monitor it left shows its desktop again.
                    self.vela.wait_for(lambda _: self.vela.pixels().at(200, 700) != covered, read_state=False,
                                       what="the first monitor uncovered")
                    if x11:
                        width, height = map(int, second.split("x"))
                        for at in ((0, 0), (width - 1, height - 1)):
                            self.vela.wait_for(lambda _, at=at: self.vela.pixels(output=1).at(*at) == ORANGE,
                                               read_state=False, what=f"the game drawn at {at}")
                    self.assertEqual(self.press(LEFT, window, "HEADLESS-1"), box(self.first))
                    self.assertTrue(self.vela.state().window(window)["fullscreen"])
                    self.vela.stop()

    def test_monitor_on_the_left_and_wrapping(self):
        # The second monitor in the list is the first one from the left.
        self.start(position="-1280,0")
        self.refresh()
        self.assertLess(self.second["x"], self.first["x"])
        window = self.on_first()
        self.press(LEFT, window, "HEADLESS-2")
        self.press(RIGHT, window, "HEADLESS-1")
        self.press(RIGHT, window, "HEADLESS-2") # past the last one
        self.press(LEFT, window, "HEADLESS-1")

    def on_first(self, **options):
        self.vela.input("move", self.first["x"] + 600, self.first["y"] + 400)
        window = self.vela.open_window(300, 200, **options)
        self.assertEqual(self.vela.state().window(window)["output"], "HEADLESS-1")
        return window

    def test_three_monitors_in_order(self):
        self.start()
        self.vela.command("test-output add 1280x720")
        self.vela.wait_for(lambda s: len(s["outputs"]) == 3, what="three monitors")
        self.vela.randr("--output", "HEADLESS-3", "--pos", "0,720") # under the first
        window = self.on_first()
        for output in ("HEADLESS-3", "HEADLESS-2", "HEADLESS-1"):
            self.press(RIGHT, window, output)
        for output in ("HEADLESS-2", "HEADLESS-3", "HEADLESS-1"):
            self.press(LEFT, window, output)

    def assert_inside_second(self, frame):
        x, y, w, h = frame
        self.assertGreaterEqual((x, y), (self.second["x"], self.second["y"]))
        self.assertLessEqual(x + w, self.second["x"] + self.second["w"])
        self.assertLessEqual(y + h, self.second["y"] + self.second["h"])

    def test_restored_stays_on_the_monitor(self):
        self.start(second="800x600")
        window = self.on_first(decorated=True)
        self.vela.keys("super+Up")
        self.vela.wait_for(lambda s: s.window(window)["maximized"], what="maximized")
        self.assertEqual(self.press(RIGHT, window, "HEADLESS-2"), box(self.second))
        self.assertTrue(self.vela.state().window(window)["maximized"])
        self.vela.keys("super+Down")
        self.vela.wait_for(lambda s: not s.window(window)["maximized"], what="restored")
        self.assert_inside_second(self.vela.wait_still(window))

    def test_snapped_keeps_its_half(self):
        self.start(second="1920x1080")
        window = self.on_first(decorated=True)
        self.vela.keys("super+Left")
        self.vela.wait_for(lambda s: s.window(window)["w"] == 640, what="snapped")
        x, y, w, h = self.press(RIGHT, window, "HEADLESS-2")
        self.assertEqual((x, y, w, h), (self.second["x"], 0, 960, 1080))

    def test_floating_keeps_its_place(self):
        self.start()
        window = self.on_first(decorated=True)
        x, y, w, h = self.vela.wait_still(window)
        self.assertEqual(self.press(RIGHT, window, "HEADLESS-2"), (x + self.second["x"], y, w, h))
        self.assertEqual(self.press(LEFT, window, "HEADLESS-1"), (x, y, w, h))

    def test_one_monitor(self):
        with Session(size="1280x720@60") as vela:
            log = vela.next_client_log()
            window = vela.open_window(command=[tool("vela-pattern"), "--log-keys", "300", "200"])
            before = vela.wait_still(window)
            vela.keys(RIGHT, LEFT, "a")
            vela.wait_for_client_log(log, lambda text: "vela-pattern: key 30 1" in text, "the a key")
            self.assertEqual(vela.wait_still(window), before)
            with open(log, encoding="utf-8") as f:
                text = f.read()
            self.assertNotIn("vela-pattern: key 105 ", text) # the arrows stay with Vela
            self.assertNotIn("vela-pattern: key 106 ", text)

    def test_moved_after_a_rescue_it_stays(self):
        self.start()
        self.vela.command("test-output add 1280x720")
        self.vela.wait_for(lambda s: len(s["outputs"]) == 3, what="three monitors")
        window = self.on_first()
        self.press(LEFT, window, "HEADLESS-3")
        self.vela.randr("--output", "HEADLESS-3", "--off")
        self.vela.wait_for(lambda s: s.window(window)["output"] == "HEADLESS-2", what="rescued to the nearest")
        self.press(LEFT, window, "HEADLESS-1")
        # The monitor comes back: only a window nobody moved returns to it.
        self.vela.randr("--output", "HEADLESS-3", "--on")
        other = self.vela.open_window(200, 100)
        self.press(LEFT, other, "HEADLESS-3")
        self.assertEqual(self.vela.state().window(window)["output"], "HEADLESS-1")

    def test_dialogs_follow(self):
        for fullscreen in (False, True):
            with self.subTest(fullscreen=fullscreen):
                self.start()
                self.vela.input("move", 600, 400)
                self.vela.open_window(command=[tool("vela-pattern"), *["--fullscreen-parent"] * fullscreen,
                                               "--transient-delay", "0", "360", "260"])
                state = self.vela.wait_for(lambda s: len(s.windows) == 2, what="the dialog")
                ids = {w["title"]: w["id"] for w in state.windows}
                parent, dialog = ids["vela-pattern"], ids["vela-pattern-transient"]
                self.assertEqual(state.window(parent)["fullscreen"], fullscreen)
                before = self.vela.wait_still(dialog)
                # The dialog alone, when it is the active one.
                self.vela.wait_for(lambda s: s["focused"] == dialog, what="the dialog active")
                self.press(RIGHT, dialog, "HEADLESS-2")
                self.assertEqual(self.vela.state().window(parent)["output"], "HEADLESS-1")
                self.press(LEFT, dialog, "HEADLESS-1")
                self.vela.command(f"window {parent} activate")
                self.vela.wait_for(lambda s: s["focused"] == parent, what="the parent active")
                self.press(RIGHT, parent, "HEADLESS-2")
                self.assertEqual(self.vela.wait_still(dialog), (before[0] + self.second["x"], *before[1:]))
                self.vela.stop()

    def x11_env(self):
        display = self.vela.wait_for_log("Xwayland on DISPLAY=",
                                         lambda line: line.split("DISPLAY=", 1)[1].split()[0])
        return dict(self.vela.client_env, DISPLAY=display)

    def test_leaving_fullscreen_stays_on_the_monitor(self):
        self.start(second="1920x1080")
        self.vela.input("move", 600, 400)
        env, path = self.x11_env(), os.path.join(self.vela.directory, "xid")
        window = self.vela.open_window(command=[tool("vela-x11"), "--id-file", path, "300", "200"], env=env)
        with open(path, encoding="ascii") as f:
            xid = f.read().strip()
        for state in ("on", "off"):
            subprocess.run([tool("vela-x11"), "--fullscreen", xid, state], env=env, check=True)
            self.vela.wait_for(lambda s, on=state == "on": s.window(window)["fullscreen"] == on, what=state)
            if state == "on":
                self.assertEqual(self.press(RIGHT, window, "HEADLESS-2"), box(self.second))
        self.assert_inside_second(self.vela.wait_still(window))

    def test_wine_backdrop_follows_its_game(self):
        self.start()
        self.vela.clients.append(subprocess.Popen([tool("vela-x11"), "--wine-backdrop", "300", "200"],
                                                  env=self.x11_env()))
        state = self.vela.wait_for(lambda s: len(s.windows) == 2 and all(w["fullscreen"] for w in s.windows)
                                   and any(w["below"] for w in s.windows), timeout=15, what="game and backdrop")
        window = next(w["id"] for w in state.windows if not w["below"])
        self.vela.wait_for(lambda s: s["focused"] == window, what="the game focused")
        start = state.window(window)["output"]
        end = "HEADLESS-1" if start == "HEADLESS-2" else "HEADLESS-2"
        self.press(RIGHT, window, end)
        self.vela.wait_for(lambda s: all(w["output"] == end for w in s.windows), what="the backdrop with it")
        self.assertEqual(self.vela.state()["focused"], window)
        self.vela.wait_for(lambda _: self.vela.pixels(output=1 if end == "HEADLESS-2" else 0).at(640, 360) == ORANGE,
                           read_state=False, what="the game in front of it")

    def test_locked_pointer_goes_with_the_game(self):
        for scale in (1, 1.5):
            with self.subTest(scale=scale):
                self.start(scale, "1920x1080")
                log = self.vela.next_client_log()
                self.vela.input("move", 700, 400)
                window = self.vela.open_window(
                    command=[tool("vela-pattern"), "--fullscreen-parent", "--lock-pointer", "640", "480"])
                self.vela.wait_for(lambda s: s.window(window)["fullscreen"], what="fullscreen")
                self.vela.input("move", 640, 360)
                self.wait_log(log, "vela-pattern: pointer-locked")
                self.press(RIGHT, window, "HEADLESS-2")
                # Still the game's, and never let go on the way.
                self.vela.input("click")
                self.vela.wait_for_client_log(log, pattern_clicked(), "a click in the game")
                with open(log, encoding="utf-8") as f:
                    self.assertNotIn("vela-pattern: pointer-unlocked", f.read())
                # Let go, the pointer is on the monitor the game is on.
                self.vela.input("click", "middle")
                self.wait_log(log, "vela-pattern: pointer-released")
                with open(log, encoding="utf-8") as f:
                    clicks = f.read().count("pointer-button 272 1 window")
                self.vela.input("click")
                self.vela.wait_for_client_log(
                    log, lambda text, n=clicks: text.count("pointer-button 272 1 window") > n, "a click after release")
                self.vela.stop()

    def fullscreen_pattern(self, *args):
        """Fullscreen on the first monitor, the pointer near its right edge."""
        log = self.vela.next_client_log()
        self.vela.input("move", 600, 400)
        window = self.vela.open_window(command=[tool("vela-pattern"), "--fullscreen-parent", *args, "640", "480"])
        self.vela.wait_for(lambda s: s.window(window)["fullscreen"], what="fullscreen")
        self.vela.wait_still(window)
        self.vela.input("move", 1200, 700)
        return window, log

    def test_confined_pointer_goes_to_a_larger_monitor(self):
        # Until the game redraws, its surface doesn't fill the monitor yet: the
        # pointer must not fall off it, or it would lose its constraint.
        self.start(second="2560x1440")
        window, log = self.fullscreen_pattern("--confine-pointer")
        self.wait_log(log, "vela-pattern: pointer-confined")
        self.press(RIGHT, window, "HEADLESS-2")
        self.vela.input("click")
        self.vela.wait_for_client_log(log, pattern_clicked(), "a click in the game")
        self.press(LEFT, window, "HEADLESS-1")
        with open(log, encoding="utf-8") as f:
            self.assertNotIn("vela-pattern: pointer-unconfined", f.read())

    def test_button_held_during_the_move(self):
        self.start()
        window, log = self.fullscreen_pattern("--log-motion")
        with self.vela.input_session() as send:
            send("down")
            send("key", RIGHT)
            self.vela.wait_for(lambda s: s.window(window)["output"] == "HEADLESS-2", what="moved")
            self.vela.wait_still(window)
            send("rel", -10, 0)
            self.wait_log(log, "vela-pattern: pointer-motion 1190.0 700.0")
            send("up")

    def test_x11_game_gets_its_clicks_after_the_move(self):
        for scale in (1, 1.25, 1.5):
            with self.subTest(scale=scale):
                self.start(scale, "1920x1080")
                clicks = os.path.join(self.vela.directory, "clicks")
                window = self.vela.open_window(env=self.x11_env(), command=[
                    tool("vela-x11"), "--start-fullscreen", "--clicks", clicks, "640", "480"])
                self.vela.wait_for(lambda s: s.window(window)["fullscreen"], what="fullscreen")
                self.vela.wait_still(window)
                self.vela.input("move", 1200, 700)
                self.press(RIGHT, window, "HEADLESS-2")
                self.vela.input("click")
                self.vela.wait_for_client_log(clicks, lambda text: len(text.splitlines()) >= 2, "a click in the game")
                with open(clicks, encoding="ascii") as f:
                    x, y, _, root_y = map(int, f.readline().split())
                self.assertEqual((x, y, root_y), (1200, 700, 700)) # the same pixel of the game
                self.vela.stop()

    def test_x11_button_released_after_the_move(self):
        self.start(second="1920x1080")
        clicks = os.path.join(self.vela.directory, "clicks")
        window = self.vela.open_window(env=self.x11_env(), command=[
            tool("vela-x11"), "--start-fullscreen", "--clicks", clicks, "640", "480"])
        self.vela.wait_for(lambda s: s.window(window)["fullscreen"], what="fullscreen")
        self.vela.wait_still(window)
        with self.vela.input_session() as send:
            send("move", 1200, 700, "down", "sleep", 50, "key", RIGHT)
            self.vela.wait_for(lambda s: s.window(window)["output"] == "HEADLESS-2", what="moved")
            self.vela.wait_still(window)
            send("up")
        self.vela.wait_for_client_log(clicks, lambda text: len(text.splitlines()) >= 2, "the release")
        with open(clicks, encoding="ascii") as f:
            self.assertEqual(f.read().splitlines(), ["1200 700 1200 700", "1200 700 2480 700"])

    def test_x11_game_holding_the_pointer(self):
        # Mouse look: Xwayland locks the pointer, which gets no motion then.
        self.start(second="1920x1080")
        clicks, log = os.path.join(self.vela.directory, "clicks"), self.vela.next_client_log()
        window = self.vela.open_window(env=self.x11_env(), command=[
            tool("vela-x11"), "--start-fullscreen", "--grab-pointer", "--clicks", clicks, "640", "480"])
        self.vela.wait_for(lambda s: s.window(window)["fullscreen"], what="fullscreen")
        self.vela.wait_still(window)
        self.vela.input("move", 1200, 700, "click")
        self.wait_log(log, "vela-x11: pointer held")
        self.press(RIGHT, window, "HEADLESS-2")
        self.vela.input("click")
        self.vela.wait_for_client_log(clicks, lambda text: len(text.splitlines()) >= 4, "a click in the game")
        with open(clicks, encoding="ascii") as f:
            x, y, root_x, _ = map(int, f.read().splitlines()[2].split())
        self.assertTrue(0 <= x < 1920 and 0 <= y < 1080, "on the game")
        self.assertEqual(root_x - x, 1280, "on the monitor it went to")

    def test_the_taskbars_are_told(self):
        self.start()
        window = self.on_first()
        shell = self.vela.fake_shell()
        self.press(RIGHT, window, "HEADLESS-2")
        shell.wait_for("workspaces ", containing="HEADLESS-2")

    def test_moved_twice_with_a_button_held(self):
        # Off the smaller monitor meanwhile: back, it is where it was.
        self.start(size="1920x1080@60", second="1280x720")
        log = self.vela.next_client_log()
        self.vela.input("move", 600, 400)
        window = self.vela.open_window(
            command=[tool("vela-pattern"), "--fullscreen-parent", "--log-motion", "640", "480"])
        self.vela.wait_for(lambda s: s.window(window)["fullscreen"], what="fullscreen")
        self.vela.wait_still(window)
        with self.vela.input_session() as send:
            send("move", 1800, 700, "down")
            for combo, output in ((RIGHT, "HEADLESS-2"), (LEFT, "HEADLESS-1")):
                send("key", combo)
                self.vela.wait_for(lambda s, output=output: s.window(window)["output"] == output, what=output)
                self.vela.wait_still(window)
            send("rel", -10, 0)
            self.wait_log(log, "vela-pattern: pointer-motion 1790.0 700.0")
            send("up")

    def test_pointer_of_a_normal_window_stays(self):
        self.start()
        below_log = self.vela.next_client_log()
        self.vela.input("move", 640, 360)
        below = self.vela.open_window(command=[tool("vela-pattern"), "--log-pointer", "700", "600"])
        self.vela.wait_still(below)
        window = self.on_first()
        x, y, w, h = self.vela.wait_still(window)
        self.vela.input("move", x + w // 2, y + h // 2)
        self.press(RIGHT, window, "HEADLESS-2")
        self.vela.input("click")
        self.vela.wait_for_client_log(below_log, pattern_clicked(), "a click where the pointer was")

    def test_super_does_not_open_start_or_leave_the_taskbar(self):
        self.start()
        panel(self.vela, "taskbar", "move-taskbar")
        shell = self.vela.fake_shell()
        window = game(self.vela)
        before = self.vela.pixels().at(200, 700)
        self.press(RIGHT, window, "HEADLESS-2")
        self.press(LEFT, window, "HEADLESS-1")
        self.vela.wait_for(lambda _: self.vela.pixels().at(200, 700) == before, read_state=False,
                           what="the game above the taskbar")
        shell.barrier()
        self.assertFalse(shell.received("toggle-start"))


if __name__ == "__main__":
    unittest.main()
