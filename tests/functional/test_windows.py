# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Windows as a person uses them: open, snap, maximize, minimize, Alt+Tab,
virtual desktops, close. Every test starts from a new session; states are
read from the compositor ("state" request)."""

import os
import re
import signal
import subprocess
import time
import unittest

from harness import Session, tool

LEFT_HALF = [0, 0, 6, 12]
RIGHT_HALF = [6, 0, 12, 12]
TOP_LEFT = [0, 0, 6, 6]


def physical(window, scale):
    """The window's geometry in output pixels."""
    return tuple(round(window[key] * scale) for key in ("x", "y", "w", "h"))


class SnapRestore(unittest.TestCase):
    def test_keep_size_after_pending_move(self):
        with Session() as vela:
            window = vela.open_focused(command=[tool("vela-pattern"), "--keep-size", "200", "160"])
            x, y, w, h = vela.wait_still(window)
            client = vela.clients[-1]
            client.send_signal(signal.SIGSTOP)
            try:
                # The requested 600-wide frame still has a visible title when
                # Move ends. The client's actual 200-wide frame will not.
                vela.input("move", x + 170, y + 120, "keydown", "super", "down", "right",
                           "rel", 400, 0, "up", "right", "keyup", "super")
                vela.keyboard_interaction("move")
                vela.input("move", 50, y + 16, "key", "Return")
                self.assertEqual(vela.wait_still(window), (-250, y, w, h))
            finally:
                client.send_signal(signal.SIGCONT)
            self.assertEqual(vela.wait_still(window), (32 - w, y, w, h))

    def test_release_tile_before_shadow_returns(self):
        with Session(scale=1.5) as vela:
            window = vela.open_focused(command=[tool("vela-pattern"), "--shadow-margins", "401", "301"])
            vela.keys("super+Left")
            self.assertEqual(vela.wait_still(window), (0, 0, 640, 720))
            client = vela.clients[-1]
            client.send_signal(signal.SIGSTOP)
            try:
                vela.input("move", 320, 260, "keydown", "super", "down",
                           "move", 320, 100, "up", "keyup", "super")
                self.assertEqual(vela.wait_still(window), (119, 0, 640, 720))
            finally:
                client.send_signal(signal.SIGCONT)
            # The eight-unit shadow can extend above the visible frame.
            self.assertEqual(vela.wait_still(window), (119, 0, 401, 301))

    def test_keyboard_resize_after_a_fractional_move(self):
        with Session() as vela:
            window = vela.open_focused(400, 300)
            x, y, w, h = vela.wait_still(window)
            vela.input("move", x + 100, y + 100, "keydown", "super", "down", "rel", 10.75, 10.75,
                       "up", "keyup", "super")
            moved = vela.wait_still(window)
            self.assertEqual(moved, (x + 11, y + 11, w, h))
            vela.keyboard_interaction("resize")
            vela.keys("Right", "Right", "Return")
            self.assertEqual(vela.wait_still(window), (moved[0], moved[1], w + 10, h))

    def test_cancel_move_after_shadow_returns(self):
        with Session() as vela:
            window = vela.open_focused(command=[tool("vela-pattern"), "--shadow-margins", "401", "301"])
            before = vela.wait_still(window)
            vela.keys("super+Left")
            self.assertEqual(vela.wait_still(window), (0, 0, 960, 1080))
            vela.keyboard_interaction("move")
            self.assertEqual(vela.wait_still(window), before)
            vela.keys("Right")
            x, y, w, h = before
            self.assertEqual(vela.wait_still(window), (x + 10, y, w, h))
            vela.keys("Escape")
            self.assertEqual(vela.wait_still(window), before)

    def test_restore_keeps_position_when_client_shadow_returns(self):
        with Session() as vela:
            log = vela.next_client_log()
            window = vela.open_focused(command=[tool("vela-pattern"), "--shadow-margins", "401", "301"])
            vela.wait_for_client_log(log, lambda s: "417x317 logical" in s, "client shadow")
            before = vela.wait_still(window)
            self.assertEqual(before[2:], (401, 301))
            for enter, leave, size in (("Left", "Right", (960, 1080)), ("Up", "Down", (1920, 1080))):
                with self.subTest(enter=enter):
                    vela.keys(f"super+{enter}")
                    self.assertEqual(vela.wait_still(window), (0, 0, *size))
                    vela.keys(f"super+{leave}")
                    self.assertEqual(vela.wait_still(window), before)

    def test_resize_corner_follows_pending_restore(self):
        with Session() as vela:
            window = vela.open_focused(400, 300)
            x, y, w, h = vela.wait_still(window)
            vela.keys("super+Left")
            self.assertEqual(vela.wait_still(window), (0, 0, 960, 1080))
            client = vela.clients[-1]
            client.send_signal(signal.SIGSTOP)
            try:
                vela.keys("super+Right")
                vela.wait_for(lambda s: s.window(window)["snap"] is None, what="unsnapped")
                # The bottom right of the restored window would be in the
                # top left of the old tile. Drag that corner outwards.
                self.assertEqual(vela.wait_still(window)[:2], (x, y))
                vela.input("move", x + 350, y + 250, "keydown", "super", "down", "right",
                           "move", x + 370, y + 270, "up", "right", "keyup", "super")
            finally:
                client.send_signal(signal.SIGCONT)
            self.assertEqual(vela.wait_still(window), (x, y, w + 20, h + 20))

    def test_snap_during_keyboard_resize_confirmation_or_cancel(self):
        for cancel in (False, True):
            with self.subTest(cancel=cancel), Session() as vela:
                window = vela.open_focused(401, 301, decorated=True)
                x, y, w, h = vela.wait_still(window)
                vela.keyboard_interaction("resize")
                vela.keys("Right", "Right")
                self.assertEqual(vela.wait_still(window), (x, y, w + 10, h))

                # The last drawn width is 411. Escape requests 401, while
                # another step followed by Return requests 421.
                client = vela.clients[-1]
                client.send_signal(signal.SIGSTOP)
                try:
                    if cancel:
                        vela.keys("Escape")
                    else:
                        vela.keys("Right", "Return")
                    vela.keys("super+Left")
                    vela.wait_for(lambda s: s.window(window)["snap"] == LEFT_HALF, what="snapped left")
                finally:
                    client.send_signal(signal.SIGCONT)
                self.assertEqual(vela.wait_still(window), (0, 0, 960, 1080))
                vela.keys("super+Right")
                self.assertEqual(vela.wait_still(window), (x, y, w if cancel else w + 20, h))

    def test_rapid_side_switch_keeps_floating_geometry(self):
        with Session(scale=1.5, size="1920x1080@60") as vela:
            window = vela.open_focused(401, 301)
            before = vela.wait_still(window)
            vela.keys("super+Left")
            vela.wait_for(lambda s: s.window(window)["snap"] == LEFT_HALF, what="snapped left")
            self.assertEqual(vela.wait_still(window), (0, 0, 640, 720))

            # The first Right unsnaps. Keep the left buffer committed until
            # the second Right snaps again, even on a very fast client.
            client = vela.clients[-1]
            client.send_signal(signal.SIGSTOP)
            try:
                vela.input("key", "super+Right", "key", "super+Right")
                vela.wait_for(lambda s: s.window(window)["snap"] == RIGHT_HALF, what="snapped right")
            finally:
                client.send_signal(signal.SIGCONT)
            self.assertEqual(vela.wait_still(window), (640, 0, 640, 720))

            vela.keys("super+Up")
            vela.wait_for(lambda s: s.window(window)["snap"] == [6, 0, 12, 6], what="top-right quarter")
            vela.keys("super+Up")
            vela.wait_for(lambda s: s.window(window)["maximized"], what="maximized")
            vela.keys("super+Down")
            state = vela.wait_for(lambda s: not s.window(window)["maximized"], what="restored")
            self.assertIsNone(state.window(window)["snap"])
            self.assertEqual(vela.wait_still(window), before)

    def test_cancel_keyboard_resize_from_a_tile_restores_the_free_size(self):
        with Session() as vela:
            window = vela.open_focused(401, 301, decorated=True)
            before = vela.wait_still(window)
            vela.keys("super+Left")
            self.assertEqual(vela.wait_still(window)[2], 960)
            vela.keyboard_interaction("resize")
            self.assertEqual(vela.wait_still(window), before)
            vela.keys("Right", "Right")
            self.assertEqual(vela.wait_still(window)[2], before[2] + 10)
            vela.keys("Escape")
            self.assertEqual(vela.wait_still(window), before)

    def test_committed_resize_replaces_the_old_restore_size(self):
        with Session() as vela:
            window = vela.open_focused(401, 301, decorated=True)
            before = vela.wait_still(window)
            vela.keys("super+Left")
            vela.wait_for(lambda s: s.window(window)["snap"] == LEFT_HALF, what="snapped left")
            vela.keys("super+Right")
            self.assertEqual(vela.wait_still(window), before)

            # Once the floating configure has landed, a real resize must
            # become the size restored on the next transition.
            vela.keyboard_interaction("resize")
            vela.keys("Right", "Right", "Return")
            resized = vela.wait_still(window)
            self.assertEqual(resized[2], before[2] + 10)
            vela.keys("super+Up")
            vela.wait_for(lambda s: s.window(window)["maximized"], what="maximized")
            vela.keys("super+Down")
            self.assertEqual(vela.wait_still(window), resized)


