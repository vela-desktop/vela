# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""X11 apps through Xwayland (xwayland.c): a managed window is a window like
any other (centered, with Vela's title bar, maximized and closed from the
keyboard); an override-redirect menu stays where the app puts it. The
window is tools/vela-x11, which draws only on Expose; Xwayland starts with
it, so its window is created while the X window manager is being set up."""

import os
import re
import select
import signal
import subprocess
import time
import unittest

from harness import Session, tool

ORANGE = (255, 128, 0)
GREEN = (0, 192, 0)


class X11(unittest.TestCase):
    def setUp(self):
        if not os.path.exists(tool("vela-x11")):
            self.skipTest("vela-x11 not built (needs xcb)")
        if self._testMethodName == "test_last_opening_frame_updates_x11_position":
            # Half-second frames make the final animation step large rather
            # than a subpixel correction, as on an overloaded remote host.
            self.vela = Session(size="1920x1080@2", env={"VELA_DEBUG_ANIMATION": "1"})
        elif self._testMethodName in ("test_wine_withdrawn_offscreen_recovers_on_previous_output",
                                     "test_wine_fullscreen_restores_client_across_title_changes"):
            self.vela = Session(scale=1.25, size="2560x1440@60")
        elif self._testMethodName.endswith("_during_desktop_slide"):
            self.vela = Session(env={"VELA_DEBUG_ANIMATION": "1"})
        else:
            self.vela = Session()
        self.vela.start()
        if "Xwayland not available" in self.vela.log_text():
            self.vela.stop()
            self.skipTest("Xwayland not available")
        display = self.vela.wait_for_log("Xwayland on DISPLAY=", lambda line: line.split("DISPLAY=")[1].split()[0])
        self.env = dict(self.vela.client_env, DISPLAY=display)

    def tearDown(self):
        self.vela.stop()

    def open_x11(self, *args):
        before = {w["id"] for w in self.vela.state().windows}
        self.vela.clients.append(subprocess.Popen([tool("vela-x11"), *map(str, args)], env=self.env))
        state = self.vela.wait_for(lambda s: {w["id"] for w in s.windows} - before, timeout=15,
                                   what="the X11 window")
        window = next(iter({w["id"] for w in state.windows} - before))
        self.vela.wait_still(window)
        return window

    def test_window_is_managed(self):
        window = self.open_x11(300, 200)
        state = self.vela.wait_for(lambda s: s["focused"] == window, what="the X11 window has focus")
        w = state.window(window)
        out = state.output
        self.assertEqual((w["app"], w["title"]), ("vela.x11", "vela-x11"))
        self.assertEqual(w["w"], 300)
        self.assertEqual(w["x"], out["x"] + (out["w"] - 300) // 2)
        # The app's content below Vela's title bar.
        image = self.vela.pixels()
        self.assertEqual(image.at(w["x"] + 150, w["y"] + w["h"] - 60), ORANGE)

        self.vela.keys("super+Up")
        state = self.vela.wait_for(lambda s: s.window(window)["maximized"], what="maximized")
        self.assertEqual(state.window(window)["w"], out["w"])
        self.vela.keys("super+Down")
        state = self.vela.wait_for(lambda s: not s.window(window)["maximized"], what="restored")
        self.assertEqual(state.window(window)["w"], 300)

        self.vela.keys("alt+F4")
        self.vela.wait_for(lambda s: not s.has(window), what="the X11 window closed")

    def x11_control(self, *args):
        subprocess.run([tool("vela-x11"), *map(str, args)], env=self.env, check=True)

    def test_background_activation_does_not_interrupt_fullscreen(self):
        path = os.path.join(self.vela.directory, "background-xid")
        background = self.open_x11("--id-file", path, 300, 200)
        with open(path, encoding="ascii") as xid_file:
            xid = xid_file.read().strip()
        for x11 in (False, True):
            with self.subTest(x11_game=x11):
                command = [tool("vela-x11"), "--start-fullscreen", "640", "480"] if x11 else [
                    tool("vela-pattern"), "--fullscreen-parent", "640", "480"]
                fullscreen = self.vela.open_window(command=command, env=self.env if x11 else None)
                self.vela.wait_for(lambda s: s["focused"] == fullscreen and s.window(fullscreen)["fullscreen"],
                                   what="foreground fullscreen game")
                baseline = self.vela.pixels()
                for _ in range(5):
                    self.x11_control("--activate", xid)
                    time.sleep(0.05)  # let the XWM receive each asynchronous client message
                    self.assertEqual(self.vela.state()["focused"], fullscreen)
                self.assertIsNone(self.vela.pixels().changed_bounds(baseline))

                # Explicit selection still raises the app, including when it
                # is minimized.
                self.vela.command(f"window {background} minimize")
                self.vela.wait_for(lambda s: s.window(background)["minimized"], what="background minimized")
                self.x11_control("--activate", xid)
                time.sleep(0.1)
                state = self.vela.state()
                self.assertTrue(state.window(background)["minimized"])
                self.assertEqual(state["focused"], fullscreen)
                self.vela.command(f"window {background} activate")
                self.vela.wait_for(lambda s: s["focused"] == background,
                                   what="explicit window activation")
                self.vela.command(f"window {fullscreen} close")
                self.vela.wait_for(lambda s: not s.has(fullscreen), what="game closed")

    def test_last_opening_frame_updates_x11_position(self):
        path = os.path.join(self.vela.directory, "opening-xid")
        window = self.open_x11("--id-file", path, 300, 200)
        self.vela.wait_for_log("retired wall", timeout=5)
        with open(path, encoding="ascii") as source:
            xid = source.read().strip()
        frame = self.vela.state().window(window)
        expected = (frame["x"], frame["y"] + 32, frame["w"], frame["h"] - 32)
        # XWM configuration and this query travel over separate connections.
        # Let Xwayland consume pending configuration, but prevent a later
        # compositor frame from repairing the stale position under test.
        os.kill(self.vela.process.pid, signal.SIGSTOP)
        try:
            self.vela.wait_for(lambda _: self.x11_geometry(xid) == expected, read_state=False,
                               what="X11 position from the last opening frame")
        finally:
            os.kill(self.vela.process.pid, signal.SIGCONT)

    def x11_geometry(self, xid):
        # Query the X11 server, not the Wayland compositor's scene geometry.
        # They can disagree when Vela resizes the X11 window *before* moving
        # its scene node into the final fullscreen/restored position.
        result = subprocess.check_output([tool("vela-x11"), "--geometry", xid],
                                         env=self.env, text=True, timeout=5)
        return tuple(map(int, result.split()))

    def assert_x11_geometry_matches(self, view_id, xid, expected_size=True):
        def matches(state):
            w = state.window(view_id)
            x, y, width, height = self.x11_geometry(xid)
            # Vela's frame rectangle can include its server-side title bar.
            # The X11 surface top-left must match horizontally, while in
            # fullscreen (no title bar) it must also match vertically.
            return x == w["x"] and (not expected_size or width == w["w"]) and (
                not w["fullscreen"] or y == w["y"])
        self.vela.wait_for(matches, timeout=3, what="X11 root coordinates agree with Vela scene")

    def test_x11_fullscreen_on_primary_with_secondary_above(self):
        # Vela's Wayland output space can use negative positions, but Wine's
        # XRandR root must have an origin at zero and include both displays.
        # The previously failing layout exposed (0,-1080) to XWayland and
        # left Isaac rendering at the upper monitor's 1920x1080 resolution.
        path = os.path.join(self.vela.directory, "negative-output-xid")
        view_id = self.open_x11("--id-file", path, "--wine-style", "0x96000000",
                                "--start-fullscreen", 300, 200)
        with open(path, encoding="ascii") as f:
            xid = f.read().strip()
        self.vela.command("test-output add 1920x1080")
        self.vela.wait_for(lambda s: len(s["outputs"]) == 2, what="second Xwayland output")
        self.vela.randr("--output", "HEADLESS-2", "--pos", "0,-1080", "--scale", "1")
        state = self.vela.wait_for(lambda s: any(
            o["name"] == "HEADLESS-1" and o["y"] == 1080 for o in s["outputs"]),
            what="root-aligned output positions")
        self.assertEqual((state.window(view_id)["x"], state.window(view_id)["y"]), (0, 1080))
        self.vela.wait_for(lambda s: subprocess.check_output(
            [tool("vela-x11"), "--root-size"], env=self.env, text=True).strip() == "1920 2160",
            what="Xwayland root covers both displays")
        self.assertEqual(self.x11_geometry(xid), (0, 1080, 1920, 1080))
        self.x11_control("--set-wine-style", xid, "0x16cf0000")
        self.vela.wait_for(lambda s: not s.window(view_id)["fullscreen"], what="windowed above-layout Wine")
        self.x11_control("--set-wine-style", xid, "0x96000000")
        state = self.vela.wait_for(lambda s: s.window(view_id)["fullscreen"],
                                   what="fullscreen above-layout Wine")
        self.assertEqual((state.window(view_id)["x"], state.window(view_id)["y"]), (0, 1080))
        self.assertEqual(self.x11_geometry(xid), (0, 1080, 1920, 1080))

    def test_x11_title_added_after_move(self):
        window, xid = self.open_x11_xid("decorations", 400, 300)
        self.x11_control("--decorations", xid, "off")
        self.vela.wait_for(lambda s: s.window(window)["h"] == 300, what="X11 title hidden")
        x, y, w, h = self.vela.wait_still(window)
        self.vela.input("move", x + 150, y + 100, "keydown", "super", "down",
                        "move", x + 150, 100, "up", "keyup", "super")
        self.assertEqual(self.vela.wait_still(window), (x, 0, w, h))
        self.x11_control("--decorations", xid, "on")
        self.vela.wait_for(lambda s: s.window(window)["h"] == h + 32, what="X11 title added")
        self.assertEqual(self.vela.wait_still(window), (x, 0, w, h + 32))
        self.assertEqual(self.x11_geometry(xid), (x, 32, w, h))

    def test_wine_withdrawn_offscreen_recovers_on_previous_output(self):
        # A saved root-relative Y of 1838 gets the lower output's origin
        # added a second time. Wine withdraws the game without remapping it.
        self.vela.command("test-output add 1920x1080")
        self.vela.wait_for(lambda s: len(s["outputs"]) == 2, what="second output")
        self.vela.randr("--output", "HEADLESS-2", "--pos", "0,-1080", "--scale", "1")
        self.vela.input("move", 1000, 1600)
        game, xid = self.open_x11_xid("game", "--wine-style", "0x96000000", "--start-fullscreen", 640, 480)
        self.assertEqual(self.x11_geometry(xid), (0, 1350, 2560, 1440))
        self.assertEqual(subprocess.check_output([tool("vela-x11"), "--root-size"], env=self.env,
                                                 text=True).split(), ["2560", "2790"])
        self.vela.input("move", 500, 300)  # a fresh map would open on the upper output
        for timing in ("after-unmap", "after-move", "before-unmap", "motif-only", "motif-after-exit",
                       "motif-after-move", "intermediate-move"):
            with self.subTest(style=timing):
                motif = timing.startswith("motif-")
                if motif:
                    # Proton can restore Motif decorations while the Wine
                    # property still describes the fullscreen WS_POPUP.
                    self.x11_control("--decorations", xid, "off")
                    self.vela.wait_still(game)
                    if timing == "motif-after-exit":
                        self.x11_control("--fullscreen", xid, "off")
                        self.vela.wait_for(lambda s: not s.window(game)["fullscreen"], interval=0.01,
                                           what="explicit fullscreen exit before title")
                    if timing != "motif-after-move":
                        self.x11_control("--decorations", xid, "on")
                elif timing == "before-unmap":
                    self.x11_control("--set-wine-style", xid, "0x16ce0000")
                    self.vela.wait_for(lambda s: not s.window(game)["fullscreen"], interval=0.01,
                                       what="the style change reached Vela before the withdrawal")
                self.x11_control("--map", xid, "off")
                if timing in ("after-unmap", "intermediate-move"):
                    self.x11_control("--set-wine-style", xid, "0x16ce0000")
                self.vela.wait_for(lambda s: not s.has(game), interval=0.01, what="the game withdrawn")
                if timing == "intermediate-move":
                    self.x11_control("--move", xid, 799, 2789, 960, 508)
                    self.vela.wait_for(lambda _: self.x11_geometry(xid) == (799, 2789, 960, 508),
                                       read_state=False, interval=0.01, what="one row still visible")
                    time.sleep(0.04)  # a pause longer than the usual 12 ms coalescing delay
                    self.wait_wm_state(xid, "withdrawn", "no rescue until entirely off screen")
                self.x11_control("--move", xid, 799, 3188, 960, 508)
                if timing.endswith("after-move"):
                    self.vela.wait_for(lambda _: self.x11_geometry(xid) == (799, 3188, 960, 508),
                                       read_state=False, interval=0.01, what="offscreen while still a popup")
                    time.sleep(0.04)  # let the first style read return WS_POPUP
                    if motif:
                        self.x11_control("--decorations", xid, "on")
                    else:
                        self.x11_control("--set-wine-style", xid, "0x16ce0000")

                state = self.vela.wait_for(lambda s: not s.window(s["focused"])["fullscreen"],
                                           what="the game restored and focused in windowed mode")
                game = state["focused"]
                self.assertEqual(state.window(game)["output"], "HEADLESS-1")
                self.vela.wait_still(game)
                self.wait_wm_state(xid, "normal", "the game mapped again")
                x, y, width, height = self.x11_geometry(xid)
                self.assertEqual((width, height), (960, 508))
                self.assertTrue(0 <= x <= 2560 - width and 1350 <= y <= 2790 - height, (x, y))
                self.assertEqual(self.vela.pixels().at(x + width // 2, y - 1350 + height // 2), ORANGE)

                if motif or timing == "before-unmap":
                    self.x11_control("--fullscreen", xid, "on")
                if not motif:
                    self.x11_control("--set-wine-style", xid, "0x96000000")
                self.vela.wait_for(lambda s: s["focused"] == game and s.window(game)["fullscreen"]
                                   and self.x11_geometry(xid) == (0, 1350, 2560, 1440),
                                   what="back to fullscreen on the lower output")

    def test_wine_withdrawal_respects_client_intent(self):
        styles = {"hidden": "0x06ce0000", "minimized": "0x36ce0000", "child": "0x56ce0000"}
        for case in (*styles, "non-Wine", "still-popup", "one-pixel-visible", "iconify", "destroy", "late",
                     "desktop-change"):
            with self.subTest(case=case):
                style = () if case == "non-Wine" else ("--wine-style", "0x96000000")
                game, xid = self.open_x11_xid(case, *style, "--start-fullscreen", 640, 480)
                self.assertEqual(self.vela.state()["focused"], game)
                self.x11_control("--map", xid, "off")
                if case not in ("non-Wine", "still-popup", "destroy"):
                    self.x11_control("--set-wine-style", xid, styles.get(case, "0x16ce0000"))
                self.vela.wait_for(lambda s: not s.has(game), interval=0.01, what="the game withdrawn")
                if case == "iconify":
                    self.x11_control("--request-iconify", xid)
                elif case == "late":
                    time.sleep(0.35)  # a later move is no longer part of the fullscreen exit
                elif case == "desktop-change":
                    self.vela.command("workspace new switch")
                y = 1079 if case == "one-pixel-visible" else 1400
                self.x11_control("--move", xid, 300, y, 960, 508)
                self.vela.wait_for(lambda _: self.x11_geometry(xid) == (300, y, 960, 508), read_state=False,
                                   interval=0.01, what="the withdrawn client's geometry")
                if case == "destroy":
                    # The client disappears while the XWM still awaits the new style.
                    client = self.vela.clients[-1]
                    client.terminate()
                    client.wait(timeout=5)
                time.sleep(0.35)  # outlast the recovery timer
                self.assertFalse(self.vela.state().windows)
                if case != "destroy":
                    self.wait_wm_state(xid, "withdrawn", "the game stays withdrawn")

    def test_wine_withdrawal_respects_focus_change(self):
        first = self.vela.open_window()
        second = self.vela.open_window()
        game, xid = self.open_x11_xid("game", "--wine-style", "0x96000000", "--start-fullscreen", 640, 480)
        self.assertEqual(self.vela.state()["focused"], game)
        self.x11_control("--map", xid, "off")
        # Automatic refocus on withdrawal is normal. Explicitly choosing a
        # different window afterwards must prevent the game from returning.
        self.vela.wait_for(lambda s: not s.has(game) and s["focused"] == second, interval=0.01,
                           what="focus returned to the previous window")
        self.vela.command(f"window {first} activate")
        self.vela.wait_for(lambda s: s["focused"] == first, interval=0.01, what="explicit activation")
        self.x11_control("--set-wine-style", xid, "0x16ce0000")
        self.x11_control("--move", xid, 300, 1400, 960, 508)
        time.sleep(0.35)
        self.assertEqual(self.vela.state()["focused"], first)
        self.wait_wm_state(xid, "withdrawn", "the game stays withdrawn after switching windows")

    def test_wine_withdrawal_respects_desktop_round_trip(self):
        # A pinned window keeps keyboard focus across both switches. By the
        # time the game moves, even the current desktop looks unchanged.
        pinned = self.vela.open_window()
        self.vela.command(f"window {pinned} sticky")
        self.vela.command("workspace new")
        self.vela.wait_for(lambda s: s.window(pinned)["sticky"] and s["workspaces"] == 2 and s["workspace"] == 0,
                           what="a window pinned to both desktops")
        for attempt in range(3):
            game, xid = self.open_x11_xid(f"game-{attempt}", "--wine-style", "0x96000000",
                                         "--start-fullscreen", 640, 480)
            self.vela.wait_for(lambda s: s["focused"] == game and s.window(game)["fullscreen"],
                               what="foreground fullscreen game")
            started = time.monotonic()
            self.x11_control("--map", xid, "off")
            self.vela.wait_for(lambda s: not s.has(game) and s["focused"] == pinned, interval=0.005,
                               what="automatic refocus on withdrawal")
            for desktop in (1, 0):
                self.vela.command(f"workspace switch {desktop}")
                state = self.vela.wait_for(lambda s: s["workspace"] == desktop, interval=0.005,
                                           what=f"desktop {desktop} selected")
                self.assertEqual(state["focused"], pinned)
            self.x11_control("--move", xid, 300, 1400, 960, 508)
            self.vela.wait_for(lambda _: self.x11_geometry(xid) == (300, 1400, 960, 508),
                               read_state=False, interval=0.005, what="the game configured offscreen")
            self.x11_control("--set-wine-style", xid, "0x16ce0000")
            elapsed = time.monotonic() - started
            time.sleep(0.35)  # outlast the recovery timer
            state = self.vela.state()
            self.assertEqual(state["focused"], pinned)
            self.assertEqual([w["id"] for w in state.windows], [pinned])
            self.wait_wm_state(xid, "withdrawn", "the game stays withdrawn after switching desktops")
            # Retry only a slow setup. Leave time for the XWM to process the
            # style before its 250 ms deadline so expiry cannot mask a bug.
            if elapsed < 0.2:
                return
        self.fail("the desktop switches and style change took too long to test recovery")

    def test_wine_popup_to_decorated_restores_fullscreen(self):
        # Wine can toggle a Windows fullscreen popup into a normal decorated
        # window without sending an EWMH fullscreen request or X11 resize.
        path = os.path.join(self.vela.directory, "wine-xid")
        view_id = self.open_x11("--id-file", path, "--wine-style", "0x96000000", 300, 200)
        with open(path, encoding="ascii") as xids:
            xid = xids.read().strip()
        self.x11_control("--fullscreen", xid, "on")
        self.vela.wait_for(lambda state: state.window(view_id)["fullscreen"], what="fullscreen popup")
        self.assert_x11_geometry_matches(view_id, xid)

        self.x11_control("--set-wine-style", xid, "0x16cf0000")
        self.vela.wait_for(lambda state: not state.window(view_id)["fullscreen"],
                           what="Wine changed popup to decorated window")
        self.assertLess(self.vela.state().window(view_id)["w"], self.vela.state().output["w"])
        self.assert_x11_geometry_matches(view_id, xid)

        self.x11_control("--set-wine-style", xid, "0x96000000")
        self.vela.wait_for(lambda state: state.window(view_id)["fullscreen"],
                           what="Wine changed decorated window to fullscreen popup")
        # Regression: previously the fullscreen buffer was configured at the
        # OLD centered windowed coordinates while the scene node moved to 0,0.
        self.assert_x11_geometry_matches(view_id, xid)

    def test_managed_x11_maximize_and_restore_sync_native_position(self):
        path = os.path.join(self.vela.directory, "maximize-xid")
        view_id = self.open_x11("--id-file", path, 400, 320)
        with open(path, encoding="ascii") as xids:
            xid = xids.read().strip()
        self.vela.keys("super+Up")
        self.vela.wait_for(lambda state: state.window(view_id)["maximized"], what="maximized X11 window")
        self.assert_x11_geometry_matches(view_id, xid)
        self.vela.keys("super+Down")
        self.vela.wait_for(lambda state: not state.window(view_id)["maximized"], what="restored X11 window")
        self.assert_x11_geometry_matches(view_id, xid)

    def test_move_and_resize_end_after_the_first_button_is_already_up(self):
        for mode, field in (("move", "x"), ("resize", "w")):
            with self.subTest(mode=mode):
                clicks = os.path.join(self.vela.directory, f"{mode}-clicks")
                view, xid = self.open_x11_xid(f"drag-{mode}", "--clicks", clicks, 500, 400)
                frame = self.vela.state().window(view)
                x, y = frame["x"] + frame["w"] // 2, frame["y"] + frame["h"] // 2
                with self.vela.input_session() as send:
                    # The seat still names middle as the first button when
                    # the client's asynchronous request reaches the XWM.
                    send("move", x, y, "down", "middle", "down", "left", "up", "middle")
                    self.x11_control(f"--drag-{mode}", xid, x, y)
                    send("sleep", 100, "rel", 30, 0)
                    self.vela.wait_for(lambda s: s.window(view)[field] == frame[field] + 30, what="the drag started")
                    send("up", "left", "rel", 60, 0)
                self.vela.wait_for_client_log(clicks, lambda text: len(text.splitlines()) == 4,
                                              "both X11 presses and both releases")
                x, _, width, _ = self.vela.wait_still(view)
                self.assertEqual(x if field == "x" else width, frame[field] + 30)

    def assert_fullscreen_remains(self, view_id, expected):
        # A single immediate state read can predate the asynchronous XWM
        # PropertyNotify. Observe the state across multiple compositor ticks.
        for _ in range(15):
            self.assertEqual(self.vela.state().window(view_id)["fullscreen"], expected)
            time.sleep(0.03)

    def test_wine_redundant_fullscreen_off_does_not_disarm_return(self):
        game, xid = self.open_x11_xid("game", "--wine-style", "0x96000000", "--start-fullscreen", 640, 480)
        fullscreen = self.x11_geometry(xid)
        self.assertTrue(self.vela.state().window(game)["fullscreen"])
        self.x11_control("--decorations", xid, "off")
        for x in (300, 320):
            self.x11_control("--decorations", xid, "on")
            self.x11_control("--set-wine-style", xid, "0x16ce0000")
            self.vela.wait_for(lambda s: not s.window(game)["fullscreen"], what="automatic Wine exit")
            # Proton waits for a new _NET_WM_STATE write after its own
            # request before it sends the windowed ConfigureRequest.
            self.x11_control("--wait-fullscreen", xid, "off")
            self.x11_control("--move", xid, x, 200, 960, 508)
            self.vela.wait_for(lambda s: s.window(game)["x"] == x, what="Wine's new position")
            self.assertEqual(self.vela.wait_still(game), (x, 168, 960, 540))
            self.assertEqual(self.x11_geometry(xid), (x, 200, 960, 508))
            self.assertEqual(self.vela.state()["focused"], game)
            self.wait_wm_state(xid, "normal", "the game still mapped")
            self.assertEqual(self.vela.pixels().at(x + 480, 450), ORANGE)

            self.x11_control("--decorations", xid, "off")
            self.x11_control("--set-wine-style", xid, "0x96000000")
            self.vela.wait_for(lambda s: s.window(game)["fullscreen"] and self.x11_geometry(xid) == fullscreen,
                               what="redundant EWMH off preserves Wine fullscreen return")
            self.x11_control("--wait-fullscreen", xid, "on")

    def test_wine_fullscreen_restores_client_across_title_changes(self):
        # Without a ConfigureRequest, Vela alone must preserve the client
        # rectangle. At 125% a 507-pixel height is 405.6 logical units.
        game, xid = self.open_x11_xid("game", "--wine-style", "0x96000000", 960, 507)
        original = self.x11_geometry(xid)
        self.assertEqual(original[2:], (960, 507))
        frame = self.vela.wait_still(game)
        for cycle, title_on_exit in enumerate((True, False, True)):
            if title_on_exit:
                self.x11_control("--decorations", xid, "off")
                self.vela.wait_for(lambda s: s.window(game)["h"] == frame[3] - 32, what="title removed")
            if cycle == 0:
                self.x11_control("--fullscreen", xid, "on")
            else:
                self.x11_control("--set-wine-style", xid, "0x96000000")
            self.vela.wait_for(lambda s: s.window(game)["fullscreen"], what="Wine fullscreen popup")
            self.x11_control("--decorations", xid, "on" if title_on_exit else "off")
            self.x11_control("--set-wine-style", xid, "0x16ce0000")
            self.vela.wait_for(lambda s: not s.window(game)["fullscreen"], what="automatic Wine exit")
            if not title_on_exit:
                self.x11_control("--decorations", xid, "on")
            self.assertEqual(self.vela.wait_still(game), frame)
            self.assertEqual(self.x11_geometry(xid), original)

    def test_wine_intermediate_style_does_not_disarm_return(self):
        # Between WS_OVERLAPPEDWINDOW and WS_POPUP Wine may publish a style
        # which is neither decorated nor popup.
        path = os.path.join(self.vela.directory, "wine-xid")
        view_id = self.open_x11("--id-file", path, "--wine-style", "0x96000000", 300, 200)
        with open(path, encoding="ascii") as xids:
            xid = xids.read().strip()
        self.x11_control("--fullscreen", xid, "on")
        self.vela.wait_for(lambda s: s.window(view_id)["fullscreen"], what="fullscreen popup")
        self.x11_control("--set-wine-style", xid, "0x16cf0000")
        self.vela.wait_for(lambda s: not s.window(view_id)["fullscreen"], what="windowed state")
        self.x11_control("--set-wine-style", xid, "0x16000000")
        self.assert_fullscreen_remains(view_id, False)
        self.x11_control("--set-wine-style", xid, "0x96000000")
        self.vela.wait_for(lambda s: s.window(view_id)["fullscreen"],
                           what="Wine popup return after intermediate style")

    def test_wine_initial_fullscreen_size_restores_to_window(self):
        path = os.path.join(self.vela.directory, "wine-xid")
        output = self.vela.state().output
        view_id = self.open_x11("--id-file", path, "--wine-style", "0x96000000",
                                "--start-fullscreen", output["w"], output["h"])
        with open(path, encoding="ascii") as xids:
            xid = xids.read().strip()
        self.vela.wait_for(lambda state: state.window(view_id)["fullscreen"],
                           what="window launched in fullscreen")
        self.x11_control("--set-wine-style", xid, "0x16cf0000")
        state = self.vela.wait_for(lambda s: not s.window(view_id)["fullscreen"],
                                   what="fullscreen game became a window")
        self.assertLess(state.window(view_id)["w"], output["w"])
        self.assertLess(state.window(view_id)["h"], output["h"])

    def test_wine_popup_is_not_automatically_fullscreen(self):
        path = os.path.join(self.vela.directory, "wine-xid")
        view_id = self.open_x11("--id-file", path, "--wine-style", "0x16cf0000", 300, 200)
        with open(path, encoding="ascii") as xids:
            xid = xids.read().strip()
        self.x11_control("--set-wine-style", xid, "0x96000000")
        self.assert_fullscreen_remains(view_id, False)

    def test_wine_manual_fullscreen_override_clears_restore_hint(self):
        path = os.path.join(self.vela.directory, "wine-xid")
        view_id = self.open_x11("--id-file", path, "--wine-style", "0x96000000", 300, 200)
        with open(path, encoding="ascii") as xids:
            xid = xids.read().strip()
        self.x11_control("--fullscreen", xid, "on")
        self.vela.wait_for(lambda s: s.window(view_id)["fullscreen"], what="fullscreen Wine window")
        self.x11_control("--set-wine-style", xid, "0x16cf0000")
        self.vela.wait_for(lambda s: not s.window(view_id)["fullscreen"],
                           what="Wine-driven fullscreen exit")

        # A later explicit fullscreen on/off must disarm the old Wine hint.
        self.x11_control("--fullscreen", xid, "on")
        self.vela.wait_for(lambda s: s.window(view_id)["fullscreen"], what="manual fullscreen on")
        self.x11_control("--fullscreen", xid, "off")
        self.vela.wait_for(lambda s: not s.window(view_id)["fullscreen"], what="manual fullscreen off")
        self.x11_control("--set-wine-style", xid, "0x96000000")
        self.assert_fullscreen_remains(view_id, False)

    def test_wine_deleted_style_invalidates_transition(self):
        path = os.path.join(self.vela.directory, "wine-xid")
        view_id = self.open_x11("--id-file", path, "--wine-style", "0x96000000", 300, 200)
        with open(path, encoding="ascii") as xids:
            xid = xids.read().strip()
        self.x11_control("--delete-wine-style", xid)
        # Do not infer a transition from a missing/unknown previous style.
        self.assert_fullscreen_remains(view_id, False)
        self.x11_control("--set-wine-style", xid, "0x16cf0000")
        self.assert_fullscreen_remains(view_id, False)

    def test_wine_non_popup_changes_do_not_override_fullscreen(self):
        path = os.path.join(self.vela.directory, "wine-xid")
        view_id = self.open_x11("--id-file", path, "--wine-style", "0x16cf0000", 300, 200)
        with open(path, encoding="ascii") as xids:
            xid = xids.read().strip()
        self.x11_control("--fullscreen", xid, "on")
        self.vela.wait_for(lambda state: state.window(view_id)["fullscreen"], what="fullscreen window")
        # Changing unrelated style bits must not cancel fullscreen.
        self.x11_control("--set-wine-style", xid, "0x16cf0008")
        self.assert_fullscreen_remains(view_id, True)

    def test_wine_backdrop_stays_below_the_fullscreen_game(self):
        """Wine puts a black screen-sized window under a fullscreen game:
        override-redirect first, then managed, fullscreen, skip-taskbar and
        (after mapping) below. It must neither cover the game nor take its
        keyboard, and Alt+Tab goes back to the game, not to it."""
        self.vela.clients.append(subprocess.Popen(
            [tool("vela-x11"), "--wine-backdrop", "300", "200"], env=self.env))
        state = self.vela.wait_for(lambda s: len(s.windows) == 2 and all(w["fullscreen"] for w in s.windows),
                                   timeout=15, what="the game and its backdrop, both managed and fullscreen")
        game = next(w["id"] for w in state.windows if w["title"] == "vela-x11")
        time.sleep(0.5)
        state = self.vela.wait_for(lambda s: s["focused"] == game, what="the game keeps the keyboard")
        out = state.output
        for point in ((out["w"] // 2, out["h"] // 2), (5, 5), (out["w"] - 5, out["h"] - 5)):
            self.vela.wait_for(lambda s: self.vela.pixels().at(*point) == ORANGE,
                               what=f"the game is drawn at {point}")
        other = self.vela.open_window(300, 200)
        self.vela.wait_for(lambda s: s["focused"] == other, what="the other window has focus")
        self.vela.keys("alt+Tab")
        self.vela.wait_for(lambda s: s["focused"] == game, what="back to the game, not to its backdrop")
        time.sleep(0.4)
        self.assertEqual(self.vela.pixels().at(out["w"] // 2, out["h"] // 2), ORANGE)

    def test_wine_below_backdrop_stays_under_game_when_demoted(self):
        """A mapped BELOW backdrop must remain behind fullscreen when it
        switches back to override-redirect, then to managed again."""
        path = os.path.join(self.vela.directory, "backdrop-xid")
        self.vela.clients.append(subprocess.Popen(
            [tool("vela-x11"), "--wine-backdrop", "--backdrop-id-file", path, "300", "200"], env=self.env))
        state = self.vela.wait_for(
            lambda s: len(s.windows) == 2 and all(w["fullscreen"] for w in s.windows)
            and any(w["below"] for w in s.windows),
            timeout=15, what="fullscreen game and BELOW backdrop")
        game = next(w["id"] for w in state.windows if w["title"] == "vela-x11")
        out = state.output
        points = ((out["w"] // 2, out["h"] // 2), (5, 5), (out["w"] - 5, out["h"] - 5))
        def game_visible(state):
            if state["focused"] != game:
                return False
            image = self.vela.pixels()
            return all(image.at(*point) == ORANGE for point in points)

        self.vela.wait_for(game_visible, what="game initially visible over managed backdrop")
        with open(path, encoding="ascii") as ids:
            backdrop = ids.read().strip()

        frame = self.vela.state().output["frames"]
        self.x11_control("--override-redirect", backdrop, "on")
        self.vela.wait_for(lambda s: len(s.windows) == 1 and s.has(game),
                           what="mapped BELOW backdrop became unmanaged")
        # The backdrop is completely covered by the game. Changing its X11
        # management mode need not damage any visible pixel, so the compositor
        # may correctly stay idle. Request a real repaint with cursor damage
        # before asserting the resulting composition instead of requiring an
        # unsolicited frame for an invisible scene change.
        self.vela.input("move", out["w"] // 3, out["h"] // 3)
        self.vela.wait_for(lambda s: s.output["frames"] > frame,
                           what="frame after cursor damage following backdrop demotion")
        self.assertTrue(all(self.vela.pixels().at(*point) == ORANGE for point in points))
        self.assertEqual(self.vela.state()["focused"], game)

        self.x11_control("--override-redirect", backdrop, "off")
        self.vela.wait_for(lambda s: len(s.windows) == 2 and any(
            w["below"] for w in s.windows if w["id"] != game),
            what="backdrop became managed and retained BELOW")
        self.vela.wait_for(game_visible,
                           what="game remains visible after backdrop promotion")

    def test_x11_override_redirect_switches_kind_without_unmapping(self):
        """An already mapped X11 surface can become unmanaged and managed
        again without a new Wayland buffer or an X11 unmap/map cycle."""
        path = os.path.join(self.vela.directory, "override-redirect-xid")
        original = self.open_x11("--id-file", path, 300, 200)
        with open(path, encoding="ascii") as xids:
            xid = xids.read().strip()

        position = self.vela.state().window(original)
        point = (position["x"] + 150, position["y"] + position["h"] - 60)
        self.assertEqual(self.vela.pixels().at(*point), ORANGE)

        # The test helper changes the X11 attribute and issues a genuine
        # ConfigureWindow: ChangeWindowAttributes alone has no XWM event.
        # No X11 unmap/map occurs; the existing Wayland surface must survive.
        self.x11_control("--override-redirect", xid, "on")
        self.vela.wait_for(lambda s: not s.has(original),
                           what="mapped X11 window became an unmanaged surface")
        # It is still the same live X11 surface, with its old pixels.
        self.vela.wait_for(lambda s: self.vela.pixels().at(*point) == ORANGE,
                           what="the unmanaged surface is visible without a remap")

        self.x11_control("--override-redirect", xid, "off")
        state = self.vela.wait_for(lambda s: any(
            w["app"] == "vela.x11" for w in s.windows),
            what="unmanaged X11 surface became a managed view")
        restored = next(w["id"] for w in state.windows if w["app"] == "vela.x11")
        self.vela.wait_for(lambda s: s["focused"] == restored,
                           what="promoted X11 surface receives focus")
        self.vela.wait_still(restored)
        new_pos = self.vela.state().window(restored)
        new_point = (new_pos["x"] + 150, new_pos["y"] + new_pos["h"] - 60)
        self.assertEqual(self.vela.pixels().at(*new_point), ORANGE)

    def test_below_state_changes_after_mapping(self):
        """A newly BELOW window stops taking focus and Alt+Tab can return
        to it after BELOW is removed; SKIP_TASKBAR updates do not unmap it."""
        first = self.open_x11(320, 240)
        path = os.path.join(self.vela.directory, "below-xid")
        second = self.open_x11("--id-file", path, 300, 200)
        with open(path, encoding="ascii") as xids:
            xid = xids.read().strip()
        self.vela.wait_for(lambda s: s["focused"] == second,
                           what="second X11 window initially receives focus")

        self.x11_control("--state", xid, "skip-taskbar", "on")
        self.x11_control("--state", xid, "below", "on")
        self.vela.wait_for(lambda s: s["focused"] == first,
                           what="BELOW view yields keyboard focus")
        self.assertTrue(self.vela.state().window(second)["below"])

        self.x11_control("--state", xid, "below", "off")
        self.x11_control("--state", xid, "skip-taskbar", "off")
        self.vela.wait_for(lambda s: not s.window(second)["below"],
                           what="compositor has applied removal of BELOW")
        self.vela.keys("alt+Tab")
        self.vela.wait_for(lambda s: s["focused"] == second,
                           what="view is selectable again when BELOW is cleared")

    def test_menu_stays_where_the_app_puts_it(self):
        self.open_x11("--menu", "100,120", 300, 200)
        time.sleep(0.4)
        image = self.vela.pixels()
        self.assertEqual(image.at(160, 160), GREEN)
        self.assertEqual(image.at(105, 125), GREEN)
        self.assertNotEqual(image.at(95, 160), GREEN)

    def test_flipped_frame_without_damage_is_shown(self):
        # Xwayland flips a presented pixmap as the window's new buffer and
        # damages only the update region, here empty: the new frame is shown.
        if not os.path.exists(tool("vela-x11-present")):
            self.skipTest("vela-x11-present not built (needs xcb-present, xcb-xfixes)")
        app = subprocess.Popen([tool("vela-x11-present"), "400", "300"], env=self.env,
                               stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        self.vela.clients.append(app)
        self.addCleanup(app.stdout.close)
        self.addCleanup(app.stdin.close)

        def status():
            # Read a complete line under one deadline. select() followed by
            # TextIOWrapper.readline() can still block on a partial line.
            deadline = time.monotonic() + 15
            fd = app.stdout.fileno()
            os.set_blocking(fd, False)
            line = bytearray()
            failure = "timed out"
            while len(line) < 80 and not line.endswith(b"\n"):
                remaining = deadline - time.monotonic()
                if remaining <= 0 or not select.select([fd], [], [], remaining)[0]:
                    break
                try:
                    chunk = os.read(fd, 1)
                except BlockingIOError:
                    continue
                if not chunk:
                    failure = "closed stdout"
                    break
                line.extend(chunk)
            if not line.endswith(b"\n"):
                if len(line) >= 80:
                    failure = "status too long"
                if app.poll() is None:
                    app.kill()
                app.wait(timeout=5)
                self.fail(f"vela-x11-present {failure} before completing status "
                          f"({bytes(line)!r}; exit={app.returncode})")
            return line.decode("ascii", errors="replace").split()

        first = status()
        # XCB Present completion modes: 0 = COPY, 1 = FLIP, 3 = SUBOPTIMAL_COPY.
        # Skipping on EOF, an XCB error (-1), or an unknown mode hides regressions.
        if first in (["orange", "0"], ["orange", "3"]):
            self.skipTest("Xwayland copies instead of flipping (no glamor)")
        self.assertEqual(first, ["orange", "1"], "Unexpected Present completion status")
        w = self.vela.wait_for(lambda s: s.windows, what="the X11 window").windows[0]
        point = (w["x"] + w["w"] // 2, w["y"] + w["h"] - 60)
        self.vela.wait_for(lambda _: self.vela.pixels().at(*point) == ORANGE, read_state=False,
                           what="the first frame")
        app.stdin.write("next\n")
        app.stdin.flush()
        self.assertEqual(status(), ["green", "1"])
        self.vela.wait_for(lambda _: self.vela.pixels().at(*point) == GREEN, read_state=False,
                           what="the frame flipped without damage")

        def assert_paced(how):
            waits = []
            for _ in range(5):
                app.stdin.write("next\n")
                app.stdin.flush()
                kind, ms = status()
                self.assertEqual(kind, "frame")
                waits.append(int(ms))
            self.assertLess(max(waits), 500, f"frame waits while {how}: {waits} ms")

        # Hidden, its frames still complete at a low pace: with no frame
        # callback Xwayland waits a second for each, and a game still
        # running (a splash video) stalls, its music repeating (issue #383).
        self.vela.command(f"window {w['id']} minimize")
        self.vela.wait_for(lambda s: s.window(w["id"])["minimized"], what="minimized")
        assert_paced("minimized")
        self.vela.command(f"window {w['id']} activate")
        self.vela.wait_for(lambda s: s["focused"] == w["id"] and not s.window(w["id"])["minimized"], what="restored")
        cover = self.open_x11("--start-fullscreen", 300, 200)
        self.vela.wait_for(lambda s: s["focused"] == cover and s.window(cover)["fullscreen"], what="covered")
        assert_paced("covered")
        self.vela.command("workspace new switch")
        self.vela.wait_for(lambda s: s["workspace"] == 1, what="another desktop")
        assert_paced("on another desktop")

    # Minimized state (issue #383). Wine asks for IconicState when a game
    # loses focus and ignores WM_TAKE_FOCUS until WM_STATE answers, so every
    # minimize and restore must reach the X11 properties.

    def open_x11_xid(self, name, *args):
        path = os.path.join(self.vela.directory, f"{name}-xid")
        view_id = self.open_x11("--id-file", path, *args)
        with open(path, encoding="ascii") as xid_file:
            return view_id, xid_file.read().strip()

    def wait_wm_state(self, xid, expected, what):
        # WM_STATE and _NET_WM_STATE_HIDDEN together, as "iconic hidden".
        self.vela.wait_for(lambda _: subprocess.check_output(
            [tool("vela-x11"), "--wm-state", xid], env=self.env, text=True, timeout=5).strip() == expected,
            read_state=False, what=what)

    def test_minimized_state_reaches_x11(self):
        for fullscreen in (False, True):
            with self.subTest(fullscreen=fullscreen):
                extra = ("--start-fullscreen",) if fullscreen else ()
                view_id, xid = self.open_x11_xid(f"minimize-{fullscreen}", *extra, 300, 200)
                self.vela.wait_for(lambda s: s["focused"] == view_id
                                   and s.window(view_id)["fullscreen"] == fullscreen, what="the X11 window")
                self.wait_wm_state(xid, "normal", "WM_STATE Normal once mapped")

                # The app asks, as Wine does for a game losing focus: even a
                # fullscreen window is minimized, like on any desktop, and
                # the request gets its WM_STATE answer (--iconify checks it).
                self.x11_control("--iconify", xid)
                self.vela.wait_for(lambda s: s.window(view_id)["minimized"], what="minimized by the app")
                self.wait_wm_state(xid, "iconic hidden", "Iconic after the app's request")
                # Asked again while already minimized: still answered.
                self.x11_control("--iconify", xid)
                self.vela.command(f"window {view_id} activate")
                self.vela.wait_for(lambda s: s["focused"] == view_id and not s.window(view_id)["minimized"],
                                   what="restored")
                self.wait_wm_state(xid, "normal", "Normal after the restore")

                # Minimized by the user (taskbar, Super+Down, Task View).
                self.vela.command(f"window {view_id} minimize")
                self.vela.wait_for(lambda s: s.window(view_id)["minimized"], what="minimized by the user")
                self.wait_wm_state(xid, "iconic hidden", "Iconic after the user's minimize")
                self.vela.command(f"window {view_id} activate")
                self.vela.wait_for(lambda s: not s.window(view_id)["minimized"], what="restored by the user")
                self.wait_wm_state(xid, "normal", "Normal after the user's restore")

                self.vela.command(f"window {view_id} close")
                self.vela.wait_for(lambda s: not s.has(view_id), what="closed")

    def start_desktop_slide(self):
        path = self.vela.config_path()
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w", encoding="utf-8") as config:
            config.write("animation-duration=300\n")
        self.vela.command("reload-config")
        self.vela.command("workspace new switch")
        self.vela.wait_for(lambda s: s["workspace"] == 1, what="the next desktop")

    def finish_desktop_slide(self):
        retired = re.compile(r"animation: desktop #\d+ retired")
        self.assertNotRegex(self.vela.log_text(), retired)
        self.vela.wait_for(lambda _: retired.search(self.vela.log_text()), read_state=False,
                           what="the outgoing desktop retired")

    def test_late_fullscreen_during_desktop_slide(self):
        clicks = os.path.join(self.vela.directory, "outgoing-clicks")
        window, xid = self.open_x11_xid("slide", "--clicks", clicks, 600, 400)
        self.start_desktop_slide()
        self.x11_control("--fullscreen", xid, "on")
        self.vela.wait_for(lambda s: s.window(window)["fullscreen"], what="the late fullscreen request")
        self.vela.input("move", 960, 540, "click")
        self.finish_desktop_slide()
        self.assertEqual(os.path.getsize(clicks), 0)
        self.assertEqual(self.vela.state()["workspace"], 1)

    def test_remap_during_desktop_slide(self):
        window, xid = self.open_x11_xid("slide", 600, 400)
        self.start_desktop_slide()
        self.x11_control("--map", xid, "off")
        self.vela.wait_for(lambda s: not s.has(window), what="withdrawn during the slide")
        self.finish_desktop_slide()
        self.x11_control("--map", xid, "on")
        window = self.vela.wait_for(lambda s: s.windows, what="the remapped X11 window").windows[0]["id"]
        x, y, _, _ = self.vela.wait_still(window)
        other = self.vela.open_window(100, 100)
        self.vela.wait_for(lambda s: s["focused"] == other, what="focus on the smaller window")
        point = x + 90, y + 110
        self.vela.wait_for(lambda _: self.vela.pixels().at(*point) == ORANGE, read_state=False,
                           what="the remapped window visible outside the smaller one")
        self.vela.input("move", *point, "click")
        self.vela.wait_for(lambda s: s["focused"] == window, what="a click reaches the remapped window")

    def test_remapped_window_is_not_iconic(self):
        # wlroots keeps the minimized flag across an unmap: a window
        # minimized, withdrawn and shown again must not stay Iconic while
        # Vela shows it.
        view_id, xid = self.open_x11_xid("remap", 300, 200)
        self.x11_control("--iconify", xid)
        self.vela.wait_for(lambda s: s.window(view_id)["minimized"], what="minimized")
        self.x11_control("--map", xid, "off")
        self.vela.wait_for(lambda s: not s.has(view_id), what="withdrawn")
        self.wait_wm_state(xid, "withdrawn", "WM_STATE Withdrawn")
        self.x11_control("--map", xid, "on")
        self.vela.wait_for(lambda s: any(w["title"] == "vela-x11" and not w["minimized"] for w in s.windows),
                           what="shown again")
        self.wait_wm_state(xid, "normal", "Normal once shown again")

    def test_remapped_fullscreen_game_resets_native_position(self):
        # A withdrawn client can move its X window before mapping it again.
        # The last configure sent while mapped no longer describes it.
        view_id, xid = self.open_x11_xid("remap-move", "--start-fullscreen", 640, 480)
        self.vela.wait_for(lambda s: s.window(view_id)["fullscreen"], what="the fullscreen game")
        self.assertEqual(self.x11_geometry(xid), (0, 0, 1920, 1080))
        self.x11_control("--map", xid, "off")
        self.vela.wait_for(lambda s: not s.has(view_id), what="withdrawn")
        self.x11_control("--move", xid, 100, 50)
        self.vela.wait_for(lambda _: self.x11_geometry(xid)[:2] == (100, 50), read_state=False,
                           what="X11 move while withdrawn")
        self.x11_control("--initial-fullscreen", xid)
        self.x11_control("--map", xid, "on")
        self.vela.wait_for(lambda s: any(w["fullscreen"] for w in s.windows), what="fullscreen again")
        self.vela.wait_for(lambda _: self.x11_geometry(xid) == (0, 0, 1920, 1080), read_state=False,
                           what="the remapped game at the output origin")

    def test_remap_after_minimize_keeps_initial_fullscreen(self):
        # Clearing the stale minimized flag while withdrawn rewrites
        # _NET_WM_STATE: the initial state the client set before mapping
        # again must still be read first.
        view_id, xid = self.open_x11_xid("remap-fullscreen", 300, 200)
        self.x11_control("--iconify", xid)
        self.vela.wait_for(lambda s: s.window(view_id)["minimized"], what="minimized")
        self.x11_control("--map", xid, "off")
        self.vela.wait_for(lambda s: not s.has(view_id), what="withdrawn")
        self.x11_control("--initial-fullscreen", xid)
        self.x11_control("--map", xid, "on")
        self.vela.wait_for(lambda s: any(w["title"] == "vela-x11" and w["fullscreen"] and not w["minimized"]
                                         for w in s.windows), what="shown again in fullscreen")

    def restore_fullscreen_game(self):
        view_id, xid = self.open_x11_xid("stale", "--start-fullscreen", 300, 200)
        self.vela.wait_for(lambda s: s["focused"] == view_id and s.window(view_id)["fullscreen"], what="the game")
        self.x11_control("--iconify", xid)
        self.vela.wait_for(lambda s: s.window(view_id)["minimized"], what="minimized as it lost focus")
        # Before the command: Vela's window for stale requests starts when it
        # restores, so the time waited for the state counts too.
        restored = time.monotonic()
        self.vela.command(f"window {view_id} activate")
        self.vela.wait_for(lambda s: s["focused"] == view_id and not s.window(view_id)["minimized"]
                           and s.window(view_id)["fullscreen"], what="restored in fullscreen", interval=0.01)
        return view_id, xid, restored

    def test_stale_minimize_right_after_restore_is_refused(self):
        # Wine restores asynchronously: a game that moves its window as it
        # is activated (a D3D mode switch) makes Wine send back the Iconic
        # state it still has. Honored, it minimized the game just restored,
        # on every taskbar click or Alt+Tab (issue #383).
        view_id, xid, restored = self.restore_fullscreen_game()
        # --iconify fails unless WM_STATE answers it: refused, it still is.
        self.x11_control("--iconify", xid)
        if time.monotonic() - restored > 0.8:
            self.skipTest("the request came too late after the restore to test it")
        self.wait_wm_state(xid, "normal", "Normal: the stale request refused")
        state = self.vela.state()
        self.assertFalse(state.window(view_id)["minimized"])
        self.assertEqual(state["focused"], view_id)
        # Later, the focused app's own minimize is honored again.
        time.sleep(1.2)
        self.x11_control("--iconify", xid)
        self.vela.wait_for(lambda s: s.window(view_id)["minimized"], what="minimized by the app later")

    def test_minimize_after_leaving_fullscreen_right_after_restore(self):
        view_id, xid, restored = self.restore_fullscreen_game()
        self.x11_control("--fullscreen", xid, "off")
        self.vela.wait_for(lambda s: s["focused"] == view_id and not s.window(view_id)["fullscreen"],
                           what="focused window after fullscreen exit", interval=0.01)
        self.x11_control("--iconify", xid)
        if time.monotonic() - restored > 0.8:
            self.skipTest("the request came too late after the restore to test it")
        self.wait_wm_state(xid, "iconic hidden", "minimize honored after leaving fullscreen")

    def test_own_minimize_right_after_restore_is_honored(self):
        # Only a window restored in fullscreen gets the guard: a windowed
        # app's own minimize button works at once after a restore.
        view_id, xid = self.open_x11_xid("windowed", 300, 200)
        self.x11_control("--iconify", xid)
        self.vela.wait_for(lambda s: s.window(view_id)["minimized"], what="minimized")
        restored = time.monotonic()
        self.vela.command(f"window {view_id} activate")
        self.vela.wait_for(lambda s: s["focused"] == view_id and not s.window(view_id)["minimized"],
                           what="restored", interval=0.01)
        self.x11_control("--iconify", xid)
        if time.monotonic() - restored > 0.8:
            self.skipTest("the request came too late after the restore to test it")
        self.vela.wait_for(lambda s: s.window(view_id)["minimized"], what="its own minimize honored")

    def test_game_left_right_after_restore_minimizes(self):
        # A game Alt+Tab leaves right after its restore minimizes itself as
        # always: only the focused game's requests are stale.
        other = self.open_x11(300, 200)
        game, xid = self.open_x11_xid("left", "--start-fullscreen", 300, 200)
        self.vela.wait_for(lambda s: s["focused"] == game, what="the game")
        self.vela.command(f"window {other} activate")
        self.vela.wait_for(lambda s: s["focused"] == other, what="the other window")
        self.x11_control("--iconify", xid)
        self.vela.wait_for(lambda s: s.window(game)["minimized"], what="minimized as it lost focus")
        restored = time.monotonic()
        self.vela.command(f"window {game} activate")
        self.vela.wait_for(lambda s: s["focused"] == game and not s.window(game)["minimized"],
                           what="restored", interval=0.01)
        self.vela.command(f"window {other} activate")
        self.vela.wait_for(lambda s: s["focused"] == other, what="left again", interval=0.01)
        self.x11_control("--iconify", xid)
        if time.monotonic() - restored > 0.8:
            self.skipTest("the request came too late after the restore to test it")
        self.vela.wait_for(lambda s: s.window(game)["minimized"], what="minimized as it lost focus again")

    def test_app_minimized_in_background_keeps_its_alt_tab_place(self):
        # A game minimizes itself when Alt+Tab leaves it: one Alt+Tab must
        # bring it back, not the window used before it.
        older = self.open_x11(300, 200)
        other = self.open_x11(300, 200)
        game, xid = self.open_x11_xid("place", "--start-fullscreen", 300, 200)
        self.vela.wait_for(lambda s: s["focused"] == game, what="the game")
        self.vela.command(f"window {other} activate")
        self.vela.wait_for(lambda s: s["focused"] == other, what="the other window")
        self.x11_control("--iconify", xid)
        state = self.vela.wait_for(lambda s: s.window(game)["minimized"], what="minimized as it lost focus")
        self.assertEqual([w["id"] for w in state.windows], [other, game, older])
        self.vela.input("keydown", "alt", "key", "tab", "sleep", "100", "keyup", "alt")
        self.vela.wait_for(lambda s: s["focused"] == game and not s.window(game)["minimized"],
                           what="one Alt+Tab brings the game back")

    def test_window_minimized_in_background_goes_to_the_end(self):
        # A launcher hiding itself when its game starts isn't a game left by
        # Alt+Tab: it goes to the end, as with the user's own minimize.
        older = self.open_x11(300, 200)
        launcher, xid = self.open_x11_xid("launcher", 300, 200)
        game = self.open_x11("--start-fullscreen", 300, 200)
        self.vela.wait_for(lambda s: s["focused"] == game, what="the game")
        self.x11_control("--iconify", xid)
        state = self.vela.wait_for(lambda s: s.window(launcher)["minimized"], what="the launcher minimized")
        self.assertEqual([w["id"] for w in state.windows], [game, older, launcher])

    def test_withdrawn_window_leaves_no_ghost_titlebar(self):
        baseline = self.vela.pixels()
        view_id, xid = self.open_x11_xid("ghost", 400, 300)
        self.assertIsNotNone(self.vela.pixels().changed_bounds(baseline))
        self.x11_control("--map", xid, "off")
        self.vela.wait_for(lambda s: not s.has(view_id), what="withdrawn")
        self.vela.wait_for(lambda _: self.vela.pixels().changed_bounds(baseline) is None, read_state=False,
                           what="screen clear after X11 withdraw")

    def test_long_title_does_not_disconnect_window_list(self):
        view_id = self.open_x11("--title-len", "5000", "300", "200")
        state = self.vela.wait_for(lambda s: s.has(view_id), what="long-titled X11 window")
        self.assertLessEqual(len(state.window(view_id)["title"].encode("utf-8")), 1024)
        listing = subprocess.run([tool("vela-windows"), "list"], env=self.vela.client_env,
                                 capture_output=True, text=True, timeout=10)
        self.assertEqual(listing.returncode, 0, listing.stderr)
        self.assertIn("vela.x11", listing.stdout)
        self.assertNotIn("too big", self.vela.log_text())

    def test_destroying_parent_with_transients_is_clean(self):
        before = {w["id"] for w in self.vela.state().windows}
        proc = subprocess.Popen([tool("vela-x11"), "--transient-children", "2", "300", "200"], env=self.env)
        self.vela.clients.append(proc)
        self.vela.wait_for(lambda s: len({w["id"] for w in s.windows} - before) >= 3,
                           timeout=15, what="parent and two transient children")
        proc.terminate()
        proc.wait(timeout=5)
        self.vela.wait_for(lambda s: len({w["id"] for w in s.windows} - before) == 0,
                           what="parent and transients gone")

    def test_override_redirect_cannot_steal_keyboard_from_lock(self):
        with Session(lock_hold_ms=4000, env={"VELA_TESTLOCK_LOG_KEYBOARD": "1"}) as locked_vela, \
                locked_vela.input_session() as send:
            if "Xwayland not available" in locked_vela.log_text():
                self.skipTest("Xwayland not available")
            display = locked_vela.wait_for_log("Xwayland on DISPLAY=",
                                               lambda line: line.split("DISPLAY=")[1].split()[0])
            locked_vela.command("lock")
            locked_vela.wait_for_log("vela-testlock: locked")
            locked_vela.wait_for_log("vela-testlock: keyboard-enter")
            x11_log = os.path.join(locked_vela.directory, "or-keys.log")
            with open(x11_log, "wb") as sink:
                locked_vela.clients.append(subprocess.Popen(
                    [tool("vela-x11"), "--override-redirect-only", "--log-keys", "160", "100"],
                    env=dict(locked_vela.client_env, DISPLAY=display), stderr=sink))
            locked_vela.wait_for_client_log(x11_log, lambda text: "vela-x11: mapped" in text,
                                            "X11 override-redirect window mapped")
            send("type", "pass", "sleep", "120")
            locked_vela.wait_for(lambda _: "keyboard-key 31 1" in locked_vela.log_text(), read_state=False,
                                 what="locker received keys despite X11 OR window")
            with open(x11_log, encoding="utf-8", errors="replace") as log_file:
                self.assertNotIn("vela-x11: key", log_file.read())


if __name__ == "__main__":
    unittest.main()
