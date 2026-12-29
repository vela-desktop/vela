# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Touchscreens and pens (touch.c, docs/touch.md step 1), with the test
devices of test-touch and test-pen: native wl_touch for apps that listen to
it, an emulated pointer for the others, press and hold, two fingers, the
pointer's one owner, Vela's title bar by touch, the mapping to outputs and
the lock."""

import os
import signal
import subprocess
import time
import unittest

from harness import TIME_SCALE, Image, Session, pattern_clicked, tool

TITLE = 32  # VELA_DECORATION_HEIGHT
BUTTON = 46  # VELA_DECORATION_BUTTON_WIDTH


def device_point(dx, dy, transform):
    """The device's raw 0-1 point that lands on (dx, dy) of an output
    rotated by `transform`, inverting wlroots' apply_output_transform()."""
    return {
        0: (dx, dy),
        1: (dy, 1 - dx),  # 90
        2: (1 - dx, 1 - dy),  # 180
        3: (1 - dy, dx),  # 270
    }[transform]


def lines(text):
    return text.splitlines()


MAGENTA = (255, 0, 255)  # vela-pattern --drag-icon
GREEN = (0, 255, 0)  # vela-pattern --cursor surface


def touch_ready(path):
    """How many times the vela-pattern logging to `path` got its wl_touch."""
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            return lines(f.read()).count("vela-pattern: touch-ready")
    except FileNotFoundError:
        return 0


def wait_touch_ready(vela, path, count=1):
    """Until the app has bound wl_touch `count` times: the seat's touch
    capability reaches it on its own socket, and a touch sent before its
    get_touch would find nothing to reach."""
    vela.wait_for_client_log(path, lambda t: lines(t).count("vela-pattern: touch-ready") >= count,
                             "the app's wl_touch")


def add_screen(vela, *logs):
    """test-touch add screen, then wait until each --log-touch app in `logs`
    has its wl_touch."""
    counts = [touch_ready(log) for log in logs]
    vela.touch("add", "screen")
    for log, count in zip(logs, counts):
        wait_touch_ready(vela, log, count + 1)


class TouchSession(unittest.TestCase):
    def setUp(self):
        self.vela = Session(lock_hold_ms=8000)
        self.vela.start()
        self.shell = self.vela.fake_shell()

    def tearDown(self):
        self.vela.stop()

    # ------------------------------------------------------------ helpers --

    def pattern(self, *options, width=400, height=300):
        """A vela-pattern window with `options`: its id and its log."""
        log = self.vela.next_client_log()
        window = self.vela.open_window(command=[tool("vela-pattern"), *options, str(width), str(height)])
        self.vela.wait_for(lambda s: s["focused"] == window, what="the window focused")
        return window, log

    def log(self, path):
        with open(path, encoding="utf-8", errors="replace") as f:
            return f.read()

    def wait_log(self, path, condition, what):
        self.vela.wait_for_client_log(path, condition, what)

    def at(self, lx, ly, output=None):
        """A layout point as the device's 0-1 range, on the first output."""
        out = output or self.vela.state().output
        return (lx - out["x"]) / out["w"], (ly - out["y"]) / out["h"]

    def frame(self, window):
        w = self.vela.state().window(window)
        return w["x"], w["y"], w["w"], w["h"]

    def tap(self, device, lx, ly, finger=0):
        x, y = self.at(lx, ly)
        self.vela.touch(device, "down", finger, x, y)
        self.vela.touch(device, "up", finger)

    def write_config(self, *lines):
        os.makedirs(os.path.dirname(self.vela.config_path()), exist_ok=True)
        with open(self.vela.config_path(), "a", encoding="utf-8") as config:
            config.write("".join(line + "\n" for line in lines))

    def sleep(self, seconds):
        time.sleep(seconds * TIME_SCALE)