class Windows(unittest.TestCase):
    scale = 1.0

    def setUp(self):
        self.vela = Session(scale=self.scale)
        self.vela.start()

    def tearDown(self):
        self.vela.stop()

    def test_transient_is_visible_above_fullscreen_parent(self):
        # A modal XDG toplevel is a regular window, not an xdg_popup. Without
        # moving it into the fullscreen scene layer it can get keyboard focus
        # while remaining completely hidden behind the parent.
        parent = self.vela.open_window(command=[
            tool("vela-pattern"), "--fullscreen-parent", "--transient-delay", "600", "500", "350"
        ])
        state = self.vela.wait_for(lambda s: len(s.windows) == 2, timeout=6,
                                   what="fullscreen parent and its XDG child")
        child = next(w["id"] for w in state.windows if w["id"] != parent)
        self.assertTrue(state.window(parent)["fullscreen"])
        self.assertEqual(state["focused"], child)
        self.vela.wait_still(child)
        w = self.vela.state().window(child)
        cx, cy = int(w["x"] + w["w"] / 2), int(w["y"] + w["h"] / 2)
        self.assertEqual(self.vela.pixels().at(cx, cy), (170, 51, 204))
        # Clicking an uncovered region of the parent raises/focuses it, but
        # must not cover its still-mapped transient.
        self.vela.input("move", 20, 20, "down", "up")
        self.vela.wait_for(lambda s: s["focused"] == parent, what="parent refocused")
        self.assertEqual(self.vela.pixels().at(cx, cy), (170, 51, 204))

    def test_transient_siblings_keep_stacking_order_after_parent_refocus(self):
        # The last opened sibling is focused and must remain above its older
        # sibling even after the parent is brought to the front again.
        parent = self.vela.open_window(command=[
            tool("vela-pattern"), "--transient-delay", "600",
            "--transient-siblings", "500", "350"
        ])
        state = self.vela.wait_for(lambda s: len(s.windows) == 3, timeout=7,
                                   what="parent with two sibling XDG dialogs")
        top = state["focused"]
        self.assertNotEqual(top, parent)
        self.vela.wait_still(top)
        w = self.vela.state().window(top)
        cx, cy = int(w["x"] + w["w"] / 2), int(w["y"] + w["h"] / 2)
        newest_color = (51, 204, 102)
        self.assertEqual(self.vela.pixels().at(cx, cy), newest_color)

        main = self.vela.state().window(parent)
        # This point is inside the parent but outside the centered dialogs.
        self.vela.input("move", main["x"] + 20, main["y"] + 20, "down", "up")
        self.vela.wait_for(lambda s: s["focused"] == parent, what="parent refocused")
        self.assertEqual(self.vela.pixels().at(cx, cy), newest_color)

    def test_transient_inherits_parent_workspace(self):
        parent = self.vela.open_window(command=[
            tool("vela-pattern"), "--transient-delay", "4000", "360", "260"
        ])
        # A background application opens its transient after the user has
        # switched desktops. The transient belongs with its parent.
        self.vela.keys("super+ctrl+d")
        self.vela.wait_for(lambda s: s["workspace"] == 1, what="new desktop")
        state = self.vela.wait_for(lambda s: len(s.windows) == 2, timeout=9,
                                   what="XDG transient on its parent's workspace")
        child = next(w["id"] for w in state.windows if w["id"] != parent)
        self.assertEqual(state.window(child)["workspace"], state.window(parent)["workspace"])
        self.assertEqual(state.window(child)["workspace"], 0)
        # Focus follows the new dialog back to the parent's desktop.
        self.vela.wait_for(lambda s: s["workspace"] == 0 and s["focused"] == child,
                           what="dialog activated on the parent's desktop")

    def test_open_window_is_focused_and_centered(self):
        window = self.vela.open_window(400, 300)
        state = self.vela.wait_for(lambda s: s["focused"] == window, what="the new window has focus")
        w = state.window(window)
        out = state.output
        self.assertEqual((w["w"], w["h"]), (400, 300))
        # In the center of the output (within one unit).
        self.assertAlmostEqual(w["x"] + w["w"] / 2, out["x"] + out["w"] / 2, delta=1)
        self.assertFalse(w["maximized"] or w["minimized"] or w["fullscreen"])

    def test_snap_left_right_and_quarters(self):
        window = self.vela.open_window()
        out = self.vela.state().output
        self.vela.keys("super+Left")
        state = self.vela.wait_for(lambda s: s.window(window)["snap"] == LEFT_HALF, what="snapped left")
        w = state.window(window)
        self.assertEqual((w["x"], w["y"]), (out["x"], out["y"]))
        self.assertAlmostEqual(w["w"], out["w"] / 2, delta=1)
        self.assertAlmostEqual(w["h"], out["h"], delta=1)
        self.vela.keys("super+Right", "super+Right")
        self.vela.wait_for(lambda s: s.window(window)["snap"] == RIGHT_HALF, what="snapped right")
        # From a half, Win+↑ goes to the top quarter.
        self.vela.keys("super+Left", "super+Left", "super+Up")
        self.vela.wait_for(lambda s: s.window(window)["snap"] == TOP_LEFT, what="top-left quarter")

    def test_maximize_and_restore_keeps_geometry(self):
        window = self.vela.open_window(500, 350)
        before = self.vela.wait_for(lambda s: s["focused"] == window).window(window)
        self.vela.keys("super+Up")
        state = self.vela.wait_for(lambda s: s.window(window)["maximized"], what="maximized")
        w, out = state.window(window), state.output
        self.assertEqual((w["x"], w["y"], w["w"], w["h"]), (out["x"], out["y"], out["w"], out["h"]))
        self.vela.keys("super+Down")
        state = self.vela.wait_for(lambda s: not s.window(window)["maximized"], what="restored")
        after = state.window(window)
        self.assertEqual((after["x"], after["y"], after["w"], after["h"]),
                         (before["x"], before["y"], before["w"], before["h"]))

    def test_minimize_and_alt_tab_restores(self):
        first = self.vela.open_window()
        second = self.vela.open_window()
        self.vela.wait_for(lambda s: s["focused"] == second)
        self.vela.keys("super+Down") # not maximized: it minimizes
        state = self.vela.wait_for(lambda s: s.window(second)["minimized"], what="minimized")
        self.assertEqual(state["focused"], first) # focus moves to the window below
        # Alt+Tab restores minimized windows too, like Windows.
        self.vela.input("keydown", "alt", "key", "tab", "sleep", "100", "keyup", "alt")
        state = self.vela.wait_for(lambda s: s["focused"] == second and not s.window(second)["minimized"],
                                   what="restored with Alt+Tab")

    def test_alt_tab_switches_to_previous_window(self):
        first = self.vela.open_window()
        second = self.vela.open_window()
        self.vela.wait_for(lambda s: s["focused"] == second)
        self.vela.input("keydown", "alt", "key", "tab", "sleep", "100", "keyup", "alt")
        self.vela.wait_for(lambda s: s["focused"] == first, what="Alt+Tab: the previous window")
        self.vela.input("keydown", "alt", "key", "tab", "sleep", "100", "keyup", "alt")
        self.vela.wait_for(lambda s: s["focused"] == second, what="Alt+Tab again: back again")

    def test_number_shortcuts_switch_and_move_in_desktop_mode(self):
        path = self.vela.config_path()
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as conf:
            conf.write("super-number-keys=desktops\n")
        self.vela.command("reload-config")
        window = self.vela.open_window()
        self.vela.command("workspace new")
        self.vela.keys("super+shift+2")
        self.vela.wait_for(lambda s: s.window(window)["workspace"] == 1,
                           what="the focused window moved by Super+Shift+2")
        # On AZERTY the physical 2 key produces é without Shift.
        subprocess.run([tool("vela-input"), "key", "super+eacute"],
                       env=dict(self.vela.client_env, VELA_TEST_XKB_LAYOUT="fr"), check=True)
        self.vela.wait_for(lambda s: s["workspace"] == 1, what="the desktop selected by the physical 2 key")
        self.vela.keys("super+0")
        self.assertEqual(self.vela.state()["workspaces"], 2)
        with open(path, "w") as conf:
            conf.write("super-number-keys=off\n")
        self.vela.command("reload-config")
        self.vela.keys("super+1")
        self.assertEqual(self.vela.state()["workspace"], 1)

    def desktops_mode_with_logged_windows(self):
        """Super+number on desktops, and a window on each of two desktops
        whose client logs its keys (vela-pattern --log-keys): returns the second
        window and its log."""
        path = self.vela.config_path()
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as conf:
            conf.write("super-number-keys=desktops\n")
        self.vela.command("reload-config")
        self.vela.open_window()
        self.vela.command("workspace new switch")
        self.vela.wait_for(lambda s: s["workspace"] == 1, what="desktop 2")
        log = self.vela.next_client_log()
        window = self.vela.open_window(command=[tool("vela-pattern"), "--log-keys", "400", "300"])
        self.vela.command("workspace switch 0")
        self.vela.wait_for(lambda s: s["workspace"] == 0, what="desktop 1")
        return window, log

    @staticmethod
    def client_log(path):
        with open(path, errors="replace") as file:
            return file.read()

    def test_desktop_switch_keeps_the_number_from_the_window_there(self):
        window, log = self.desktops_mode_with_logged_windows()
        with self.vela.input_session() as send:
            send("keydown", "super", "keydown", "2")
            self.vela.wait_for(lambda s: s["workspace"] == 1 and s["focused"] == window,
                               what="desktop 2 and its window focused")
            # Entered with Super alone held (KEY_LEFTMETA, 125): the 2 is
            # the compositor's, its release too.
            enters = re.findall(r"keyboard-enter(.*)", self.client_log(log))
            self.assertEqual([keys.split() for keys in enters[-1:]], [["125"]], enters)
            send("keyup", "2", "keyup", "super")

    def test_number_released_during_keyboard_move_is_let_go(self):
        window, log = self.desktops_mode_with_logged_windows()
        with self.vela.input_session() as send:
            send("keydown", "super", "keydown", "2")
            self.vela.wait_for(lambda s: s["workspace"] == 1 and s["focused"] == window,
                               what="desktop 2 and its window focused")
            send("keyup", "super")
            x = self.vela.state().window(window)["x"]
            self.vela.keyboard_interaction("move")
            # Let go during the Move; its step lands with Return.
            send("keyup", "2", "key", "Right", "key", "Return")
            self.vela.wait_for(lambda s: s.window(window)["x"] == x + 10, what="the window moved by the keyboard")
            time.sleep(0.3)
            mark = len(self.client_log(log))
            # A plain 2 after the Move: both its press and its release reach
            # the window (KEY_2 is 3).
            send("key", "2")
            self.vela.wait_for(lambda _: "vela-pattern: key 3 0" in self.client_log(log)[mark:],
                               read_state=False, what="the release of 2 in the window")
        self.assertIn("vela-pattern: key 3 1", self.client_log(log)[mark:])

    def test_switch_desktop_during_alt_tab(self):
        shell = self.vela.fake_shell()
        first = self.vela.open_window()
        self.vela.open_window()
        with self.vela.input_session() as send:
            send("keydown", "alt", "key", "tab")
            shell.wait_for("switcher-show ", containing=first)
            self.vela.command("workspace new switch")
            self.vela.wait_for(lambda s: s["workspace"] == 1, what="the new desktop")
            # The previews belong to the desktop we just left. Releasing
            # Alt must not activate one of them and take us straight back.
            shell.barrier()
            self.assertIn("switcher-hide", shell.received())
            send("keyup", "alt")
            self.assertEqual(self.vela.state()["workspace"], 1)

    def test_switch_desktop_during_keyboard_move(self):
        window = self.vela.open_window()
        self.vela.keyboard_interaction("move")
        # A desktop change from outside the keyboard (e.g. a touchpad
        # gesture) must not leave the hidden window consuming all keys.
        self.vela.command("workspace new switch")
        state = self.vela.wait_for(lambda s: s["workspace"] == 1, what="the new desktop")
        self.assertIsNone(state["keyboardInteraction"])
        self.vela.keys("super+ctrl+Left")
        self.vela.wait_for(lambda s: s["workspace"] == 0 and s["focused"] == window,
                           what="keyboard shortcuts working on the new desktop")

    def test_pin_window_from_another_desktop(self):
        # Task View can show a different desktop on hover. Pinning one of
        # its windows must make it visible and clickable here immediately.
        window = self.vela.open_window()
        x, y, w, h = physical(self.vela.state().window(window), self.scale)
        point = x + w // 3, y + h // 3
        original = self.vela.pixels().at(*point)
        self.vela.command(f"window {window} move-to-new")
        self.vela.wait_for(lambda s: s.window(window)["workspace"] == 1, what="the window sent away")
        self.vela.wait_for(lambda _: self.vela.pixels().at(*point) != original,
                           read_state=False, what="the window hidden")
        self.vela.command(f"window {window} sticky")
        self.vela.wait_for(lambda s: s.window(window)["sticky"], what="the window on all desktops")
        self.vela.wait_for(lambda _: self.vela.pixels().at(*point) == original,
                           read_state=False, what="the pinned window visible here")
        self.vela.input("move", round(point[0] / self.scale), round(point[1] / self.scale), "down", "up")
        self.vela.wait_for(lambda s: s["workspace"] == 0 and s["focused"] == window,
                           what="the pinned window focused here")

    def test_pin_window_while_its_desktop_slides_out(self):
        # A wide window covers the center throughout the slide. It should
        # take clicks as soon as it is pinned, even before the slide ends.
        window = self.vela.open_window(1200, 600)
        path = self.vela.config_path()
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as conf:
            conf.write("animation-duration=300\n")
        self.vela.command("reload-config")
        self.vela.command("workspace new switch")
        state = self.vela.wait_for(lambda s: s["workspace"] == 1, what="the new desktop")
        self.vela.command(f"window {window} sticky")
        self.vela.wait_for(lambda s: s.window(window)["sticky"], what="the window on all desktops")
        self.vela.input("move", state.output["w"] // 2, state.output["h"] // 2, "down", "up")
        self.vela.wait_for(lambda s: s["workspace"] == 1 and s["focused"] == window,
                           what="the pinned window taking the click during the slide")

    def leave_during_restore(self, fullscreen):
        # A restore completes after the real window has moved away. Its
        # surface must stay hidden on the desktop without the window.
        out = self.vela.state().output
        point = round(out["w"] * self.scale / 2), round(out["h"] * self.scale / 2)
        background = self.vela.pixels().at(*point)
        command = [tool("vela-pattern"), "--fullscreen-parent", "640", "480"] if fullscreen else None
        window = self.vela.open_window(command=command)
        self.assertEqual(self.vela.state().window(window)["fullscreen"], fullscreen)
        self.assertNotEqual(self.vela.pixels().at(*point), background)
        self.vela.command(f"window {window} minimize")
        self.vela.wait_for(lambda s: s.window(window)["minimized"], what="the window minimized")
        self.vela.command(f"window {window} restore")
        self.vela.wait_for(lambda s: s["focused"] == window, what="restore started")
        if fullscreen:
            self.vela.command("workspace new switch")
            self.vela.wait_for(lambda s: s["workspace"] == 1, what="the new desktop")
        else:
            self.vela.command(f"window {window} move-to-new")
            self.vela.wait_for(lambda s: s.window(window)["workspace"] == 1, what="the window sent away")
        self.vela.wait_still(window)
        self.assertEqual(self.vela.pixels().at(*point), background)

    def test_move_window_away_during_restore(self):
        self.leave_during_restore(fullscreen=False)

    def test_switch_desktop_during_fullscreen_restore(self):
        self.leave_during_restore(fullscreen=True)

    def test_delayed_desktop_actions(self):
        window = self.vela.open_window()
        data = self.vela.query("workspace new\nworkspace new\nworkspace rename 1 Same\nworkspace rename 2 Same\nworkspaces")
        first, selected, last = data["ids"]
        # The menu knows the desktop id while the list and the active
        # desktop change. Send the queued command after the change.
        data = self.vela.query(f"workspace close @{first}\nworkspace move @{selected} right\nworkspaces")
        self.assertEqual(data["ids"], [last, selected])
        self.vela.command(f"workspace switch @{last}")
        self.vela.wait_for(lambda s: s["workspace"] == 0, what="desktop C")
        self.vela.command(f"window {window} move-to @{last}")
        self.vela.wait_for(lambda s: s.window(window)["workspace"] == 0, what="window on C")
        self.vela.command(f"window {window} move-to @{selected}")
        self.vela.wait_for(lambda s: s.window(window)["workspace"] == 1, what="window on B")
        data = self.vela.query(f"workspace close @{selected}\nworkspace new\n"
                               f"window {window} move-to @{selected}\nworkspace switch @{selected}\nworkspaces")
        self.assertNotIn(selected, data["ids"])
        self.assertEqual(data["current"], 0)
        self.assertEqual(data["windows"][window], 0)

    def test_virtual_desktops(self):
        window = self.vela.open_window()
        self.vela.keys("super+ctrl+d") # a new desktop, and we go there
        state = self.vela.wait_for(lambda s: s["workspaces"] == 2 and s["workspace"] == 1, what="desktop 2")
        self.assertEqual(state.window(window)["workspace"], 0) # the window stays on the first
        other = self.vela.open_window()
        self.assertEqual(self.vela.state().window(other)["workspace"], 1)
        self.vela.keys("super+ctrl+Left")
        state = self.vela.wait_for(lambda s: s["workspace"] == 0, what="desktop 1 again")
        self.assertEqual(state["focused"], window)
        # Closing desktop 2: its window moves to the desktop next to it.
        self.vela.command("workspace close 1")
        state = self.vela.wait_for(lambda s: s["workspaces"] == 1, what="a single desktop")
        self.assertEqual(state.window(other)["workspace"], 0)

    def test_system_prompt_keeps_focus_over_new_windows(self):
        # The keyring asks for the password while the app that asked opens its
        # window: the dialog stays in front with the keyboard.
        # Only the installed program gets that place, not any app that takes
        # its name (test_fullscreen_stack.py has the impostor).
        program = self.vela.install_prompt("ksecretd")
        prompt = self.vela.open_window(command=[program, "--app-id", "org.kde.ksecretd", "300", "200"])
        self.vela.wait_for(lambda s: s["focused"] == prompt)
        app = self.vela.open_window()
        state = self.vela.wait_for(lambda s: s.has(app), what="the app's window")
        self.assertEqual(state["focused"], prompt)
        self.assertEqual(state.windows[0]["id"], prompt) # on top
        # Once the dialog closes, the keyboard goes to the app.
        self.vela.keys("alt+F4")
        self.vela.wait_for(lambda s: not s.has(prompt) and s["focused"] == app, what="focus to the app")

    def test_close_with_alt_f4(self):
        window = self.vela.open_window()
        self.vela.wait_for(lambda s: s["focused"] == window)
        self.vela.keys("alt+F4")
        self.vela.wait_for(lambda s: not s.has(window), what="window closed")


    def test_popup_stays_on_screen(self):
        # A menu that would go off the output on the right slides inside
        # (popup.c); one that fits stays where the app wants it.
        magenta = (255, 0, 255)
        for anchor_x, inside in ((1500, False), (40, True)):
            window = self.vela.open_window(300, 200, command=[tool("vela-pattern"), "--popup", f"{anchor_x},50",
                                                               "300", "200"])
            w = self.vela.state().window(window)
            out = self.vela.state().output
            x = w["x"] + anchor_x if inside else out["x"] + out["w"] - 200
            y = w["y"] + 50
            time.sleep(0.4)
            image = self.vela.pixels()
            def at(lx, ly):
                return image.at(round(lx * self.scale), round(ly * self.scale))
            self.assertEqual(at(x + 100, y + 75), magenta, f"popup anchored at {anchor_x}")
            self.assertEqual(at(x + 3, y + 3), magenta)
            self.assertEqual(at(x + 196, y + 146), magenta)
            self.assertNotEqual(at(x - 4, y + 75), magenta)
            self.vela.keys("alt+F4")
            self.vela.wait_for(lambda s: not s.has(window), what="window closed")

    def test_popup_stays_off_the_taskbar(self):
        # A window's tooltip or menu is drawn below the taskbar: one that
        # would reach it stops above it. A fullscreen window covers the
        # taskbar, and its menus use the whole output.
        magenta = (255, 0, 255)
        bar = 48
        # vela-pattern opens its menu with the window, which must not be
        # rising into place meanwhile.
        os.makedirs(os.path.dirname(self.vela.config_path()), exist_ok=True)
        with open(self.vela.config_path(), "w") as conf:
            conf.write("animation-effects=no\n")
        self.vela.command("reload-config")
        self.vela.clients.append(subprocess.Popen([tool("vela-panel"), "taskbar"], env=self.vela.client_env))
        self.vela.wait_for(lambda s: any(layer["mapped"] for layer in s["layers"]), what="the taskbar")
        for options, reserved in (([], bar), (["--fullscreen-parent"], 0)):
            with self.subTest(options=options):
                window = self.vela.open_window(300, 200, command=[
                    tool("vela-pattern"), *options, "--popup", "40,2000", "300", "200"])
                self.vela.wait_for(lambda s: s.window(window)["fullscreen"] == bool(options), what="the window")
                self.vela.wait_still(window)
                state = self.vela.state()
                x = state.window(window)["x"] + 40
                bottom = state.output["y"] + state.output["h"] - reserved

                def at(lx, ly):
                    return self.vela.pixels().at(round(lx * self.scale), round(ly * self.scale))
                self.vela.wait_for(lambda _: at(x + 100, bottom - 3) == at(x + 100, bottom - 147) == magenta,
                                   what="the whole menu at the bottom", read_state=False)
                self.assertNotEqual(at(x + 100, bottom - 154), magenta)
                self.vela.keys("alt+F4")
                self.vela.wait_for(lambda s: not s.has(window), what="window closed")

    def test_popup_of_a_window_above_or_below_the_taskbar(self):
        # What counts is where the window is drawn, not that it is fullscreen:
        # one that stepped back for another window has the taskbar over it,
        # and a dialog of one in the foreground covers the taskbar too.
        magenta = (255, 0, 255)
        self.vela.clients.append(subprocess.Popen([tool("vela-panel"), "taskbar"], env=self.vela.client_env))
        self.vela.wait_for(lambda s: any(layer["mapped"] for layer in s["layers"]), what="the taskbar")
        for case, reserved in (("stepped back", 48), ("dialog", 0)):
            with self.subTest(case=case):
                dialog = ["--transient-delay", "0"] if case == "dialog" else []
                self.vela.open_window(command=[tool("vela-pattern"), "--fullscreen-parent", *dialog,
                                               "--popup-on-hover", "--popup", "40,2000", "300", "200"])
                state = self.vela.wait_for(lambda s: any(w["fullscreen"] for w in s.windows), what="the window")
                full = next(w["id"] for w in state.windows if w["fullscreen"])
                if dialog:
                    state = self.vela.wait_for(lambda s: len(s.windows) == 2, what="its dialog")
                    other = next(w["id"] for w in state.windows if not w["fullscreen"])
                else:
                    other = self.vela.open_window(300, 200)
                self.vela.wait_for(lambda s: s["focused"] == other, what="the other window in front")
                self.vela.wait_still(other)
                state = self.vela.state()
                over = state.window(other) if dialog else {"x": 0, "y": 0}
                self.vela.input("move", over["x"] + 30, over["y"] + 60, "sleep", 100,
                                "move", over["x"] + 32, over["y"] + 61, "sleep", 100)
                x = over["x"] + 40 + 100
                bottom = state.output["y"] + state.output["h"] - reserved

                def at(lx, ly):
                    return self.vela.pixels().at(round(lx * self.scale), round(ly * self.scale))
                self.vela.wait_for(lambda _: at(x, bottom - 3) == at(x, bottom - 147) == magenta,
                                   what="the whole menu at the bottom", read_state=False)
                self.assertNotEqual(at(x, bottom - 154), magenta)
                for window in (other, full):
                    self.vela.close_window(window)


class WindowsAt125(Windows):
    """Le stesse prove a scala frazionaria."""
    scale = 1.25

    def test_snapped_halves_cover_exact_pixels(self):
        window = self.vela.open_window()
        out = self.vela.state().output
        width = round(out["w"] * self.scale)
        self.vela.keys("super+Left")
        state = self.vela.wait_for(lambda s: s.window(window)["snap"] == LEFT_HALF)
        x, _, w, _ = physical(state.window(window), self.scale)
        self.assertEqual((x, w), (0, width // 2))


class DesktopSnapshots(unittest.TestCase):
    def test_minimize_and_close_on_another_desktop(self):
        # A game can minimize itself after focus has moved away. Task View
        # can also close a window without visiting its desktop.
        with Session(env={"VELA_DEBUG_ANIMATION": "1"}) as vela:
            output = vela.state().output
            point = output["w"] // 2, output["h"] // 2
            background = vela.pixels().at(*point)
            for action in ("minimize", "close"):
                with self.subTest(action=action):
                    window = vela.open_window()
                    self.assertNotEqual(vela.pixels().at(*point), background)
                    vela.command(f"window {window} move-to-new")
                    vela.wait_for(lambda s: s.window(window)["workspace"] != s["workspace"], what="the window away")
                    vela.wait_for(lambda _: vela.pixels().at(*point) == background,
                                  read_state=False, what="the window hidden")
                    mark = len(vela.log_text())
                    if action == "close":
                        vela.close_window(window)
                    else:
                        vela.command(f"window {window} minimize")
                        vela.wait_for(lambda s: s.window(window)["minimized"], what="the hidden window minimized")
                    # The capture waits for a frame. Even a snapshot that
                    # flew past the sampled point would appear in the log.
                    self.assertEqual(vela.pixels().at(*point), background)
                    self.assertNotIn(f"animation: {action} #", vela.log_text()[mark:])

    def test_switch_during_close(self):
        with Session(env={"VELA_DEBUG_ANIMATION": "1"}) as vela:
            window = vela.open_window()
            os.makedirs(os.path.dirname(vela.config_path()), exist_ok=True)
            with open(vela.config_path(), "w") as conf:
                conf.write("animation-duration=300\n")
            vela.command("reload-config")
            vela.close_window(window)
            vela.wait_for_log("animation: close #")
            vela.command("workspace new switch")
            vela.wait_for_log("animation: desktop #")
            before, after = vela.log_text().split("Desktop 2 of 2", 1)
            self.assertNotRegex(before, r"animation: close #\d+ retired")
            self.assertNotIn("animation: close #", after)


if __name__ == "__main__":
    unittest.main()
