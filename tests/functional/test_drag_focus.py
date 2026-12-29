# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""The window that takes a drop gets the keyboard, as if clicked: Enter after
dropping a file into a chat sends it there and does not open it again in the
file manager. A drag that ends without a drop leaves the keyboard alone.
Wayland drops by touch are in test_touch.py."""

import os
import subprocess
import time
import unittest

from harness import TIME_SCALE, Session, tool

ENTER = 28


class DragFocus(unittest.TestCase):
    def setUp(self):
        self.vela = Session()
        self.addCleanup(self.vela.stop)
        self.vela.start()

    def pattern(self, *options, side):
        log = self.vela.next_client_log()
        window = self.vela.open_window(command=[tool("vela-pattern"), "--log-keys", *options, "300", "200"])
        self.snap(window, side)
        return window, log

    def snap(self, window, side):
        self.vela.command(f"window {window} snap-{side}")
        self.vela.wait_for(lambda s: s.window(window)["snap"], what=f"snapped {side}")
        self.vela.wait_still(window)

    def source(self):
        source, log = self.pattern("--drag-source", side="left")
        self.vela.command(f"window {source} activate")
        self.vela.wait_for(lambda s: s["focused"] == source, what="the source focused")
        return source, log

    def wait_log(self, path, text, what):
        self.vela.wait_for_client_log(path, lambda t: text in t, what)

    def read(self, path):
        with open(path, encoding="utf-8", errors="replace") as f:
            return f.read()

    def drag(self, send, source, source_log, target):
        """Press in the source and carry the drag over the target, still held."""
        s = self.vela.state()
        a, b = s.window(source), s.window(target)
        x, y = b["x"] + b["w"] // 2, b["y"] + b["h"] // 2
        send("move", a["x"] + a["w"] // 2, a["y"] + a["h"] // 2, "down", "left")
        self.wait_log(source_log, "drag-start", "the drag started")
        send("move", x - 40, y - 40, "sleep", 50, "move", x, y)

    def check_enter(self, target_log, line, source_log):
        self.vela.keys("Return")
        self.wait_log(target_log, line, "Enter in the window that took the drop")
        self.assertNotIn(f"key {ENTER} ", self.read(source_log))

    def test_a_drop_gives_its_window_the_keyboard(self):
        target, target_log = self.pattern("--drop-target", side="right")
        source, source_log = self.source()
        with self.vela.input_session() as send:
            self.drag(send, source, source_log, target)
            self.wait_log(source_log, "drag-action 1", "the target accepts")
            self.assertEqual(self.vela.state()["focused"], source)  # only the drop decides
            send("up", "left")
            self.wait_log(source_log, "drag-finished", "the drop done")
        state = self.vela.wait_for(lambda s: s["focused"] == target, what="the target focused")
        self.assertEqual(state.windows[0]["id"], target)
        self.check_enter(target_log, f"key {ENTER} 1", source_log)

    def test_a_refused_drop_leaves_the_keyboard(self):
        target, target_log = self.pattern(side="right")
        source, source_log = self.source()
        with self.vela.input_session() as send:
            self.drag(send, source, source_log, target)
            send("up", "left")
            self.wait_log(source_log, "drag-cancelled", "the drop refused")
        self.vela.keys("Return")
        self.wait_log(source_log, f"key {ENTER} 1", "Enter still in the source")
        self.assertEqual(self.vela.state()["focused"], source)
        self.assertNotIn(f"key {ENTER} ", self.read(target_log))

    def test_a_panel_opened_during_the_drag_keeps_the_keyboard(self):
        # The drag holds the keyboard until it ends: then it is the panel's,
        # even when the drop is on the window that had it before.
        source, source_log = self.pattern("--drag-source", "--drop-target", side="left")
        with self.vela.input_session() as send:
            self.drag(send, source, source_log, source)
            self.wait_log(source_log, "drag-action 1", "its own window accepts")
            self.vela.clients.append(subprocess.Popen(
                [tool("vela-panel"), "menu", "--exclusive"], env=self.vela.client_env))
            self.vela.wait_for(lambda s: any(la["mapped"] for la in s["layers"]), what="the panel opened")
            send("up", "left")
            self.wait_log(source_log, "drag-finished", "the drop done")
        self.vela.wait_for(lambda s: s["focusedLayer"] == "vela-panel", what="the keyboard with the panel")
        self.vela.keys("Return")
        self.assertNotIn(f"key {ENTER} ", self.read(source_log))

    def test_a_drop_wins_over_a_window_raised_during_the_drag(self):
        # As the taskbar does when a drag rests on a button.
        target, target_log = self.pattern("--drop-target", side="right")
        other, other_log = self.pattern(side="left")
        source, source_log = self.source()
        with self.vela.input_session() as send:
            self.drag(send, source, source_log, target)
            self.wait_log(source_log, "drag-action 1", "the target accepts")
            self.vela.command(f"window {other} activate")
            self.vela.wait_for(lambda s: s.windows[0]["id"] == other, what="another window raised")
            send("up", "left")
            self.wait_log(source_log, "drag-finished", "the drop done")
        self.vela.wait_for(lambda s: s["focused"] == target, what="the target focused")
        self.check_enter(target_log, f"key {ENTER} 1", source_log)
        self.assertNotIn(f"key {ENTER} ", self.read(other_log))

    def x11(self, *options, side):
        if not os.path.exists(tool("vela-x11")):
            self.skipTest("vela-x11 not built (needs xcb)")
        if "Xwayland not available" in self.vela.log_text():
            self.skipTest("Xwayland not available")
        display = self.vela.wait_for_log("Xwayland on DISPLAY=", lambda line: line.split("DISPLAY=")[1].split()[0])
        path = os.path.join(self.vela.directory, f"x11-{len(self.vela.clients)}.log")
        before = {w["id"] for w in self.vela.state().windows}
        with open(path, "w") as log:
            self.vela.clients.append(subprocess.Popen(
                [tool("vela-x11"), "--log-keys", *options, "300", "200"],
                env=dict(self.vela.client_env, DISPLAY=display), stderr=log))
        state = self.vela.wait_for(lambda s: {w["id"] for w in s.windows} - before, timeout=15, what="the X11 window")
        window = next(iter({w["id"] for w in state.windows} - before))
        self.snap(window, side)
        return window, path

    def test_a_drop_on_an_x11_window(self):
        target, target_log = self.x11("--drop-target", side="right")
        source, source_log = self.source()
        with self.vela.input_session() as send:
            self.drag(send, source, source_log, target)
            self.wait_log(source_log, "drag-action 1", "the X11 window accepts")
            send("up", "left")
            self.wait_log(target_log, "vela-x11: drop", "the drop in the X11 window")
        self.vela.wait_for(lambda s: s["focused"] == target, what="the X11 window focused")
        # X11 keycodes are the kernel's plus 8.
        self.check_enter(target_log, f"vela-x11: key {ENTER + 8}", source_log)

    def x11_press(self, send, source, source_log=None):
        """A left press in an X11 window, and motion. With a log, until the
        window has claimed the drag."""
        self.vela.command(f"window {source} activate")
        self.vela.wait_for(lambda s: s["focused"] == source, what="the source focused")
        x, y = self.center(source)
        send("move", x, y, "down", "left", "sleep", 50, "move", x + 20, y)
        if source_log:
            self.wait_log(source_log, "drag-start", "the drag started")
        # The claim reaches the compositor on another connection.
        time.sleep(0.2 * TIME_SCALE)

    def x11_release(self, send, x, y):
        send("move", x - 40, y, "sleep", 50, "move", x, y, "sleep", 150)
        send("up", "left", "sleep", 100)

    def center(self, window):
        w = self.vela.state().window(window)
        return w["x"] + w["w"] // 2, w["y"] + w["h"] // 2

    def test_a_drag_between_x11_windows(self):
        # It stays inside Xwayland: the target is the window under the
        # pointer, below the source's drag icon.
        target, target_log = self.x11(side="right")
        source, source_log = self.x11("--drag-source", side="left")
        with self.vela.input_session() as send:
            self.x11_press(send, source, source_log)
            self.assertEqual(self.vela.state()["focused"], source)
            self.x11_release(send, *self.center(target))
            self.wait_log(source_log, "drag-end", "the drag done")
        state = self.vela.wait_for(lambda s: s["focused"] == target, what="the target focused")
        self.assertEqual(state.windows[0]["id"], target)
        self.vela.keys("Return")
        self.wait_log(target_log, f"vela-x11: key {ENTER + 8}", "Enter in the target")
        self.assertNotIn(f"vela-x11: key {ENTER + 8}", self.read(source_log))

    def test_a_drag_onto_an_x11_menu(self):
        # The menu hangs over the source: its own window gets the keyboard.
        target, _ = self.x11("--menu", "700,800", "--menu-owner", side="right")
        source, source_log = self.x11("--drag-source", side="left")
        with self.vela.input_session() as send:
            self.x11_press(send, source, source_log)
            self.x11_release(send, 760, 840)
        self.vela.wait_for(lambda s: s["focused"] == target, what="the menu's window focused")

    def test_a_drag_between_x11_windows_by_touch(self):
        target, _ = self.x11(side="right")
        source, source_log = self.x11("--drag-source", side="left")
        out = self.vela.state().output
        self.vela.touch("add", "screen")
        x, y = self.center(source)
        self.vela.touch("screen", "down", 0, x / out["w"], y / out["h"])
        for step in range(1, 5):
            self.vela.touch("screen", "move", 0, (x + 20 * step) / out["w"], y / out["h"])
            time.sleep(0.03)
        self.wait_log(source_log, "drag-start", "the drag started")
        time.sleep(0.2 * TIME_SCALE)
        x, y = self.center(target)
        self.vela.touch("screen", "move", 0, x / out["w"], y / out["h"])
        time.sleep(0.1)
        self.vela.touch("screen", "up", 0)
        self.vela.wait_for(lambda s: s["focused"] == target, what="the target focused")

    def test_an_x11_selection_dragged_out_is_no_drop(self):
        # Selecting text past the window's edge drags nothing, also after a
        # real drag from another window.
        target, _ = self.x11(side="right")
        source, _ = self.x11(side="left")
        dragged, dragged_log = self.x11("--drag-source", side="left")
        with self.vela.input_session() as send:
            self.x11_press(send, dragged, dragged_log)
            self.x11_release(send, *self.center(target))
            self.vela.wait_for(lambda s: s["focused"] == target, what="the target focused")
            self.x11_press(send, source)
            self.x11_release(send, *self.center(target))
        self.assertEqual(self.vela.state()["focused"], source)

    def test_an_x11_drag_over_a_wayland_window(self):
        # Xwayland offers nothing to Wayland apps: no drop can land there.
        target, _ = self.pattern("--drop-target", side="right")
        source, source_log = self.x11("--drag-source", side="left")
        with self.vela.input_session() as send:
            self.x11_press(send, source, source_log)
            self.x11_release(send, *self.center(target))
            self.wait_log(source_log, "drag-end", "the drag done")
        self.assertEqual(self.vela.state()["focused"], source)


if __name__ == "__main__":
    unittest.main()