class Touch(TouchSession):
    # ------------------------------------------------------- native touch --

    def test_native_touch_reaches_a_touch_client(self):
        window, log = self.pattern("--log-touch", "--log-pointer")
        add_screen(self.vela, log)
        x, y, w, h = self.frame(window)
        fx, fy = self.at(x + 100, y + 50)
        self.vela.touch("screen", "down", 0, fx, fy)
        gx, gy = self.at(x + 200, y + 80)
        self.vela.touch("screen", "down", 1, gx, gy)
        mx, my = self.at(x + 120, y + 60)
        self.vela.touch("screen", "move", 0, mx, my)
        self.vela.touch("screen", "up", 0)
        self.vela.touch("screen", "up", 1)
        self.wait_log(log, lambda t: "vela-pattern: touch-up 1" in lines(t), "both fingers lifted in the app")
        text = lines(self.log(log))
        self.assertIn("vela-pattern: touch-down 0 100.0 50.0", text)
        self.assertIn("vela-pattern: touch-down 1 200.0 80.0", text)
        self.assertIn("vela-pattern: touch-motion 0 120.0 60.0", text)
        self.assertIn("vela-pattern: touch-up 0", text)
        self.assertIn("vela-pattern: touch-frame", text)
        # Native touch doesn't drive the pointer.
        self.assertFalse([line for line in text if line.startswith("vela-pattern: pointer-button")])

    def test_native_touch_while_super_is_held_does_not_open_start(self):
        window, log = self.pattern("--log-touch")
        add_screen(self.vela, log)
        x, y, _, _ = self.frame(window)
        with self.vela.input_session() as send:
            send("keydown", "super")
            self.tap("screen", x + 120, y + 100)
            self.wait_log(log, lambda t: "touch-up" in t, "the native tap")
            send("keyup", "super")
        self.shell.barrier()
        self.assertFalse(self.shell.received("toggle-start"))
        self.vela.keys("super")
        self.shell.wait_for("toggle-start")

    # --------------------------------------------------- emulated pointer --

    def test_tap_on_a_client_without_touch_is_a_click(self):
        window, log = self.pattern("--log-pointer")
        self.vela.touch("add", "screen")
        x, y, w, h = self.frame(window)
        self.tap("screen", x + 150, y + 100)
        self.wait_log(log, pattern_clicked(), "a click in the app")
        text = lines(self.log(log))
        self.assertIn("vela-pattern: pointer-button-at 272 1 150.0 100.0", text)
        # The press and the release in different frames (§5.6).
        press = text.index("vela-pattern: pointer-button 272 1 window")
        release = text.index("vela-pattern: pointer-button 272 0 window")
        self.assertIn("vela-pattern: pointer-frame", text[press:release])

    def test_drag_presses_where_the_finger_went_down(self):
        window, log = self.pattern("--log-pointer")
        self.vela.touch("add", "screen")
        x, y, w, h = self.frame(window)
        self.vela.touch("screen", "down", 0, *self.at(x + 100, y + 100))
        self.vela.touch("screen", "move", 0, *self.at(x + 103, y + 100))  # within the tolerance
        self.vela.touch("screen", "move", 0, *self.at(x + 140, y + 100))
        self.vela.touch("screen", "move", 0, *self.at(x + 180, y + 120))
        self.vela.touch("screen", "up", 0)
        self.wait_log(log, pattern_clicked(), "a press and a release in the app")
        text = lines(self.log(log))
        self.assertIn("vela-pattern: pointer-button-at 272 1 100.0 100.0", text)
        self.assertIn("vela-pattern: pointer-button-at 272 0 180.0 120.0", text)

    def test_press_and_hold_is_a_right_click_at_the_lift(self):
        window, log = self.pattern("--log-pointer")
        self.vela.touch("add", "screen")
        x, y, w, h = self.frame(window)
        self.vela.touch("screen", "down", 0, *self.at(x + 150, y + 100))
        self.sleep(0.8)
        # Nothing yet: the right click comes when the finger lifts.
        self.assertFalse([line for line in lines(self.log(log)) if line.startswith("vela-pattern: pointer-button")])
        self.vela.touch("screen", "move", 0, *self.at(x + 170, y + 110))
        self.vela.touch("screen", "up", 0)
        self.wait_log(log, lambda t: "vela-pattern: pointer-button 273 0 window" in lines(t), "a right click")
        text = lines(self.log(log))
        self.assertIn("vela-pattern: pointer-button-at 273 1 170.0 110.0", text)
        self.assertNotIn("vela-pattern: pointer-button 272 1 window", text)

    def test_two_finger_tap_is_a_right_click(self):
        window, log = self.pattern("--log-pointer")
        self.vela.touch("add", "screen")
        x, y, w, h = self.frame(window)
        self.vela.touch("screen", "down", 0, *self.at(x + 150, y + 100))
        self.vela.touch("screen", "down", 1, *self.at(x + 190, y + 100))
        self.vela.touch("screen", "up", 0)
        self.vela.touch("screen", "up", 1)
        self.wait_log(log, lambda t: "vela-pattern: pointer-button 273 0 window" in lines(t), "a right click")
        self.assertNotIn("vela-pattern: pointer-button 272 1 window", lines(self.log(log)))

    def test_two_finger_tap_with_fingers_apart(self):
        # A hand puts the second finger down well after the 40 ms wait; the
        # tap still counts while both lift before the hold time (raised so
        # that a slow machine stays within it).
        window, log = self.pattern("--log-pointer")
        self.write_config("touch-hold-time=2000")
        self.vela.command("reload-config")
        self.vela.touch("add", "screen")
        x, y, w, h = self.frame(window)
        self.vela.touch("screen", "down", 0, *self.at(x + 150, y + 100))
        self.sleep(0.15)
        self.vela.touch("screen", "down", 1, *self.at(x + 190, y + 100))
        self.vela.touch("screen", "up", 0)
        self.vela.touch("screen", "up", 1)
        self.wait_log(log, lambda t: "vela-pattern: pointer-button 273 0 window" in lines(t), "a right click")
        text = lines(self.log(log))
        self.assertIn("vela-pattern: pointer-button-at 273 1 150.0 100.0", text)
        self.assertNotIn("vela-pattern: pointer-button 272 1 window", text)

    def test_two_fingers_scroll(self):
        window, log = self.pattern("--log-pointer")
        self.vela.touch("add", "screen")
        x, y, w, h = self.frame(window)
        self.vela.touch("screen", "down", 0, *self.at(x + 150, y + 200))
        self.vela.touch("screen", "down", 1, *self.at(x + 190, y + 200))
        for step in range(1, 5):
            self.vela.touch("screen", "move", 0, *self.at(x + 150, y + 200 - 20 * step))
            self.vela.touch("screen", "move", 1, *self.at(x + 190, y + 200 - 20 * step))
        self.vela.touch("screen", "up", 0)
        self.vela.touch("screen", "up", 1)
        self.wait_log(log, lambda t: "vela-pattern: pointer-axis-stop 0" in lines(t), "the scroll stopped")
        text = lines(self.log(log))
        axis = [float(line.split()[3]) for line in text if line.startswith("vela-pattern: pointer-axis 0 ")]
        # Fingers moving up scroll the content down: positive values.
        self.assertTrue(axis and all(value > 0 for value in axis), axis)
        self.assertFalse([line for line in text if line.startswith("vela-pattern: pointer-button")])

    def test_mouse_ends_a_two_finger_scroll(self):
        window, log = self.pattern("--log-pointer")
        self.vela.touch("add", "screen")
        x, y, w, h = self.frame(window)

        def scroll_a_little():
            self.vela.touch("screen", "down", 0, *self.at(x + 150, y + 200))
            self.vela.touch("screen", "down", 1, *self.at(x + 190, y + 200))
            for step in range(1, 3):
                self.vela.touch("screen", "move", 0, *self.at(x + 150, y + 200 - 20 * step))
                self.vela.touch("screen", "move", 1, *self.at(x + 190, y + 200 - 20 * step))
            self.wait_log(log, lambda t: any(line.startswith("vela-pattern: pointer-axis 0 ") for line in lines(t)[mark:]),
                          "the scroll")

        def ended(what):
            self.wait_log(log, lambda t: "vela-pattern: pointer-axis-stop 0" in lines(t)[mark:], what)
            # The fingers go on: nothing more is scrolled.
            after = len(lines(self.log(log)))
            self.vela.touch("screen", "move", 0, *self.at(x + 150, y + 60))
            self.vela.touch("screen", "move", 1, *self.at(x + 190, y + 60))
            self.vela.touch("screen", "up", 0)
            self.vela.touch("screen", "up", 1)
            self.sleep(0.2)
            self.assertFalse([line for line in lines(self.log(log))[after:]
                              if line.startswith("vela-pattern: pointer-axis")])

        with self.vela.input_session() as send:
            mark = len(lines(self.log(log)))
            scroll_a_little()
            send("move", x + 300, y + 100)  # the stop reaches the window it scrolled
            ended("the stop when the mouse moves")
            mark = len(lines(self.log(log)))
            scroll_a_little()
            send("down", "right")
            ended("the stop when a mouse button goes down")
            send("up", "right")

    def test_second_finger_after_the_press_is_ignored(self):
        window, log = self.pattern("--log-pointer")
        self.vela.touch("add", "screen")
        x, y, w, h = self.frame(window)
        self.vela.touch("screen", "down", 0, *self.at(x + 100, y + 100))
        self.vela.touch("screen", "move", 0, *self.at(x + 140, y + 100))  # the button goes down
        self.vela.touch("screen", "down", 1, *self.at(x + 200, y + 100))
        self.vela.touch("screen", "move", 1, *self.at(x + 200, y + 50))
        self.vela.touch("screen", "up", 0)
        # The second finger, still down, never takes over the pointer.
        self.vela.touch("screen", "move", 1, *self.at(x + 250, y + 50))
        self.vela.touch("screen", "up", 1)
        # The next first finger starts a new sequence.
        self.tap("screen", x + 300, y + 200)
        self.wait_log(log, lambda t: "vela-pattern: pointer-button-at 272 0 300.0 200.0" in lines(t), "the tap")
        text = lines(self.log(log))
        self.assertFalse([line for line in text if line.startswith("vela-pattern: pointer-axis")])
        self.assertEqual(text.count("vela-pattern: pointer-button 272 1 window"), 2)

    # -------------------------------------------------- the pointer's owner --

    def test_mouse_button_held_ignores_a_touch(self):
        window, log = self.pattern("--log-pointer")
        self.vela.touch("add", "screen")
        x, y, w, h = self.frame(window)
        with self.vela.input_session() as send:
            send("move", x + 50, y + 50, "down")
            self.tap("screen", x + 200, y + 150)
            self.sleep(0.2)
            send("up")
        self.wait_log(log, pattern_clicked(), "the mouse click")
        text = lines(self.log(log))
        self.assertEqual(text.count("vela-pattern: pointer-button 272 1 window"), 1)
        self.assertIn("vela-pattern: pointer-button-at 272 0 50.0 50.0", text)

    def test_finger_drag_ignores_the_mouse(self):
        window, log = self.pattern("--log-pointer")
        self.vela.touch("add", "screen")
        x, y, w, h = self.frame(window)
        self.vela.touch("screen", "down", 0, *self.at(x + 100, y + 100))
        self.vela.touch("screen", "move", 0, *self.at(x + 150, y + 100))
        self.vela.input("move", x + 300, y + 250, "click", "right")
        self.vela.touch("screen", "move", 0, *self.at(x + 160, y + 110))
        self.vela.touch("screen", "up", 0)
        self.wait_log(log, pattern_clicked(), "the finger's click")
        text = lines(self.log(log))
        self.assertNotIn("vela-pattern: pointer-button 273 1 window", text)
        self.assertIn("vela-pattern: pointer-button-at 272 0 160.0 110.0", text)

    def test_both_mice_must_release_before_touch_can_press(self):
        window, log = self.pattern("--log-pointer")
        x, y, _, _ = self.frame(window)
        with self.vela.input_session() as first, self.vela.input_session() as second:
            first("move", x + 50, y + 50, "down")
            second("down")
            self.vela.touch("add", "screen")
            first("up")
            self.tap("screen", x + 200, y + 100)
            second("rel", 10, 0, "up")
        self.tap("screen", x + 250, y + 150)
        self.wait_log(log, lambda t: "pointer-button-at 272 0 250.0 150.0" in t, "a tap after both releases")
        buttons = [line.split()[3:] for line in lines(self.log(log)) if "pointer-button-at" in line]
        self.assertEqual(buttons, [["1", "50.0", "50.0"], ["0", "60.0", "50.0"],
                                   ["1", "250.0", "150.0"], ["0", "250.0", "150.0"]])

    def test_a_waiting_pair_cannot_scroll_another_window(self):
        below, log = self.pattern("--log-pointer", width=700, height=500)
        bx, by, _, _ = self.frame(below)
        window, _ = self.pattern("--log-pointer", width=300, height=200)
        x, y, _, _ = self.frame(window)
        self.vela.touch("add", "screen")
        self.vela.touch("screen", "down", 0, *self.at(x + 150, y + 100))
        self.vela.touch("screen", "down", 1, *self.at(x + 190, y + 100))
        self.vela.input("move", bx + 100, by + 100)
        for i in range(2):
            self.vela.touch("screen", "move", i, *self.at(x + 150 + i * 40, y + 50))
        self.vela.touch("screen", "up", 0)
        self.vela.touch("screen", "up", 1)
        self.vela.input("click")
        self.wait_log(log, pattern_clicked(), "a click on the window under the mouse")
        self.assertNotIn("pointer-axis", self.log(log))

    def test_window_over_a_scroll_receives_neither_deltas_nor_stop(self):
        window, log = self.pattern("--log-pointer")
        x, y, w, h = self.frame(window)
        self.vela.touch("add", "screen")
        for i in range(2):
            self.vela.touch("screen", "down", i, *self.at(x + w // 2 + i * 40, y + h // 2))
        self.vela.touch("screen", "move", 0, *self.at(x + w // 2, y + h // 2 - 30))
        self.wait_log(log, lambda t: "pointer-axis 0 " in t, "scrolling over the first window")
        _, covering = self.pattern("--log-pointer", width=300, height=200)
        self.vela.touch("screen", "move", 1, *self.at(x + w // 2 + 40, y + h // 2 - 30))
        self.vela.touch("screen", "up", 0)
        self.vela.touch("screen", "up", 1)
        self.vela.input("click")
        self.wait_log(covering, pattern_clicked(), "a click on the new window")
        self.assertNotIn("pointer-axis", self.log(covering))
        self.wait_log(log, lambda t: "pointer-axis-stop 0" in t, "scroll stop before leaving")

    # ---------------------------------------------------------- the pen --

    def test_pen_as_a_mouse(self):
        window, log = self.pattern("--log-pointer")
        self.vela.pen("add", "pen")
        x, y, w, h = self.frame(window)
        self.vela.pen("pen", "in", *self.at(x + 120, y + 80))
        self.vela.pen("pen", "down")
        self.vela.pen("pen", "move", *self.at(x + 130, y + 90))
        self.vela.pen("pen", "up")
        self.vela.pen("pen", "button", 1, "pressed")
        self.vela.pen("pen", "button", 1, "released")
        self.vela.pen("pen", "out")
        self.wait_log(log, lambda t: "vela-pattern: pointer-button 273 0 window" in lines(t), "the barrel button")
        text = lines(self.log(log))
        self.assertIn("vela-pattern: pointer-button-at 272 1 120.0 80.0", text)
        self.assertIn("vela-pattern: pointer-button-at 272 0 130.0 90.0", text)

    def test_pen_leaving_with_the_tip_down_releases(self):
        window, log = self.pattern("--log-pointer")
        self.vela.pen("add", "pen")
        x, y, w, h = self.frame(window)
        self.vela.pen("pen", "in", *self.at(x + 120, y + 80))
        self.vela.pen("pen", "down")
        self.vela.pen("pen", "out")
        self.wait_log(log, pattern_clicked(), "the press and its release")

    def test_stationary_pen_presses_at_its_own_position(self):
        window, log = self.pattern("--log-pointer")
        x, y, _, _ = self.frame(window)
        self.vela.pen("add", "pen")
        self.vela.pen("pen", "in", *self.at(x + 120, y + 80))
        with self.vela.input_session() as send:
            send("move", x + 220, y + 180, "down")
            self.vela.pen("pen", "down")
            self.vela.pen("pen", "up")
            send("up")
            self.vela.pen("pen", "down")
            self.vela.pen("pen", "up")
            send("move", x + 250, y + 200)
            self.vela.pen("pen", "button", 1, "pressed")
            self.vela.pen("pen", "button", 1, "released")
        self.wait_log(log, lambda t: "pointer-button 273 0 window" in t, "a barrel click")
        buttons = [line.split()[2:] for line in lines(self.log(log)) if "pointer-button-at" in line]
        expected = [[button, state, px, py]
                    for button, px, py in (("272", "220.0", "180.0"), ("272", "120.0", "80.0"),
                                           ("273", "120.0", "80.0")) for state in ("1", "0")]
        self.assertEqual(buttons, expected)

    def test_barrel_click_uses_the_position_reached_while_disabled(self):
        window, log = self.pattern("--log-pointer")
        x, y, _, _ = self.frame(window)
        self.vela.pen("add", "pen")
        self.vela.pen("pen", "in", *self.at(x + 120, y + 80))
        self.write_config("touchscreen=no")
        self.vela.command("reload-config")
        self.vela.pen("pen", "move", *self.at(x + 210, y + 160))
        self.vela.input("click", "middle")
        self.write_config("touchscreen=yes")
        self.vela.command("reload-config")
        self.vela.pen("pen", "button", 1, "pressed")
        self.vela.pen("pen", "button", 1, "released")
        self.wait_log(log, lambda t: "pointer-button 273 0 window" in t, "a barrel click")
        self.assertIn("pointer-button-at 274 0 120.0 80.0", self.log(log))
        self.assertIn("pointer-button-at 273 0 210.0 160.0", self.log(log))

    def test_pen_down_while_disabled_waits_for_a_fresh_stroke(self):
        window, log = self.pattern("--log-pointer")
        x, y, _, _ = self.frame(window)
        self.vela.pen("add", "pen")
        self.write_config("touchscreen=no")
        self.vela.command("reload-config")
        self.vela.pen("pen", "in", *self.at(x + 100, y + 100))
        self.vela.pen("pen", "down")
        self.write_config("touchscreen=yes")
        self.vela.command("reload-config")
        self.vela.input("move", x + 80, y + 80)
        self.vela.pen("pen", "move", *self.at(x + 150, y + 120))
        self.vela.pen("pen", "button", 1, "pressed")
        self.vela.pen("pen", "button", 1, "released")
        self.vela.input("click", "middle")
        self.vela.pen("pen", "out")
        self.vela.pen("pen", "in", *self.at(x + 200, y + 120))
        self.vela.pen("pen", "down")
        self.vela.pen("pen", "up")
        self.wait_log(log, pattern_clicked(), "a new stroke")
        self.assertIn("pointer-button-at 274 0 80.0 80.0", self.log(log))
        self.assertNotIn("pointer-button 273", self.log(log))
        self.assertIn("pointer-button-at 272 0 200.0 120.0", self.log(log))

    def test_output_reconfigured_with_the_pen_tip_down_clicks_nothing(self):
        window, log = self.pattern("--log-pointer")
        self.vela.pen("add", "pen")
        x, y, w, h = self.frame(window)
        self.vela.pen("pen", "in", *self.at(x + 120, y + 80))
        self.vela.pen("pen", "down")
        self.wait_log(log, lambda t: "vela-pattern: pointer-button 272 1 window" in lines(t), "the press")
        self.vela.randr("--output", "HEADLESS-1", "--scale", "1.5")
        self.vela.wait_for(lambda s: s.output["scale"] == 1.5, what="the new scale")
        self.vela.pen("pen", "up")
        self.vela.pen("pen", "out")
        self.sleep(0.3)
        # Left without a release, as a finger's (invariant 4).
        self.assertNotIn("vela-pattern: pointer-button 272 0 window", lines(self.log(log)))

    # ------------------------------------------------------- the mapping --

    def test_right_edge_stays_on_the_mapped_output(self):
        self.vela.command("test-output add 1920x1080")
        self.vela.wait_for(lambda s: len(s["outputs"]) == 2, what="a second output")
        self.vela.randr("--output", "HEADLESS-2", "--pos", "1920,0")
        self.write_config("touchscreen-output=HEADLESS-1")
        self.vela.input("move", 300, 300)
        window, log = self.pattern("--fullscreen-parent", "--log-touch", "--log-pointer")
        add_screen(self.vela, log)
        self.vela.pen("add", "pen")
        for angle, transform in (("normal", 0), ("180", 2)):
            with self.subTest(angle=angle):
                self.vela.randr("--output", "HEADLESS-1", "--transform", angle)
                self.vela.wait_for(lambda s: s.window(window)["w"] == 1920 and s.window(window)["x"] == 0,
                                   what="fullscreen on the first output")
                self.vela.wait_still(window)
                mark = len(self.log(log))
                edge = device_point(1.0, 0.5, transform)
                self.vela.touch("screen", "down", 0, *edge)
                self.vela.touch("screen", "up", 0)
                self.vela.pen("pen", "in", *edge)
                self.vela.pen("pen", "down")
                self.vela.pen("pen", "up")
                self.vela.pen("pen", "out")
                self.wait_log(log, lambda t: "pointer-button 272 0 window" in t[mark:], "pen on the last column")
                self.assertIn("touch-down", self.log(log)[mark:])

    def test_unmapped_device_is_ignored_and_the_setting_maps_it(self):
        window, log = self.pattern("--log-pointer")
        self.vela.command("test-output add 1280x720")
        self.vela.wait_for(lambda s: len(s["outputs"]) == 2, what="a second output")
        self.vela.touch("add", "screen")
        self.vela.wait_for_log("screen is on no output")
        x, y, w, h = self.frame(window)
        self.tap("screen", x + 150, y + 100)
        self.sleep(0.3)
        self.assertNotIn("vela-pattern: pointer-button 272 1 window", lines(self.log(log)))
        first = self.vela.state().output
        self.write_config(f"touchscreen-output={first['name']}")
        self.vela.command("reload-config")
        self.vela.wait_for_log("mapped to " + first["name"])
        self.tap("screen", x + 150, y + 100)
        self.wait_log(log, pattern_clicked(), "a click once mapped")

    def test_tap_lands_on_rotated_outputs(self):
        window, log = self.pattern("--log-pointer")
        self.vela.touch("add", "screen")
        for angle, transform in (("90", 1), ("180", 2), ("270", 3), ("normal", 0)):
            with self.subTest(angle=angle):
                self.vela.randr("--output", "HEADLESS-1", "--transform", angle)
                state = self.vela.wait_for(lambda s: s.output["transform"] == transform, what=f"rotated {angle}")
                self.vela.wait_still(window)
                out = state.output
                x, y, w, h = self.frame(window)
                dx, dy = (x + 40 - out["x"]) / out["w"], (y + 30 - out["y"]) / out["h"]
                fx, fy = device_point(dx, dy, transform)
                mark = len(lines(self.log(log)))
                self.vela.touch("screen", "down", 0, fx, fy)
                self.vela.touch("screen", "up", 0)
                self.wait_log(log, lambda t: "vela-pattern: pointer-button 272 0 window" in lines(t)[mark:],
                              f"a click at {angle}")
                self.assertIn("vela-pattern: pointer-button-at 272 1 40.0 30.0", lines(self.log(log))[mark:])
        # A fractional scale: the same logical spot.
        self.vela.randr("--output", "HEADLESS-1", "--scale", "1.5")
        state = self.vela.wait_for(lambda s: s.output["scale"] == 1.5, what="scale 1.5")
        self.vela.wait_still(window)
        out = self.vela.state().output
        x, y, w, h = self.frame(window)
        mark = len(lines(self.log(log)))
        self.vela.touch("screen", "down", 0, (x + 40 - out["x"]) / out["w"], (y + 30 - out["y"]) / out["h"])
        self.vela.touch("screen", "up", 0)
        self.wait_log(log, lambda t: "vela-pattern: pointer-button 272 0 window" in lines(t)[mark:], "a click at 1.5")
        self.assertIn("vela-pattern: pointer-button-at 272 1 40.0 30.0", lines(self.log(log))[mark:])

    def test_second_output_side_by_side(self):
        self.vela.command("test-output add 1280x720")
        state = self.vela.wait_for(lambda s: len(s["outputs"]) == 2, what="a second output")
        second = next(o for o in state["outputs"] if o["name"] == "HEADLESS-2")
        self.write_config("touchscreen-output=HEADLESS-2")
        self.vela.command("reload-config")
        self.vela.touch("add", "screen")
        self.vela.wait_for_log("screen mapped to HEADLESS-2")
        self.vela.input("move", second["x"] + 200, second["y"] + 200)
        window, log = self.pattern("--log-pointer", width=300, height=200)
        self.vela.wait_for(lambda s: s.window(window)["output"] == "HEADLESS-2", what="the window on HEADLESS-2")
        self.vela.wait_still(window)
        x, y, w, h = self.frame(window)
        self.vela.touch("screen", "down", 0, *self.at(x + 50, y + 40, output=second))
        self.vela.touch("screen", "up", 0)
        self.wait_log(log, pattern_clicked(), "a click on the second output")
        self.assertIn("vela-pattern: pointer-button-at 272 1 50.0 40.0", lines(self.log(log)))
        # Its output turned off with a finger dragging: the sequence ends,
        # nothing is carried to the other output.
        self.vela.touch("screen", "down", 0, *self.at(x + 100, y + 100, output=second))
        self.vela.touch("screen", "move", 0, *self.at(x + 150, y + 100, output=second))
        self.wait_log(log, lambda t: lines(t).count("vela-pattern: pointer-button 272 1 window") == 2, "the press")
        self.vela.randr("--output", "HEADLESS-2", "--off")
        self.vela.wait_for(lambda s: not next(o for o in s["outputs"] if o["name"] == "HEADLESS-2")["enabled"],
                           what="HEADLESS-2 off")
        self.vela.touch("screen", "move", 0, 0.5, 0.5)
        self.vela.touch("screen", "up", 0)
        # One output left on: rule 2 of §5.2 maps the device to it.
        self.vela.wait_for_log("screen mapped to HEADLESS-1")
        self.sleep(0.2)
        self.assertEqual(lines(self.log(log)).count("vela-pattern: pointer-button 272 0 window"), 1)

    def test_output_reconfigured_during_a_drag_ends_it(self):
        window, log = self.pattern("--log-pointer")
        self.vela.touch("add", "screen")
        x, y, w, h = self.frame(window)
        self.vela.touch("screen", "down", 0, *self.at(x + 100, y + 100))
        self.vela.touch("screen", "move", 0, *self.at(x + 150, y + 100))
        self.wait_log(log, lambda t: "vela-pattern: pointer-button 272 1 window" in lines(t), "the press")
        self.vela.randr("--output", "HEADLESS-1", "--scale", "1.5")
        self.vela.wait_for(lambda s: s.output["scale"] == 1.5, what="the new scale")
        self.vela.touch("screen", "move", 0, 0.5, 0.5)
        self.vela.touch("screen", "up", 0)
        self.sleep(0.3)
        # Left without a release: nothing is clicked or dropped.
        self.assertNotIn("vela-pattern: pointer-button 272 0 window", lines(self.log(log)))
        self.vela.randr("--output", "HEADLESS-1", "--scale", "1")
        self.vela.wait_for(lambda s: s.output["scale"] == 1, what="scale 1")
        self.vela.wait_still(window)
        x, y, w, h = self.frame(window)
        mark = len(lines(self.log(log)))
        self.tap("screen", x + 60, y + 60)
        self.wait_log(log, lambda t: "vela-pattern: pointer-button 272 0 window" in lines(t)[mark:], "a new tap")

    def test_device_removed_during_a_drag(self):
        window, log = self.pattern("--log-pointer")
        self.vela.touch("add", "screen")
        x, y, w, h = self.frame(window)
        self.vela.touch("screen", "down", 0, *self.at(x + 100, y + 100))
        self.vela.touch("screen", "move", 0, *self.at(x + 150, y + 100))
        self.wait_log(log, lambda t: "vela-pattern: pointer-button 272 1 window" in lines(t), "the press")
        self.vela.touch("screen", "remove")
        self.vela.wait_for(lambda s: not s["touch"], what="the seat without touch")
        # Nothing stuck: the mouse clicks normally.
        self.vela.input("move", x + 200, y + 150, "click")
        self.wait_log(log, lambda t: "vela-pattern: pointer-button-at 272 0 200.0 150.0" in lines(t), "a mouse click")
        self.assertNotIn("vela-pattern: pointer-button-at 272 0 150.0 100.0", lines(self.log(log)))

    def test_native_touch_follows_its_window_moving(self):
        # The window moves under a finger held on it (here a snap; the mouse
        # could drag it too): its motion stays in the window's coordinates.
        window, log = self.pattern("--log-touch")
        add_screen(self.vela, log)
        x, y, w, h = self.frame(window)
        self.vela.touch("screen", "down", 0, *self.at(x + 100, y + 50))
        self.wait_log(log, lambda t: "vela-pattern: touch-down 0 100.0 50.0" in lines(t), "the touch")
        self.vela.command(f"window {window} snap-left")
        self.vela.wait_for(lambda s: s.window(window)["snap"], what="snapped")
        self.vela.wait_still(window)
        nx, ny, nw, nh = self.frame(window)
        self.assertNotEqual((nx, ny), (x, y))
        self.vela.touch("screen", "move", 0, *self.at(nx + 120, ny + 60))
        self.wait_log(log, lambda t: any(line.startswith("vela-pattern: touch-motion 0") for line in lines(t)),
                      "the motion")
        self.assertIn("vela-pattern: touch-motion 0 120.0 60.0", lines(self.log(log)))
        self.vela.touch("screen", "up", 0)

    def test_first_touchscreen_preserves_focus_for_the_first_keyboard(self):
        window, log = self.pattern("--log-touch", "--log-keys")
        add_screen(self.vela, log)
        self.wait_log(log, lambda text: "keyboard-enter" in text, "focus before a keyboard is connected")
        # Each invocation connects a new keyboard, sends its first key and disconnects.
        for key, code in (("a", 30), ("b", 48)):
            self.vela.input("key", key)
            self.wait_log(log, lambda text: f"key {code} 1" in text, f"the first {key} in the focused window")
        self.assertEqual(self.log(log).count("keyboard-enter"), 1)
        self.assertEqual(self.vela.state()["focused"], window)

    def test_touchscreen_back_after_its_removal(self):
        # The app gets a new wl_touch when the capability comes back.
        window, log = self.pattern("--log-touch")
        add_screen(self.vela, log)
        self.vela.touch("screen", "remove")
        self.vela.wait_for(lambda s: not s["touch"], what="the seat without touch")
        add_screen(self.vela, log)
        x, y, w, h = self.frame(window)
        self.tap("screen", x + 80, y + 40)
        self.wait_log(log, lambda t: "vela-pattern: touch-down 0 80.0 40.0" in lines(t), "the touch reaching the app")

    def test_app_cursor_shows_again_with_a_mouse_button_held(self):
        # A native touch hides the cursor while a mouse button is held: when
        # the mouse moves, the app's own cursor is back, without a new enter.
        window, log = self.pattern("--cursor", "surface", "--log-touch", "--log-pointer")
        add_screen(self.vela, log)
        x, y, w, h = self.frame(window)
        px, py = x + 200, y + 150
        with self.vela.input_session() as send:
            send("move", px, py, "sleep", "100", "move", px + 5, py)
            self.wait_cursor(px + 5, py, "the app's own cursor")
            send("down")
            self.wait_log(log, lambda t: "vela-pattern: pointer-button 272 1 window" in lines(t), "the button held")
            self.tap("screen", x + 50, y + 50)
            self.vela.wait_for(lambda s: s["cursorHidden"], what="hidden by the touch")
            send("move", px + 20, py + 10)
            self.vela.wait_for(lambda s: not s["cursorHidden"], what="shown by the mouse")
            self.wait_cursor(px + 20, py + 10, "the app's cursor with the button still held")
            send("up")

    def wait_cursor(self, x, y, what):
        path = os.path.join(self.vela.directory, "cursor.png")

        def green(_):
            self.vela.screenshot(path, region=(x + 4, y + 4, 1, 1), cursor=True)
            return all(abs(a - b) <= 3 for a, b in zip(Image.read(path).at(0, 0), GREEN))

        self.vela.wait_for(green, read_state=False, what=what)

    def test_seat_touch_and_cursor(self):
        window, log = self.pattern("--log-pointer")
        self.assertFalse(self.vela.state()["touch"])
        self.vela.touch("add", "screen")
        self.vela.wait_for(lambda s: s["touch"], what="the seat with touch")
        x, y, w, h = self.frame(window)
        self.tap("screen", x + 100, y + 100)
        self.vela.wait_for(lambda s: s["cursorHidden"], what="the cursor hidden")
        # The mouse moves once the tap's click is over: until its release
        # the finger holds the pointer (invariant 3).
        self.wait_log(log, pattern_clicked(), "the tap's click")
        self.vela.input("move", x + 120, y + 120)
        self.vela.wait_for(lambda s: not s["cursorHidden"], what="the cursor shown again")
        self.vela.pen("add", "pen")
        self.vela.pen("pen", "in", *self.at(x + 50, y + 50))
        self.vela.pen("pen", "down")
        self.vela.wait_for(lambda s: s["cursorHidden"], what="hidden with the pen tip down")
        self.vela.pen("pen", "up")
        self.vela.pen("pen", "move", *self.at(x + 60, y + 60))
        self.vela.wait_for(lambda s: not s["cursorHidden"], what="shown with the pen hovering")

    def test_device_cancel(self):
        native, native_log = self.pattern("--log-touch", width=300, height=200)
        x, y, w, h = self.frame(native)
        add_screen(self.vela, native_log)
        self.vela.touch("screen", "down", 0, *self.at(x + 50, y + 50))
        self.vela.touch("screen", "cancel")
        self.wait_log(native_log, lambda t: "vela-pattern: touch-cancel" in lines(t), "wl_touch.cancel")
        self.assertNotIn("vela-pattern: touch-up 0", lines(self.log(native_log)))
        self.vela.command(f"window {native} close")
        self.vela.wait_for(lambda s: not s.has(native), what="closed")
        window, log = self.pattern("--log-pointer")
        x, y, w, h = self.frame(window)
        # Before the press: nothing reaches the app.
        self.vela.touch("screen", "down", 0, *self.at(x + 50, y + 50))
        self.vela.touch("screen", "cancel")
        # After the press: only a release.
        self.vela.touch("screen", "down", 0, *self.at(x + 100, y + 100))
        self.vela.touch("screen", "move", 0, *self.at(x + 150, y + 100))
        self.vela.touch("screen", "cancel")
        self.wait_log(log, pattern_clicked(), "the press and the release")
        text = lines(self.log(log))
        self.assertEqual(text.count("vela-pattern: pointer-button 272 1 window"), 1)
        self.assertIn("vela-pattern: pointer-button-at 272 1 100.0 100.0", text)

    def test_close_during_a_hold_cannot_click_the_window_underneath(self):
        below, log = self.pattern("--log-pointer", width=700, height=500)
        top, _ = self.pattern("--log-pointer")
        x, y, _, _ = self.frame(top)
        self.vela.touch("add", "screen")
        self.vela.touch("screen", "down", 0, *self.at(x + 150, y + 100))
        self.sleep(0.6)
        self.vela.command(f"window {top} close")
        self.vela.wait_for(lambda s: not s.has(top) and s["focused"] == below, what="the top window gone")
        self.vela.touch("screen", "up", 0)
        bx, by, _, _ = self.frame(below)
        self.tap("screen", bx + 60, by + 60)
        self.wait_log(log, lambda t: "pointer-button-at 272 0 60.0 60.0" in t, "a new tap on the revealed app")
        self.assertNotIn("pointer-button 273", self.log(log))

    def test_covering_a_pending_touch_does_not_transfer_the_click(self):
        self.write_config("touch-hold-time=2000")
        self.vela.touch("add", "screen")
        top, _ = self.pattern("--log-pointer")
        x, y, _, _ = self.frame(top)
        self.vela.touch("screen", "down", 0, *self.at(x + 150, y + 100))
        cover, log = self.pattern("--log-pointer", width=700, height=500)
        self.vela.touch("screen", "up", 0)
        bx, by, _, _ = self.frame(cover)
        self.tap("screen", bx + 60, by + 60)
        self.wait_log(log, lambda t: "pointer-button-at 272 0 60.0 60.0" in t, "a new tap on the covering app")
        self.assertEqual(self.log(log).count("pointer-button 272 1 window"), 1)

    def test_settings_hold_off_and_longer(self):
        window, log = self.pattern("--log-pointer")
        self.write_config("touch-hold-time=1200")
        self.vela.command("reload-config")
        self.vela.touch("add", "screen")
        x, y, w, h = self.frame(window)
        self.vela.touch("screen", "down", 0, *self.at(x + 100, y + 100))
        # The gesture itself, not a wait: scaled for a slow host it would
        # pass the hold time and become the right click it checks against.
        time.sleep(0.7)
        self.vela.touch("screen", "up", 0)
        # 0.7 s is no longer a hold: a tap.
        self.wait_log(log, pattern_clicked(), "a tap")
        self.assertNotIn("vela-pattern: pointer-button 273 1 window", lines(self.log(log)))
        self.write_config("touch-hold=no")
        self.vela.command("reload-config")
        self.vela.wait_for_log("Touch:")  # reloaded
        self.sleep(0.2)
        mark = len(lines(self.log(log)))
        self.vela.touch("screen", "down", 0, *self.at(x + 200, y + 100))
        # Without hold the press comes after the short wait, finger still down.
        self.wait_log(log, lambda t: "vela-pattern: pointer-button 272 1 window" in lines(t)[mark:], "the press")
        self.sleep(0.7)
        self.vela.touch("screen", "up", 0)
        self.wait_log(log, lambda t: "vela-pattern: pointer-button 272 0 window" in lines(t)[mark:], "the release")
        self.assertNotIn("vela-pattern: pointer-button 273 1 window", lines(self.log(log)))

    def test_hold_off_fingers_together_scroll_without_a_click(self):
        window, log = self.pattern("--log-pointer")
        self.write_config("touch-hold=no")
        self.vela.command("reload-config")
        self.vela.touch("add", "screen")
        x, y, w, h = self.frame(window)
        self.vela.touch("screen", "down", 0, *self.at(x + 150, y + 200))
        self.vela.touch("screen", "down", 1, *self.at(x + 190, y + 200))
        for step in range(1, 4):
            self.vela.touch("screen", "move", 0, *self.at(x + 150, y + 200 - 20 * step))
            self.vela.touch("screen", "move", 1, *self.at(x + 190, y + 200 - 20 * step))
        self.vela.touch("screen", "up", 0)
        self.vela.touch("screen", "up", 1)
        self.wait_log(log, lambda t: "vela-pattern: pointer-axis-stop 0" in lines(t), "the scroll")
        self.assertFalse([line for line in lines(self.log(log)) if line.startswith("vela-pattern: pointer-button")])

    def test_interrupted_touch_applies_the_pointer_lock_hint(self):
        self.vela.input("move", 20, 20)
        window, log = self.pattern("--lock-with-hint")
        x, y, _, _ = self.frame(window)
        self.vela.input("move", x + 100, y + 100)
        self.wait_log(log, lambda t: "lock requested" in t and "pointer-locked" in t, "the lock and cursor hint")
        self.vela.touch("add", "screen")
        self.vela.touch("screen", "down", 0, *self.at(x + 150, y + 100))
        self.wait_log(log, lambda t: "pointer-button 272 1 window" in t, "the press")
        self.vela.touch("screen", "remove")
        self.wait_log(log, lambda t: "pointer-unlocked" in t, "the pointer released")
        self.vela.input("rel", 1, 1, "click", "right")
        self.wait_log(log, lambda t: "pointer-button 273 0 window" in t, "a mouse click after unlocking")
        self.assertIn("pointer-button-at 273 0 46.0 68.0", self.log(log))
        self.assertNotIn("pointer-button 272 0 window", self.log(log))

    def test_constrained_pointer_presses_at_once(self):
        self.vela.input("move", 20, 20)
        window, log = self.pattern("--lock-pointer")
        x, y, w, h = self.frame(window)
        self.vela.input("move", x + 100, y + 100)
        self.wait_log(log, lambda t: "vela-pattern: pointer-locked" in lines(t), "the pointer locked")
        self.vela.touch("add", "screen")
        self.vela.touch("screen", "down", 0, *self.at(x + 150, y + 100))
        self.wait_log(log, lambda t: "vela-pattern: pointer-button 272 1 window" in lines(t), "the press at once")
        self.vela.touch("screen", "down", 1, *self.at(x + 190, y + 100))  # no two-finger tap here
        self.vela.touch("screen", "up", 1)
        self.vela.touch("screen", "move", 0, *self.at(x + 200, y + 100))
        self.vela.touch("screen", "up", 0)
        self.wait_log(log, pattern_clicked(), "the release")
        self.vela.pen("add", "pen")
        self.vela.pen("pen", "in", *self.at(x + 250, y + 100))
        self.vela.pen("pen", "down")
        self.vela.pen("pen", "up")
        self.wait_log(log, lambda t: t.count("pointer-button 272 0 window") == 2, "the pen click")
        self.assertEqual(self.log(log).count("pointer-button-at 272 1 100.0 100.0"), 2)
        self.assertEqual(self.log(log).count("pointer-button-at 272 0 100.0 100.0"), 2)
        self.assertNotIn("pointer-unlocked", self.log(log))
        self.assertNotIn("vela-pattern: pointer-button 273 1 window", lines(self.log(log)))

    def test_hold_ring(self):
        window, log = self.pattern("--log-pointer")
        self.vela.touch("add", "screen")
        x, y, w, h = self.frame(window)
        cx, cy = x + 120, y + 120
        before = self.vela.pixels().at(cx, cy)
        self.vela.touch("screen", "down", 0, *self.at(cx, cy))
        self.sleep(0.7)
        # Complete: the fill covers the point, and stays until the lift.
        held = self.vela.pixels()
        self.assertNotEqual(held.at(cx, cy), before)
        self.assertEqual(held.at(cx + 100, cy), self.vela.pixels().at(cx + 100, cy))
        self.vela.touch("screen", "up", 0)
        self.wait_log(log, lambda t: "vela-pattern: pointer-button 273 0 window" in lines(t), "the right click")
        self.vela.wait_for(lambda _: self.vela.pixels().at(cx, cy) == before, read_state=False, what="the ring gone")
        # Without press and hold, no ring.
        self.write_config("touch-hold=no")
        self.vela.command("reload-config")
        self.sleep(0.2)
        self.vela.touch("screen", "down", 0, *self.at(cx, cy))
        self.sleep(0.7)
        self.assertEqual(self.vela.pixels().at(cx, cy), before)
        self.vela.touch("screen", "up", 0)

    def test_hold_ring_stays_on_the_touched_output(self):
        self.vela.command("test-output add 1920x1080")
        self.vela.wait_for(lambda s: len(s["outputs"]) == 2, what="a second output")
        self.vela.randr("--output", "HEADLESS-2", "--pos", "1920,0")
        self.write_config("touchscreen-output=HEADLESS-1")
        self.vela.input("move", 300, 300)
        window, _ = self.pattern("--fullscreen-parent", "--log-pointer")
        add_screen(self.vela)
        self.vela.wait_for(lambda s: s.window(window)["w"] == 1920 and s.window(window)["x"] == 0,
                           what="fullscreen on the first output")
        self.vela.wait_still(window)
        # Outside the 16 px gesture zone, but within the ring's 28 px radius.
        left = self.vela.pixels(0).at(1918, 540)
        right = self.vela.pixels(1).at(2, 540)
        self.vela.touch("screen", "down", 0, 1900 / 1920, 0.5)
        self.sleep(0.7)
        self.assertNotEqual(self.vela.pixels(0).at(1918, 540), left)
        self.assertEqual(self.vela.pixels(1).at(2, 540), right)
        self.vela.touch("screen", "up", 0)

    def test_no_ring_on_native_touch(self):
        window, log = self.pattern("--log-touch")
        add_screen(self.vela, log)
        x, y, w, h = self.frame(window)
        cx, cy = x + 120, y + 120
        before = self.vela.pixels().at(cx, cy)
        self.vela.touch("screen", "down", 0, *self.at(cx, cy))
        self.sleep(0.7)
        self.assertEqual(self.vela.pixels().at(cx, cy), before)
        self.vela.touch("screen", "up", 0)

    def drag_over_a_target(self, options):
        """A finger drags from a source window and stays over a drop target."""
        source, source_log = self.pattern("--drag-source", *options, width=300, height=200)
        self.drag_source = source
        self.vela.command(f"window {source} snap-left")
        # A touch drag reaches only apps with wl_touch (§5.3): the target
        # takes the same input as the source.
        target, target_log = self.pattern("--drop-target", *options, width=300, height=200)
        self.drag_target = target
        self.vela.command(f"window {target} snap-right")
        self.vela.wait_for(lambda s: s.window(source)["snap"] and s.window(target)["snap"], what="side by side")
        self.vela.wait_still(source)
        self.vela.wait_still(target)
        sx, sy, sw, sh = self.frame(source)
        tx, ty, tw, th = self.frame(target)
        add_screen(self.vela, *([source_log, target_log] if "--log-touch" in options else []))
        if "--log-touch" in options:
            # The driver is not the first point the seat assigned. A drag
            # that accidentally tracks point 0 must fail this test.
            self.tap("screen", tx + 100, ty + 100)
            self.wait_log(target_log, lambda t: "touch-up 0" in t, "a previous touch")
        self.vela.touch("screen", "down", 0, *self.at(sx + 100, sy + 100))
        steps = 8
        for step in range(1, steps + 1):
            px = sx + 100 + (tx + 150 - sx - 100) * step / steps
            self.vela.touch("screen", "move", 0, *self.at(px, sy + 100 + (ty + 120 - sy - 100) * step / steps))
            if step == 1:
                self.wait_log(source_log, lambda t: "drag-start" in t, "the source started the drag")
            self.sleep(0.02)
        self.wait_log(target_log, lambda t: any(line.startswith("vela-pattern: drop-enter") for line in lines(t)),
                      "the offer over the target")
        return source_log, target_log

    def drag_between_windows(self, options):
        source_log, target_log = self.drag_over_a_target(options)
        self.vela.touch("screen", "up", 0)
        self.wait_log(target_log, lambda t: "vela-pattern: drop 150.0 120.0" in lines(t), "the drop where the finger lifted")
        self.wait_log(source_log, lambda t: "vela-pattern: drag-finished" in lines(t), "the source told the drop is done")
        self.vela.wait_for(lambda s: s["focused"] == self.drag_target, what="the keyboard with the drop's window")
        return source_log, target_log

    def test_drag_and_drop_from_a_touch_app(self):
        self.drag_between_windows(["--log-touch"])

    def test_drag_and_drop_from_an_emulated_app(self):
        self.drag_between_windows([])

    def test_a_native_drag_does_not_break_an_existing_mouse_grab(self):
        mouse, mouse_log = self.pattern("--log-pointer", "--log-touch", "--drop-target", width=400, height=300)
        self.vela.command(f"window {mouse} snap-left")
        source, source_log = self.pattern("--drag-source", "--log-touch", width=300, height=200)
        self.vela.command(f"window {source} snap-right")
        self.vela.wait_for(lambda s: s.window(source)["snap"] and s.window(mouse)["snap"], what="side by side")
        x, y, _, _ = self.vela.wait_still(mouse)
        sx, sy, _, _ = self.vela.wait_still(source)
        add_screen(self.vela, source_log, mouse_log)
        with self.vela.input_session() as send:
            send("move", x + 60, y + 80, "down", "right")
            self.wait_log(mouse_log, lambda t: "pointer-button 273 1 window" in t, "a held mouse button")
            self.vela.touch("screen", "down", 0, *self.at(sx + 80, sy + 80))
            self.wait_log(source_log, lambda t: "drag-start" in t, "the native drag")
            self.vela.touch("screen", "move", 0, *self.at(x + 120, y + 100))
            self.wait_log(mouse_log, lambda t: "drop-enter" in t, "the offer over the mouse window")
            send("move", sx + 120, sy + 100, "up", "right")
            self.wait_log(mouse_log, lambda t: "pointer-button 273 0 window" in t, "the original mouse release")
            self.vela.touch("screen", "cancel")
        self.assertNotIn("pointer-button 273", self.log(source_log))

    def repeat_drag(self, source_log, target_log):
        x, y, _, _ = self.frame(self.drag_source)
        tx, ty, _, _ = self.frame(self.drag_target)
        mark = len(self.log(source_log))
        target_mark = len(self.log(target_log))
        self.vela.touch("screen", "down", 0, *self.at(x + 60, y + 60))
        self.wait_log(source_log, lambda t: "drag-start" in t[mark:], "a second drag")
        self.vela.touch("screen", "move", 0, *self.at(tx + 120, ty + 60))
        self.wait_log(target_log, lambda t: "drop-enter" in t[target_mark:], "a new offer")
        self.vela.touch("screen", "up", 0)
        self.wait_log(target_log, lambda t: "drop 120.0 60.0" in t[target_mark:], "another drop")
        self.wait_log(source_log, lambda t: "drag-finished" in t[mark:], "the source told of the new drop")

    def test_second_drag_from_the_same_app(self):
        self.repeat_drag(*self.drag_between_windows(["--log-touch"]))

    def test_internal_touch_drag_ends_without_a_data_transfer(self):
        window, log = self.pattern("--internal-drag")
        add_screen(self.vela, log)
        x, y, _, _ = self.frame(window)
        for end in (("up", 0), ("cancel",)):
            mark = len(self.log(log))
            self.vela.touch("screen", "down", 0, *self.at(x + 60, y + 60))
            self.wait_log(log, lambda t: "internal drag requested" in t[mark:], "an app-local drag")
            self.vela.touch("screen", "move", 0, *self.at(x + 140, y + 120))
            self.vela.touch("screen", *end)
            self.wait_log(log, lambda t: "internal drag ended" in t[mark:], "the grab ended")
            event = "touch-up" if end[0] == "up" else "touch-cancel"
            self.wait_log(log, lambda t: event in t[mark:], "the app's touch ended")

    def test_internal_drag_ends_when_the_app_closes(self):
        with self.vela.input_session() as send:
            target, target_log = self.pattern("--log-keys", "--log-touch")
            window, log = self.pattern("--internal-drag")
            add_screen(self.vela, log, target_log)
            x, y, _, _ = self.frame(window)
            self.vela.touch("screen", "down", 0, *self.at(x + 60, y + 60))
            self.wait_log(log, lambda t: "internal drag requested" in t, "an app-local drag")
            self.vela.close_window(window)
            self.vela.touch("screen", "up", 0)
            self.vela.wait_for(lambda s: s["focused"] == target, what="the next app focused")
            send("key", "a")
            self.wait_log(target_log, lambda t: "key 30 1" in t, "the next app receives keys")
            tx, ty, _, _ = self.frame(target)
            self.tap("screen", tx + 100, ty + 80)
            self.wait_log(target_log, lambda t: "touch-up" in t, "the next app receives a tap")

    def test_touch_drag_icon_stays_under_the_finger(self):
        # The mouse elsewhere, and moving meanwhile: the icon is the finger's.
        self.vela.input("move", 5, 5)
        previous, log = self.pattern("--log-touch")
        add_screen(self.vela, log)
        x, y, _, _ = self.frame(previous)
        self.tap("screen", x + 80, y + 80)
        self.wait_log(log, lambda t: "touch-up 0" in t, "the seat used up point zero")
        source, source_log = self.pattern("--drag-icon", "--log-touch", width=300, height=200)
        x, y, w, h = self.frame(source)
        wait_touch_ready(self.vela, source_log, 1)
        fx, fy = x + 100, y + 100
        self.vela.touch("screen", "down", 0, *self.at(fx, fy))
        self.wait_log(source_log, lambda t: "vela-pattern: drag-start" in lines(t), "the drag")
        self.vela.wait_for(lambda _: self.vela.pixels().at(fx + 4, fy + 4) == MAGENTA, read_state=False,
                           what="the icon under the finger")
        self.vela.input("move", 40, 40)
        self.sleep(0.2)
        shot = self.vela.pixels()
        self.assertEqual(shot.at(fx + 4, fy + 4), MAGENTA)
        self.assertNotEqual(shot.at(44, 44), MAGENTA)
        gx, gy = fx + 50, fy + 30
        self.vela.touch("screen", "move", 0, *self.at(gx, gy))
        self.vela.wait_for(lambda _: self.vela.pixels().at(gx + 4, gy + 4) == MAGENTA, read_state=False,
                           what="the icon following the finger")
        self.vela.touch("screen", "up", 0)

    def test_device_removed_during_an_emulated_drag_and_drop_drops_nothing(self):
        source_log, target_log = self.drag_over_a_target([])
        self.vela.touch("screen", "remove")
        # Cancelled, as on the lock: the offer leaves the target and the
        # source can start another drag.
        self.wait_log(target_log, lambda t: "vela-pattern: drop-leave" in lines(t), "the offer gone")
        self.wait_log(source_log, lambda t: "drag-cancelled" in t, "the source told of the cancellation")
        self.assertFalse([line for line in lines(self.log(target_log)) if line.startswith("vela-pattern: drop ")])
        self.assertNotIn("vela-pattern: drag-finished", lines(self.log(source_log)))

    def test_device_cancel_during_an_emulated_drag_drops_nothing(self):
        source_log, target_log = self.drag_over_a_target([])
        self.vela.touch("screen", "cancel")
        self.wait_log(target_log, lambda t: "drop-leave" in t or "vela-pattern: drop " in t, "the offer ended")
        self.wait_log(source_log, lambda t: "drag-cancelled" in t, "the source told of the cancellation")
        self.assertNotIn("vela-pattern: drop ", self.log(target_log))
        self.assertNotIn("vela-pattern: drag-finished", self.log(source_log))

    def interrupt_native_drag(self, interrupt):
        # A keyboard is present before the clients bind their seat objects.
        with self.vela.input_session() as send:
            source_log, target_log = self.drag_over_a_target(["--log-touch", "--log-keys"])
            interrupt()
            self.wait_log(target_log, lambda t: "vela-pattern: drop-leave" in lines(t), "the native offer gone")
            self.wait_log(source_log, lambda t: "drag-cancelled" in t, "the source told of the cancellation")
            self.assertNotIn("vela-pattern: drop ", self.log(target_log))
            self.assertNotIn("vela-pattern: drag-finished", self.log(source_log))
            send("key", "a")
            self.wait_log(source_log, lambda t: "key 30 1" in t, "keyboard returned to the source")
            return source_log, target_log

    def test_device_removed_during_a_native_drag_cancels_the_offer(self):
        self.interrupt_native_drag(lambda: self.vela.touch("screen", "remove"))

    def test_device_cancel_during_a_native_drag_cancels_the_offer(self):
        self.repeat_drag(*self.interrupt_native_drag(lambda: self.vela.touch("screen", "cancel")))

    def test_output_change_during_a_native_drag_cancels_the_offer(self):
        self.interrupt_native_drag(lambda: self.vela.randr("--output", "HEADLESS-1", "--scale", "1.25"))

    def test_lock_during_a_native_drag_cancels_the_offer(self):
        source_log, target_log = self.drag_over_a_target(["--log-touch"])
        self.vela.command("lock")
        self.vela.wait_for_log("vela-testlock: locked")
        self.vela.touch("screen", "up", 0)
        self.wait_log(target_log, lambda t: "drop-leave" in t, "the native offer gone")
        self.wait_log(source_log, lambda t: "touch-cancel" in t, "the source touch ended")
        self.assertIn("drag-cancelled", self.log(source_log))
        self.assertNotIn("vela-pattern: drop ", self.log(target_log))

    def test_popup_grab_consumes_the_touch_that_closes_it(self):
        window, log = self.pattern("--log-touch", width=700, height=500)
        x, y, _, _ = self.frame(window)
        _, popup = self.pattern("--popup", "50,50", "--popup-grab", "--log-touch", width=300, height=200)
        self.wait_log(popup, lambda t: "popup at" in t, "the popup")
        add_screen(self.vela, log, popup)
        self.tap("screen", x + 50, y + 100)
        self.wait_log(popup, lambda t: "popup dismissed" in t, "the outside tap closed the popup")
        self.tap("screen", x + 60, y + 100)
        self.wait_log(log, lambda t: " 60.0 100.0" in t, "the next tap reaches the other window")
        self.assertNotIn(" 50.0 100.0", self.log(log))

    def touch_in_popup(self):
        window, log = self.pattern("--popup", "50,50", "--popup-grab", "--log-touch")
        self.wait_log(log, lambda t: "popup at" in t, "the popup")
        add_screen(self.vela, log)
        x, y, _, _ = self.frame(window)
        self.vela.touch("screen", "down", 0, *self.at(x + 75, y + 75))
        self.wait_log(log, lambda t: "touch-down 0 25.0 25.0" in t, "a touch inside the popup")
        return log

    def test_device_cancel_with_a_native_popup_touch_cancels_the_client(self):
        log = self.touch_in_popup()
        self.vela.touch("screen", "cancel")
        self.wait_log(log, lambda t: "touch-cancel" in t, "the touch cancelled with a popup grab")
        self.assertNotIn("touch-up", self.log(log))

    def test_lock_with_a_native_popup_touch_cancels_the_client(self):
        log = self.touch_in_popup()
        self.vela.command("lock")
        self.vela.wait_for_log("vela-testlock: locked")
        self.vela.touch("screen", "up", 0)
        self.wait_log(log, lambda t: "touch-cancel" in t and "popup dismissed" in t, "the popup and touch gone")
        self.assertNotIn("touch-up", self.log(log))

    def test_touch_follows_a_subsurface_moving_within_its_parent(self):
        window, log = self.pattern("--move-child-on-touch")
        x, y, _, _ = self.frame(window)
        add_screen(self.vela, log)
        self.vela.touch("screen", "down", 0, *self.at(x + 50, y + 50))
        self.wait_log(log, lambda t: "child move requested" in t, "the child moved")
        self.vela.touch("screen", "move", 0, *self.at(x + 90, y + 70))
        self.vela.touch("screen", "up", 0)
        self.wait_log(log, lambda t: "touch-up" in t, "the child received the lift")
        self.assertIn("touch-down 0 10.0 10.0", self.log(log))
        self.assertIn("touch-motion 0 10.0 10.0", self.log(log))

    def test_app_requests_its_menu_with_a_native_touch(self):
        window, log = self.pattern("--menu-on-touch")
        x, y, _, _ = self.frame(window)
        add_screen(self.vela, log)
        self.vela.touch("screen", "down", 0, *self.at(x + 100, y + 75))
        self.wait_log(log, lambda t: "menu requested" in t, "the menu request")
        self.assertEqual(self.shell.wait_for("window-menu ").split()[1], window)
        self.vela.touch("screen", "up", 0)

    def test_app_cannot_use_an_ended_touch_for_its_menu(self):
        window, log = self.pattern("--menu-after-touch")
        x, y, _, _ = self.frame(window)
        add_screen(self.vela, log)
        self.tap("screen", x + 100, y + 75)
        self.wait_log(log, lambda t: "menu requested" in t, "the delayed request")
        self.shell.barrier()
        self.assertFalse(self.shell.received("window-menu "))

    def test_lifting_the_first_finger_does_not_transfer_its_menu_serial(self):
        window, log = self.pattern("--menu-after-touch")
        x, y, _, _ = self.frame(window)
        add_screen(self.vela, log)
        for finger in (0, 1):
            self.vela.touch("screen", "down", finger, *self.at(x + 100 + 50 * finger, y + 75))
        self.vela.touch("screen", "up", 0)
        self.wait_log(log, lambda t: "menu requested" in t, "the first finger's delayed request")
        self.shell.barrier()
        self.assertFalse(self.shell.received("window-menu "))
        self.vela.touch("screen", "up", 1)

    # ----------------------------------------------- Vela's title bar --

    def test_title_bar_drag_double_tap_and_hold(self):
        window = self.vela.open_window(300, 200, decorated=True)
        self.vela.touch("add", "screen")
        x, y, w, h = self.frame(window)
        # A drag past the tolerance moves the window.
        self.vela.touch("screen", "down", 0, *self.at(x + 100, y + 16))
        for step in range(1, 5):
            self.vela.touch("screen", "move", 0, *self.at(x + 100 + 25 * step, y + 16 + 10 * step))
        self.vela.touch("screen", "up", 0)
        state = self.vela.wait_for(lambda s: s.window(window)["x"] == x + 100, what="moved by the finger")
        self.assertEqual(state.window(window)["y"], y + 40)
        self.vela.wait_still(window)
        x, y, w, h = self.frame(window)
        # A double tap maximizes.
        self.tap("screen", x + 100, y + 16)
        time.sleep(0.1)  # real time between taps, independent of polling deadlines
        self.tap("screen", x + 108, y + 18)
        self.vela.wait_for(lambda s: s.window(window)["maximized"], what="maximized by a double tap")
        self.vela.wait_still(window)
        self.sleep(0.5)  # past the double tap time: a new pair
        self.tap("screen", 300, 16)
        time.sleep(0.1)
        self.tap("screen", 300, 16)
        self.vela.wait_for(lambda s: not s.window(window)["maximized"], what="restored")
        self.vela.wait_still(window)
        x, y, w, h = self.frame(window)
        # Press and hold on the title: the window menu.
        self.vela.touch("screen", "down", 0, *self.at(x + 120, y + 16))
        self.sleep(0.8)
        self.vela.touch("screen", "up", 0)
        line = self.shell.wait_for("window-menu ")
        self.assertEqual(line.split()[1], window)
        # Press and hold on Maximize: the snap layouts.
        self.vela.touch("screen", "down", 0, *self.at(x + w - BUTTON - BUTTON // 2, y + 16))
        self.sleep(0.8)
        self.shell.barrier()
        self.assertFalse(self.shell.received("snap-layouts "))
        self.vela.touch("screen", "up", 0)
        line = self.shell.wait_for("snap-layouts ")
        self.assertEqual(line.split()[1], window)
        self.shell.barrier()
        self.assertEqual(len(self.shell.received("snap-layouts ")), 1)

    def test_native_tap_breaks_a_title_double_tap(self):
        window, log = self.pattern("--decorated", "--log-touch")
        add_screen(self.vela, log)
        x, y, _, _ = self.vela.wait_still(window)
        self.tap("screen", x + 100, y + 16)
        self.tap("screen", x + 100, y + 100)
        self.wait_log(log, lambda t: "touch-up" in t, "a tap in the window")
        self.tap("screen", x + 100, y + 16)
        self.assertFalse(self.vela.state().window(window)["maximized"])
        self.tap("screen", x + 100, y + 16)
        self.vela.wait_for(lambda s: s.window(window)["maximized"], what="the consecutive pair maximized the window")

    def test_mouse_and_touch_do_not_make_a_double_click(self):
        window = self.vela.open_window(400, 300, decorated=True)
        self.vela.touch("add", "screen")
        x, y, _, _ = self.frame(window)
        self.vela.input("move", x + 100, y + 16, "click")
        self.tap("screen", x + 100, y + 16)
        self.vela.wait_still(window)
        self.assertFalse(self.vela.state().window(window)["maximized"])

    def test_title_drag_keeps_its_tolerance_across_a_reload(self):
        self.write_config("touch-hold=no", "touch-tolerance=20")
        window = self.vela.open_window(400, 300, decorated=True)
        self.vela.touch("add", "screen")
        before = self.frame(window)
        x, y, _, _ = before
        self.vela.touch("screen", "down", 0, *self.at(x + 100, y + 16))
        self.sleep(0.1)
        self.write_config("touch-tolerance=4")
        self.vela.command("reload-config")
        self.vela.touch("screen", "move", 0, *self.at(x + 110, y + 16))
        self.vela.touch("screen", "move", 0, *self.at(x + 115, y + 16))
        self.vela.touch("screen", "up", 0)
        self.assertEqual(self.vela.wait_still(window), before)

    def test_restored_title_drag_stays_under_the_finger(self):
        window = self.vela.open_window(400, 300, decorated=True)
        self.vela.touch("add", "screen")
        self.vela.command(f"window {window} maximize")
        self.vela.wait_for(lambda s: s.window(window)["maximized"], what="the maximized window")
        self.vela.wait_still(window)
        x, y, w, _ = self.frame(window)
        start = x + w // 2
        end = start + 300
        self.vela.touch("screen", "down", 0, *self.at(start, y + 16))
        self.vela.touch("screen", "move", 0, *self.at(end, y + 120))
        self.vela.touch("screen", "up", 0)
        self.vela.wait_for(lambda s: not s.window(window)["maximized"], what="the restored window")
        left, top, width, _ = self.vela.wait_still(window)
        self.assertAlmostEqual(left + width / 2, end, delta=1)
        self.assertAlmostEqual(top + 16, y + 120, delta=1)

    def test_abandoned_title_drag_allows_a_mouse_right_click(self):
        window, log = self.pattern("--decorated", "--log-pointer")
        self.vela.touch("add", "screen")
        x, y, _, _ = self.frame(window)
        self.vela.touch("screen", "down", 0, *self.at(x + 100, y + 16))
        self.vela.touch("screen", "move", 0, *self.at(x + 150, y + 50))
        self.vela.wait_for(lambda s: s.window(window)["x"] == x + 50, what="a title drag")
        self.vela.touch("screen", "remove")
        self.vela.input("move", x + 170, y + 140, "click", "right")
        self.wait_log(log, lambda t: "pointer-button 273 0 window" in t, "a right click after the drag")

    def test_wider_resize_band_for_touch(self):
        window = self.vela.open_window(300, 200, decorated=True)
        self.vela.touch("add", "screen")
        x, y, w, h = self.frame(window)
        # 12 pixels outside the right edge: past the mouse's band, inside the
        # finger's.
        # Pixel centers: the border is cut to whole pixels.
        self.vela.touch("screen", "down", 0, *self.at(x + w + 12.5, y + h // 2))
        for step in range(1, 5):
            self.vela.touch("screen", "move", 0, *self.at(x + w + 12.5 + 25 * step, y + h // 2))
        self.vela.touch("screen", "up", 0)
        self.vela.wait_for(lambda s: s.window(window)["w"] == w + 100, what="100 wider")

    def app_grab(self, option):
        """A finger on an app that draws its own title bar and asks to move
        or resize its window with the touch's serial: the app gets
        wl_touch.cancel, then the finger drives the grab (§5.3). The frame
        before, the frame after and the app's log."""
        self.vela.touch("add", "screen")
        window, log = self.pattern(option, "--log-pointer")
        wait_touch_ready(self.vela, log)
        before = self.frame(window)
        x, y, w, h = before
        self.vela.touch("screen", "down", 0, *self.at(x + 100, y + 50))
        self.wait_log(log, lambda t: "vela-pattern: touch-cancel" in lines(t), "the app's touch cancelled")
        self.assertIn("vela-pattern: grab-requested", lines(self.log(log)))
        # A second finger on the window meanwhile reaches nobody.
        self.vela.touch("screen", "down", 1, *self.at(x + 250, y + 150))
        for step in range(1, 5):
            self.vela.touch("screen", "move", 0, *self.at(x + 100 + 15 * step, y + 50 + 10 * step))
        self.vela.touch("screen", "up", 1)
        self.vela.touch("screen", "up", 0)
        return window, before, log

    def assert_app_saw_no_more_of_the_finger(self, log):
        text = lines(self.log(log))
        after_cancel = text[text.index("vela-pattern: touch-cancel") + 1 :]
        self.assertFalse([line for line in after_cancel if line.startswith("vela-pattern: touch-")])
        # Neither a press nor the release reached it as the pointer.
        self.assertFalse([line for line in text if line.startswith("vela-pattern: pointer-button")])

    def test_app_moves_its_window_by_touch(self):
        window, (x, y, w, h), log = self.app_grab("--move-on-touch")
        state = self.vela.wait_for(lambda s: s.window(window)["x"] == x + 60, what="moved by the finger")
        self.assertEqual(state.window(window)["y"], y + 40)
        self.assertEqual((state.window(window)["w"], state.window(window)["h"]), (w, h))
        self.vela.wait_still(window)
        self.assert_app_saw_no_more_of_the_finger(log)
        # The grab ended with the lift: the next touch reaches the app again,
        # and its own request starts a new grab.
        x, y, w, h = self.frame(window)
        self.vela.touch("screen", "down", 1, *self.at(x + 30, y + 30))
        self.wait_log(log, lambda t: lines(t).count("vela-pattern: touch-cancel") == 2, "the second grab")
        # (The seat's own touch id: a new one.)
        self.assertTrue([line for line in lines(self.log(log)) if line.endswith(" 30.0 30.0")])
        self.vela.touch("screen", "move", 1, *self.at(x + 10, y + 20))
        self.vela.touch("screen", "up", 1)
        self.vela.wait_for(lambda s: s.window(window)["x"] == x - 20, what="moved again")

    def test_unplug_during_a_touch_move_keeps_the_window_reachable(self):
        window, log = self.pattern("--move-on-touch")
        add_screen(self.vela, log)
        x, y, _, _ = self.frame(window)
        self.vela.touch("screen", "down", 0, *self.at(x + 100, y + 100))
        self.wait_log(log, lambda t: "vela-pattern: touch-cancel" in lines(t), "the app's move grab")
        self.vela.touch("screen", "move", 0, *self.at(x + 100, 2))
        self.vela.wait_for(lambda s: s.window(window)["y"] < 0, what="the title above the output")
        self.vela.touch("screen", "remove")
        state = self.vela.wait_for(lambda s: not s["touch"], what="the touchscreen unplugged")
        self.assertGreaterEqual(state.window(window)["y"], 0)

    def test_app_resizes_its_window_by_touch(self):
        window, (x, y, w, h), log = self.app_grab("--resize-on-touch")
        state = self.vela.wait_for(lambda s: s.window(window)["w"] == w + 60, what="60 wider")
        self.assertEqual(state.window(window)["h"], h + 40)
        self.assertEqual((state.window(window)["x"], state.window(window)["y"]), (x, y))
        self.assert_app_saw_no_more_of_the_finger(log)

    def test_refused_touch_move_cannot_use_an_unrelated_mouse_press(self):
        window, log = self.pattern("--log-pointer", "--move-on-touch")
        add_screen(self.vela, log)
        before = self.frame(window)
        x, y, _, _ = before
        with self.vela.input_session() as send:
            send("move", x + 100, y + 100, "down")
            self.vela.touch("screen", "down", 0, *self.at(x + 200, y + 100))
            self.wait_log(log, lambda t: "grab-requested" in t, "the native request")
            self.vela.touch("screen", "up", 0)
            self.wait_log(log, lambda t: "touch-up" in t, "the app retained the touch")
            send("rel", 50, 40, "up")
        self.wait_log(log, pattern_clicked(), "the original pointer release")
        self.assertEqual(self.frame(window), before)

    def test_app_move_by_touch_after_a_right_button_resize(self):
        window, log = self.pattern("--drag-window", "--move-on-touch")
        add_screen(self.vela, log)
        x, y, w, h = self.frame(window)
        with self.vela.input_session() as send:
            send("move", x + 100, y + 100, "down", "right")
            self.wait_log(log, lambda t: "drag requested" in t, "the right-button resize")
            send("rel", 30, 0, "up", "right")
            self.vela.wait_for(lambda s: s.window(window)["w"] == w + 30, what="a wider window")
            self.vela.touch("screen", "down", 0, *self.at(x + 100, y + 50))
            self.wait_log(log, lambda t: "touch-cancel" in t, "the touch move")
            self.vela.touch("screen", "move", 0, *self.at(x + 160, y + 90))
            self.vela.touch("screen", "up", 0)
            send("rel", 40, 10, "click", "middle")
        self.wait_log(log, lambda t: "pointer-button 274 0 window" in t, "a mouse click after the move")
        self.assertEqual(self.vela.wait_still(window), (x + 60, y + 40, w + 30, h))

    def delayed_touch_request(self, action, drag=False):
        if drag:
            _, target_log = self.pattern("--log-touch", "--drop-target", width=800, height=600)
            window, log = self.pattern("--log-touch", "--drag-source")
        else:
            window, log = self.pattern("--move-on-touch")
        client = self.vela.clients[-1]
        add_screen(self.vela, log, *([target_log] if drag else []))
        before = self.frame(window)
        x, y, _, _ = before
        # As for mouse requests in test_interaction, delay the client until
        # its window has left the current desktop.
        client.send_signal(signal.SIGSTOP)
        try:
            self.vela.touch("screen", "down", 0, *self.at(x + 100, y + 50))
            self.vela.command(f"window {window} {action}")
            self.vela.wait_for(lambda s: s.window(window)["minimized"] or s.window(window)["workspace"] == 1,
                               what="the requesting app hidden")
        finally:
            client.send_signal(signal.SIGCONT)
        if drag:
            self.wait_log(log, lambda t: "drag-start" in t, "the delayed drag request")
        else:
            self.wait_log(log, lambda t: "grab-requested" in t, "the delayed move")
        self.vela.touch("screen", "move", 0, *self.at(x + 160, y + 90))
        self.vela.touch("screen", "up", 0)
        self.wait_log(log, lambda t: "touch-up" in t, "the app retained the touch")
        if drag:
            self.assertIn("drag-cancelled", self.log(log))
            self.assertNotIn("drop-enter", self.log(target_log))
        self.assertEqual(self.vela.wait_still(window), before)

    def test_touch_move_while_minimized(self):
        self.delayed_touch_request("minimize")

    def test_touch_move_on_another_desktop(self):
        self.delayed_touch_request("move-to-new")

    def test_touch_drag_while_minimized(self):
        self.delayed_touch_request("minimize", drag=True)

    def test_touch_drag_on_another_desktop(self):
        self.delayed_touch_request("move-to-new", drag=True)

    def test_named_test_output_must_be_unique(self):
        self.vela.command("test-output add 1280x720 eDP-1")
        self.vela.wait_for(lambda s: len(s["outputs"]) == 2, what="a named panel")
        self.vela.command("test-output add 640x480 eDP-1")
        self.vela.command("test-output add 800x600")
        state = self.vela.wait_for(lambda s: any(o["w"] == 800 for o in s["outputs"]), what="an unnamed output")
        self.assertEqual([o["name"] for o in state["outputs"]].count("eDP-1"), 1)

    def test_builtin_device_goes_to_the_builtin_panel(self):
        self.vela.command("test-output add 1280x720 eDP-1")
        state = self.vela.wait_for(lambda s: any(o["name"] == "eDP-1" for o in s["outputs"]), what="the built-in panel")
        panel = next(o for o in state["outputs"] if o["name"] == "eDP-1")
        self.vela.input("move", panel["x"] + 300, panel["y"] + 200)
        window, log = self.pattern("--log-touch")
        self.vela.wait_for(lambda s: s.window(window)["output"] == "eDP-1", what="a window on the panel")
        self.vela.touch("add", "panel", "internal")
        self.vela.wait_for_log("panel mapped to eDP-1")
        wait_touch_ready(self.vela, log)
        x, y, _, _ = self.frame(window)
        self.vela.touch("panel", "down", 0, *self.at(x + 100, y + 60, panel))
        self.vela.touch("panel", "up", 0)
        self.wait_log(log, lambda t: "touch-down 0 100.0 60.0" in t, "a native tap on the panel")


class TouchLock(unittest.TestCase):
    """Locking ends touches in progress; the lock takes taps at once
    (invariant 4, §5.9)."""

    def pattern(self, vela, *options):
        log = vela.next_client_log()
        window = vela.open_window(command=[tool("vela-pattern"), *options, "400", "300"])
        vela.wait_for(lambda s: s["focused"] == window, what="the window focused")
        w = vela.state().window(window)
        return window, log, w["x"], w["y"]

    def at(self, vela, lx, ly):
        out = vela.state().output
        return (lx - out["x"]) / out["w"], (ly - out["y"]) / out["h"]

    def lock(self, vela):
        vela.command("lock")
        vela.wait_for_log("vela-testlock: locked")
        vela.wait_for(lambda _: vela.pixels().at(10, 10) == (16, 32, 64), what="mapped lock surface",
                      read_state=False)

    def read(self, path):
        with open(path, encoding="utf-8", errors="replace") as f:
            return f.read().splitlines()

    def test_tap_on_the_lock_presses_at_once(self):
        with Session(lock_hold_ms=8000, env={"VELA_TESTLOCK_LOG_POINTER": "1"}) as vela:
            vela.touch("add", "screen")
            self.lock(vela)
            vela.touch("screen", "down", 0, 0.5, 0.5)
            # No press and hold on the lock: the press with the finger down.
            vela.wait_for_log("vela-testlock: pointer-button 272 1", timeout=3)
            vela.touch("screen", "up", 0)
            vela.wait_for_log("vela-testlock: pointer-button 272 0", timeout=3)

    def test_unlock_ends_a_press_on_the_locker(self):
        for pen in (False, True):
            with self.subTest(pen=pen), Session(lock_hold_ms=1500, env={"VELA_TESTLOCK_LOG_POINTER": "1"}) as vela:
                vela.fake_shell()
                _, log, x, y = self.pattern(vela, "--log-pointer")
                if pen:
                    vela.pen("add", "pen")
                else:
                    vela.touch("add", "screen")
                self.lock(vela)
                if pen:
                    vela.pen("pen", "in", 0.5, 0.5)
                    vela.pen("pen", "down")
                else:
                    vela.touch("screen", "down", 0, 0.5, 0.5)
                vela.wait_for_log("vela-testlock: pointer-button 272 1", timeout=3)
                vela.wait_for(lambda s: not s["locked"], timeout=10, what="unlocked")
                vela.input("move", x + 60, y + 60, "click", "middle")
                if pen:
                    vela.pen("pen", "move", *self.at(vela, x + 180, y + 120))
                    vela.pen("pen", "up")
                else:
                    vela.touch("screen", "up", 0)
                vela.input("click", "right")
                vela.wait_for_client_log(log, lambda t: "pointer-button 273 0 window" in t, "the right click")
                self.assertIn("vela-pattern: pointer-button-at 273 0 60.0 60.0", self.read(log))
                self.assertIn("vela-pattern: pointer-button 274 0 window", self.read(log))
                self.assertNotIn("vela-pattern: pointer-button 272 0 window", self.read(log))

    def test_only_mapped_enabled_devices_wake_the_screen(self):
        with Session(env={"VELA_SCREEN_OFF": "1", "VELA_LOCK_ON_IDLE": "no"}) as vela:
            vela.touch("add", "screen")
            vela.pen("add", "pen")
            os.makedirs(os.path.dirname(vela.config_path()), exist_ok=True)
            with open(vela.config_path(), "w", encoding="utf-8") as config:
                config.write("touchscreen=no\n")
            vela.command("reload-config")
            vela.command("test-power off")
            vela.wait_for(lambda s: not s.output["powered"], what="the screen off")
            vela.touch("screen", "down", 0, 0.5, 0.5)
            vela.touch("screen", "up", 0)
            vela.pen("pen", "in", 0.5, 0.5)
            vela.pen("pen", "down")
            vela.pen("pen", "up")
            vela.pen("pen", "out")
            self.assertFalse(vela.state().output["powered"])
            with open(vela.config_path(), "w", encoding="utf-8") as config:
                config.write("touchscreen=yes\n")
            vela.command("reload-config")
            vela.touch("screen", "down", 0, 0.5, 0.5)
            vela.wait_for(lambda s: s.output["powered"], what="awake on touch")
            vela.touch("screen", "up", 0)
            vela.command("test-output add 1280x720")
            vela.wait_for(lambda s: len(s["outputs"]) == 2, what="both outputs enabled")
            vela.command("test-power off")
            vela.wait_for(lambda s: all(not o["powered"] for o in s["outputs"]), what="both screens off")
            vela.touch("screen", "down", 0, 0.5, 0.5)
            vela.touch("screen", "up", 0)
            vela.pen("pen", "in", 0.5, 0.5)
            self.assertTrue(all(not o["powered"] for o in vela.state()["outputs"]))

    def test_locking_ends_touches_without_a_click(self):
        with Session(lock_hold_ms=1500, env={"VELA_TESTLOCK_LOG_POINTER": "1"}) as vela:
            vela.fake_shell()
            emulated, log, x, y = self.pattern(vela, "--log-pointer")
            vela.touch("add", "screen")
            vela.touch("screen", "down", 0, *self.at(vela, x + 100, y + 100))
            vela.touch("screen", "move", 0, *self.at(vela, x + 150, y + 100))
            vela.wait_for_client_log(log, lambda t: "vela-pattern: pointer-button 272 1 window" in t.splitlines(),
                                     "the press")
            self.lock(vela)
            # The sequence ended at the lock: with the finger still down the
            # mouse works on the lock at once, and the finger no longer
            # drives the pointer.
            vela.input("move", 500, 500, "click")
            vela.wait_for_log("vela-testlock: pointer-button 272 0", timeout=3)
            vela.touch("screen", "move", 0, *self.at(vela, x + 200, y + 100))
            vela.touch("screen", "up", 0)
            vela.wait_for(lambda s: not s["locked"], timeout=10, what="unlocked")
            self.assertNotIn("vela-pattern: pointer-button 272 0 window", self.read(log))
            self.assertEqual(vela.log_text().count("vela-testlock: pointer-button 272 0"), 1)
            # After unlocking no stray button: a tap is one clean click.
            vela.touch("screen", "down", 0, *self.at(vela, x + 60, y + 60))
            vela.touch("screen", "up", 0)
            vela.wait_for_client_log(log, lambda t: "vela-pattern: pointer-button-at 272 0 60.0 60.0" in t.splitlines(),
                                     "a tap after unlocking")
            self.assertEqual(self.read(log).count("vela-pattern: pointer-button 272 1 window"), 2)

    def test_locking_cancels_native_touches(self):
        with Session(lock_hold_ms=1500) as vela:
            vela.fake_shell()
            native, log, x, y = self.pattern(vela, "--log-touch")
            add_screen(vela, log)
            vela.touch("screen", "down", 0, *self.at(vela, x + 100, y + 100))
            vela.wait_for_client_log(log, lambda t: "vela-pattern: touch-down 0 100.0 100.0" in t.splitlines(),
                                     "the touch")
            self.lock(vela)
            vela.wait_for_client_log(log, lambda t: "vela-pattern: touch-cancel" in t.splitlines(), "the cancel")
            vela.touch("screen", "move", 0, *self.at(vela, x + 150, y + 100))
            vela.touch("screen", "up", 0)
            vela.wait_for(lambda s: not s["locked"], timeout=10, what="unlocked")
            text = self.read(log)
            self.assertNotIn("vela-pattern: touch-up 0", text)
            self.assertFalse([line for line in text if line.startswith("vela-pattern: touch-motion")])


class TouchX11(unittest.TestCase):
    """X11 windows always get the emulated pointer (decision 2)."""

    def setUp(self):
        if not os.path.exists(tool("vela-x11")):
            self.skipTest("vela-x11 not built (needs xcb)")
        self.vela = Session()
        self.vela.start()
        if "Xwayland not available" in self.vela.log_text():
            self.vela.stop()
            self.skipTest("Xwayland not available")
        display = self.vela.wait_for_log("Xwayland on DISPLAY=", lambda line: line.split("DISPLAY=")[1].split()[0])
        self.env = dict(self.vela.client_env, DISPLAY=display)

    def tearDown(self):
        self.vela.stop()

    def x11_click(self, scale):
        self.vela.randr("--output", "HEADLESS-1", "--scale", str(scale))
        self.vela.wait_for(lambda s: s.output["scale"] == scale, what="the requested scale")
        clicks = os.path.join(self.vela.directory, "clicks")
        xid = os.path.join(self.vela.directory, "id")
        before = {w["id"] for w in self.vela.state().windows}
        self.vela.clients.append(subprocess.Popen(
            [tool("vela-x11"), "--clicks", clicks, "--id-file", xid, "400", "300"], env=self.env))
        state = self.vela.wait_for(lambda s: {w["id"] for w in s.windows} - before, timeout=15, what="the X11 window")
        window = next(iter({w["id"] for w in state.windows} - before))
        self.vela.wait_still(window)
        w = self.vela.state().window(window)
        out = self.vela.state().output
        self.vela.touch("add", "screen")
        cx, cy = w["x"] + 100, w["y"] + TITLE + 60
        self.vela.touch("screen", "down", 0, cx / out["w"], cy / out["h"])
        self.vela.touch("screen", "up", 0)

        def two_lines(_):
            try:
                with open(clicks, encoding="utf-8") as f:
                    return len(f.read().splitlines()) >= 2
            except FileNotFoundError:
                return False
        self.vela.wait_for(two_lines, read_state=False, what="a press and a release in the X11 window")
        with open(xid, encoding="ascii") as f:
            geometry = subprocess.check_output([tool("vela-x11"), "--geometry", f.read().strip()],
                                               env=self.env, text=True)
        x, y, _, _ = map(int, geometry.split())
        dx, dy = round(100 * scale), round(60 * scale)
        with open(clicks, encoding="ascii") as f:
            self.assertEqual([tuple(map(int, line.split())) for line in f], [(dx, dy, x + dx, y + dy)] * 2)

    def test_x11_window_gets_a_click(self):
        self.x11_click(1)

    def test_x11_window_gets_a_click_in_output_pixels(self):
        self.x11_click(1.25)


if __name__ == "__main__":
    unittest.main()
