# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Fullscreen visibility regressions: check pixels, not only keyboard focus."""

from contextlib import contextmanager
import os
import subprocess
import time
import unittest

from harness import Session, tool


def game(vela, x11=False):
    if x11:
        # Xwayland is a separate display: the Wayland-only harness environment
        # intentionally has no DISPLAY. Reuse the discovery used by test_x11.
        display = vela.wait_for_log("Xwayland on DISPLAY=",
                                    lambda line: line.split("DISPLAY=", 1)[1].split()[0])
        env = dict(vela.client_env, DISPLAY=display)
        command = [tool("vela-x11"), "--start-fullscreen", "640", "480"]
    else:
        env = None
        command = [tool("vela-pattern"), "--fullscreen-parent", "640", "480"]
    identifier = vela.open_window(command=command, env=env)
    vela.wait_for(lambda s: s.window(identifier)["fullscreen"] and s["focused"] == identifier,
                  what="fullscreen game focused")
    return identifier


def center(window):
    return int(window["x"] + window["w"] / 2), int(window["y"] + window["h"] / 2)


def layer_mapped(state, namespace):
    return any(item["namespace"] == namespace and item["mapped"] for item in state["layers"])


def panel(vela, kind, namespace, *args):
    proc = subprocess.Popen([tool("vela-panel"), kind, "--namespace", namespace, *args], env=vela.client_env)
    vela.clients.append(proc)
    vela.wait_for(lambda s: layer_mapped(s, namespace), what=f"{namespace} mapped")
    return proc


def wait_pixel_change(vela, x, y, baseline, timeout=0.45):
    # Start before waiting for shell IPC: the speculative preview lasts only
    # 500 ms, which may elapse while FakeShell's reader thread is scheduled.
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        pixel = vela.pixels().at(x, y)
        if pixel != baseline:
            return pixel
        time.sleep(0.01)
    raise AssertionError("the taskbar was never visible during Start preview")


class FullscreenStack(unittest.TestCase):
    def test_fractional_x11_fullscreen_stays_on_its_output(self):
        # 2560 native pixels at 150% occupy 1706 2/3 logical units, but
        # the next output starts at 1706. Check both shared edges.
        for width, height, x, y, edge in ((2560, 1440, 1706, 0, (0, 200)),
                                          (1440, 2560, 0, 1706, (200, 0))):
            with self.subTest(edge=edge), Session(size=f"{width}x{height}@60",
                                                  scale="HEADLESS-1=1.5,HEADLESS-2=1") as vela:
                vela.command("test-output add 1920x1080")
                vela.wait_for(lambda s: len(s["outputs"]) == 2, what="second output")
                vela.randr("--output", "HEADLESS-2", "--pos", f"{x},{y}")
                vela.input("move", x + 200, y + 300)
                panel(vela, "taskbar", "fullscreen-taskbar")
                vela.input("move", 500, 300)
                first = game(vela, x11=True)
                vela.input("move", x + 200, y + 300)
                second = game(vela)
                vela.wait_still(second)
                reference = vela.pixels(output=1)

                vela.command(f"window {first} activate")
                vela.wait_for(lambda s: s["focused"] == first, what="X11 game activated")
                self.assertEqual(vela.wait_still(first), (0, 0, width * 2 // 3, height * 2 // 3))
                # The last native pixel must still be drawn on the first
                # output. Neither it nor the taskbar may cover the second.
                self.assertEqual(vela.pixels().at(width - 1, height - 1), (255, 128, 0))
                current = vela.pixels(output=1)
                self.assertEqual(current.at(128, 1060), reference.at(128, 1060))
                self.assertEqual(current.at(*edge), reference.at(*edge))
                vela.input("move", x + edge[0], y + edge[1], "sleep", 80, "click")
                vela.wait_for(lambda s: s["focused"] == second, what="click on the shared edge")

    def test_new_app_is_visibly_above_fullscreen(self):
        with Session(size="1280x720@60") as vela:
            fullscreen = game(vela)
            before = vela.pixels()
            app = vela.open_window(320, 240)
            state = vela.wait_for(lambda s: s["focused"] == app, what="new app focused")
            x, y = center(state.window(app))
            self.assertTrue(state.window(fullscreen)["fullscreen"])
            self.assertNotEqual(vela.pixels().at(x, y), before.at(x, y))

    def test_alt_tab_shows_app_then_restores_fullscreen(self):
        with Session(size="1280x720@60") as vela:
            app = vela.open_window(320, 240)
            fullscreen = game(vela)
            x, y = center(vela.state().window(app))
            game_pixel = vela.pixels().at(x, y)
            vela.keys("alt+Tab")
            vela.wait_for(lambda s: s["focused"] == app, what="Alt+Tab to app")
            self.assertTrue(vela.state().window(fullscreen)["fullscreen"])
            self.assertNotEqual(vela.pixels().at(x, y), game_pixel)
            vela.keys("alt+Tab")
            vela.wait_for(lambda s: s["focused"] == fullscreen, what="Alt+Tab to game")
            self.assertEqual(vela.pixels().at(x, y), game_pixel)

    def test_covered_window_border_does_not_resize_under_game(self):
        # The game sits in the fullscreen layer, above the windows layer that
        # resize_border_at() walked: a drag on the invisible border of a window
        # under it must neither resize that window nor focus it. The arrows on
        # hover come from the same function; the state doesn't show the cursor.
        for x11 in (False, True):
            with self.subTest(x11=x11), Session(size="1280x720@60") as vela:
                window = vela.open_window(300, 200, decorated=True)
                before = vela.state().window(window)
                fullscreen = game(vela, x11=x11)
                grab_x, grab_y = before["x"] + before["w"] + 4, before["y"] + before["h"] // 2

                def drag():
                    vela.input("move", grab_x, grab_y, "sleep", "50", "down", "sleep", "50",
                               "move", grab_x + 50, grab_y, "sleep", "50", "move", grab_x + 100, grab_y,
                               "sleep", "100", "up")

                drag()
                time.sleep(0.2)
                state = vela.state()
                self.assertEqual(state.window(window)["w"], before["w"])
                self.assertEqual(state["focused"], fullscreen)
                self.assertTrue(state.window(fullscreen)["fullscreen"])
                # In front of the game again, the window has its border back.
                vela.keys("alt+Tab")
                vela.wait_for(lambda s: s["focused"] == window, what="Alt+Tab to the window")
                drag()
                vela.wait_for(lambda s: s.window(window)["w"] == before["w"] + 100, what="100 wider")

    def test_background_windows_stay_visible_when_game_loses_foreground(self):
        with Session(size="1280x720@60") as vela:
            first = vela.open_window(220, 180, decorated=True)
            w = vela.state().window(first)
            vela.input("move", w["x"] + 40, w["y"] + 35,
                       "keydown", "super", "down", "move", 190, 160,
                       "sleep", "100", "up", "keyup", "super")
            vela.wait_still(first)
            second = vela.open_window(220, 180)
            first_point = center(vela.state().window(first))
            second_point = center(vela.state().window(second))
            self.assertNotEqual(first_point, second_point)
            fullscreen = game(vela)
            baseline = vela.pixels()
            vela.keys("alt+Tab")
            state = vela.wait_for(lambda s: s["focused"] == second, what="second app focused")
            self.assertTrue(state.window(fullscreen)["fullscreen"])
            # A foreground app must not be the only one visible: other
            # already-open, nonoverlapping windows also sit above the game.
            self.assertNotEqual(vela.pixels().at(*first_point), baseline.at(*first_point))
            self.assertNotEqual(vela.pixels().at(*second_point), baseline.at(*second_point))

    def test_minimizing_unfocused_fullscreen_promotes_next_game(self):
        with Session(size="1280x720@60") as vela:
            vela.command("test-output add 1280x720")
            state = vela.wait_for(lambda s: len(s["outputs"]) == 2, what="two monitors")
            secondary = next(o for o in state["outputs"] if o["name"] == "HEADLESS-2")
            panel(vela, "taskbar", "fullscreen-taskbar")
            vela.input("move", 20, 20)
            first = game(vela)
            second = game(vela)
            x, y = 24, vela.state().output["h"] - 12
            immersive = vela.pixels().at(x, y)
            vela.input("move", secondary["x"] + 200, secondary["y"] + 200)
            other = vela.open_window(240, 150)
            vela.wait_for(lambda s: s["focused"] == other, what="secondary app focused")
            self.assertEqual(vela.pixels().at(x, y), immersive)
            # The global keyboard focus stays on output 2 while output 1's
            # frontmost fullscreen view is minimized through the window API.
            vela.command(f"window {second} minimize")
            vela.wait_for(lambda s: s.window(second)["minimized"],
                          what="nonfocused fullscreen minimized")
            time.sleep(0.4)  # let the minimizing snapshot animation retire
            self.assertTrue(vela.state().window(first)["fullscreen"])
            self.assertEqual(vela.state()["focused"], other)
            self.assertEqual(vela.pixels().at(x, y), immersive)

    def test_super_reveals_taskbar_before_start_surface_maps(self):
        # A fake shell deliberately ACKs the toggle but never maps Start:
        # the taskbar must be painted *before* Qt supplies a menu buffer.
        # If the shell never maps the menu, the game becomes immersive again.
        with Session(size="1280x720@60") as vela:
            panel(vela, "taskbar", "fullscreen-taskbar")
            fullscreen = game(vela)
            x, y = 24, vela.state().output["h"] - 12
            immersive = vela.pixels().at(x, y)

            # No reachable shell: do not leave the game exposed.
            vela.keys("super")
            self.assertEqual(vela.pixels().at(x, y), immersive)

            shell = vela.fake_shell()
            vela.keys("super")
            wait_pixel_change(vela, x, y, immersive)
            shell.wait_for("toggle-start")
            self.assertTrue(vela.state().window(fullscreen)["fullscreen"])

            # A shell failing to map must never strand the taskbar over a game.
            deadline = time.monotonic() + 2
            while time.monotonic() < deadline and vela.pixels().at(x, y) != immersive:
                time.sleep(0.05)
            self.assertEqual(vela.pixels().at(x, y), immersive)

            # Super chords (including shortcuts and Super+drag) must NOT flash
            # the taskbar; only a completed Super tap can request the preview.
            shell.clear()
            vela.keys("super+z")
            vela.state()  # compositor-side roundtrip before socket-reader barrier
            shell.barrier()
            self.assertEqual(shell.received("toggle-start"), [])
            self.assertEqual(vela.pixels().at(x, y), immersive)

    def test_two_super_taps_restore_fullscreen_without_waiting_for_timeout(self):
        with Session(size="1280x720@60") as vela:
            panel(vela, "taskbar", "fullscreen-taskbar")
            fullscreen = game(vela)
            x, y = 24, vela.state().output["h"] - 12
            immersive = vela.pixels().at(x, y)
            shell = vela.fake_shell()
            vela.keys("super")
            wait_pixel_change(vela, x, y, immersive)
            vela.keys("super")
            shell.barrier()
            self.assertEqual(len(shell.received("toggle-start")), 2)
            self.assertEqual(vela.pixels().at(x, y), immersive)
            self.assertTrue(vela.state().window(fullscreen)["fullscreen"])

    def test_clicking_fullscreen_game_after_start_restores_immersive_layer(self):
        with Session(size="1280x720@60") as vela:
            panel(vela, "taskbar", "fullscreen-taskbar")
            fullscreen = game(vela)
            x, y = 24, vela.state().output["h"] - 12
            before = vela.pixels()
            immersive = before.at(x, y)
            menu = panel(vela, "menu", "fullscreen-menu")
            try:
                vela.wait_for(lambda s: s["focusedLayer"] == "fullscreen-menu", what="menu focus")
                self.assertNotEqual(vela.pixels().at(x, y), immersive)
                at = 640, 720 - 48 - 100
                self.assertNotEqual(vela.pixels().at(*at), game_there := before.at(*at))
                vela.input("move", 10, 10, "down", "up")
                vela.wait_for(lambda s: s["focused"] == fullscreen and s["focusedLayer"] is None,
                              what="game regains focus after menu")
                self.assertEqual(vela.pixels().at(x, y), immersive)
                # A panel its client leaves open goes behind with the taskbar.
                self.assertEqual(vela.pixels().at(*at), game_there)
            finally:
                menu.terminate()
                menu.wait(timeout=3)

    def test_system_prompt_stays_visible_over_reactivated_fullscreen(self):
        with Session(size="1280x720@60") as vela:
            fullscreen = game(vela)
            program = vela.install_prompt()
            prompt = vela.open_window(command=[program, "--app-id", "pinentry", "280", "180"])
            x, y = center(vela.state().window(prompt))
            baseline = vela.pixels().at(x, y)
            vela.input("move", 10, 10, "down", "up")
            vela.wait_for(lambda s: s["focused"] == fullscreen, what="game receives click")
            self.assertEqual(vela.pixels().at(x, y), baseline)

    def test_prompt_name_alone_gets_no_place_over_fullscreen(self):
        """Any app can call itself "pinentry": only the installed program stays on top."""
        with Session(size="1280x720@60") as vela:
            fullscreen = game(vela)
            impostor = vela.open_window(280, 180, app_id="pinentry")
            x, y = center(vela.state().window(impostor))
            baseline = vela.pixels().at(x, y)
            vela.input("move", 10, 10, "down", "up")
            vela.wait_for(lambda s: s["focused"] == fullscreen, what="game receives click")
            self.assertNotEqual(vela.pixels().at(x, y), baseline)

    def test_a_panel_shows_over_the_game_of_its_output_only(self):
        with Session(size="1280x720@60") as vela:
            vela.command("test-output add 1280x720")
            state = vela.wait_for(lambda s: len(s["outputs"]) == 2, what="two monitors")
            secondary = next(o for o in state["outputs"] if o["name"] == "HEADLESS-2")
            vela.input("move", 20, 20)
            first = game(vela)
            vela.input("move", secondary["x"] + 200, secondary["y"] + 200)
            second = game(vela)
            state = vela.state()
            self.assertEqual([state.window(w)["output"] for w in (first, second)], ["HEADLESS-1", "HEADLESS-2"])
            before = [vela.pixels(output=n) for n in (0, 1)]
            at = 640, 720 - 100
            menu = panel(vela, "menu", "fullscreen-menu")
            vela.wait_for(lambda s: s["focusedLayer"] == "fullscreen-menu", what="the panel has the keyboard")
            shown = next(layer["output"] for layer in vela.state()["layers"] if layer["namespace"] == "fullscreen-menu")
            self.assertEqual(shown, "HEADLESS-2")
            self.assertNotEqual(vela.pixels(output=1).at(*at), before[1].at(*at))
            self.assertEqual(vela.pixels().at(*at), before[0].at(*at))
            menu.terminate()
            menu.wait(timeout=3)
            vela.wait_for(lambda _: vela.pixels(output=1).at(*at) == before[1].at(*at), read_state=False,
                          what="the game in front again")

    MAGENTA = 0xaa, 0x33, 0xcc # the dialog of vela-pattern
    GREEN = 0x33, 0xcc, 0x66 # its second one
    BLUE = 0x33, 0x66, 0xcc # its third one

    @contextmanager
    def dialog_of_a_game(self, *args, third=False):
        """The game on the first of two outputs, 1280 wide, and its dialog in
        front: (vela, the dialog, input_session's send). `args`: more for
        vela-pattern. `third`: one more output, 640 wide."""
        with Session(size="1280x720@60") as vela:
            outputs = {"HEADLESS-1": 0, "HEADLESS-2": 1280}
            vela.command("test-output add 1280x720")
            vela.wait_for(lambda s: len(s["outputs"]) == 2, what="two monitors")
            if third:
                outputs["HEADLESS-3"] = 2560
                vela.command("test-output add 640x720")
            state = vela.wait_for(lambda s: len(s["outputs"]) == len(outputs), what="the monitors")
            self.assertEqual({o["name"]: o["x"] for o in state["outputs"]}, outputs)
            vela.input("move", 20, 20)
            self.sizes = os.path.join(vela.directory, "dialog-sizes")
            os.mkfifo(self.sizes)
            vela.open_window(command=[tool("vela-pattern"), "--fullscreen-parent", "--transient-delay", "0",
                                      "--transient-sizes", self.sizes, *args, "640", "480"])
            state = vela.wait_for(lambda s: len(s.windows) == 2 + len(args) and s.window(s["focused"])
                                  and not s.window(s["focused"])["fullscreen"], what="the dialog in front")
            dialog = state["focused"]
            vela.wait_still(dialog)
            self.assertEqual(vela.pixels().at(*center(vela.state().window(dialog))), (self.MAGENTA, self.GREEN, self.BLUE)[len(args)],
                             "the dialog above its fullscreen window")
            with vela.input_session() as send:
                yield vela, dialog, send

    def drag_dialog(self, vela, dialog, send, x, y):
        """Its top left corner to (x, y), with Super."""
        window = vela.state().window(dialog)
        at = center(window)
        to = at[0] + x - window["x"], at[1] + y - window["y"]
        send("move", *at, "keydown", "super", "down", "move", at[0] + 40, at[1], "sleep", 50,
             "move", to[0] - 60, to[1], "sleep", 50, "move", *to, "sleep", 50, "up", "keyup", "super")
        vela.wait_for(lambda s: (s.window(dialog)["x"], s.window(dialog)["y"]) == (x, y), what="the dialog dragged")

    def resize_dialog(self, vela, dialog, send, corner, dx, dy):
        """Its `corner` ("left" or "right", at the bottom) by (dx, dy), with
        Super and the right button."""
        window = vela.state().window(dialog)
        x = window["x"] + (20 if corner == "left" else window["w"] - 20)
        y = window["y"] + window["h"] - 20
        send("move", x, y, "keydown", "super", "down", "right", "move", x + dx // 2, y + dy // 2, "sleep", 50,
             "move", x + dx, y + dy, "sleep", 50, "up", "right", "keyup", "super")
        size = window["w"] + (-dx if corner == "left" else dx), window["h"] + dy
        vela.wait_for(lambda s: (s.window(dialog)["w"], s.window(dialog)["h"]) == size, what="the dialog resized")

    def test_a_dialog_on_another_output_stays_below_its_panels(self):
        # Of a fullscreen window: above it on its output, a window like the
        # others elsewhere, where a panel opens over it.
        # The game stays in front on its own.
        with self.dialog_of_a_game() as (vela, dialog, send):
            panel(vela, "taskbar", "fullscreen-taskbar")
            immersive = vela.pixels().at(24, 708)
            # Where the panel opens: the bottom center of the other output.
            self.drag_dialog(vela, dialog, send, 1280 + 480, 480)
            vela.wait_for(lambda _: vela.pixels(output=1).at(640, 600) == self.MAGENTA, read_state=False,
                          what="the dialog on the other output")
            vela.wait_for(lambda s: s["focused"] == dialog, what="the dialog focused")
            panel(vela, "menu", "fullscreen-menu")
            state = vela.wait_for(lambda s: s["focusedLayer"] == "fullscreen-menu", what="the panel focused")
            self.assertEqual(next(layer["output"] for layer in state["layers"]
                                  if layer["namespace"] == "fullscreen-menu"), "HEADLESS-2")
            self.assertNotEqual(vela.pixels(output=1).at(640, 600), self.MAGENTA)
            self.assertEqual(vela.pixels().at(24, 708), immersive)

    def test_a_dialog_across_two_outputs_stays_below_a_panel_and_above_its_game(self):
        with self.dialog_of_a_game() as (vela, dialog, send):
            panel(vela, "taskbar", "fullscreen-taskbar")
            self.resize_dialog(vela, dialog, send, "right", 320, 160)
            self.drag_dialog(vela, dialog, send, 1280 - 40, 300)
            on_game, on_panel, bar = (1260, 500), (480, 500), (24, 708)
            # The one bar, on the first output: the game covers it.
            immersive = vela.pixels().at(*bar)
            self.assertEqual(vela.pixels().at(*on_game), self.MAGENTA)
            self.assertEqual(vela.pixels(output=1).at(*on_panel), self.MAGENTA)
            menu = panel(vela, "menu", "fullscreen-menu")
            state = vela.wait_for(lambda s: s["focusedLayer"] == "fullscreen-menu", what="the panel focused")
            box = next(layer for layer in state["layers"] if layer["namespace"] == "fullscreen-menu")
            self.assertEqual((box["output"], box["x"]), ("HEADLESS-2", 1280 + 460))
            vela.wait_for(lambda _: vela.pixels(output=1).at(*on_panel) != self.MAGENTA, read_state=False,
                          what="the panel in front of the dialog")
            self.assertEqual(vela.pixels().at(*on_game), self.MAGENTA, "the dialog's other part still visible")
            self.assertNotEqual(vela.pixels().at(*bar), immersive, "the taskbar over the game meanwhile")
            menu.terminate()
            menu.wait(timeout=3)
            vela.wait_for(lambda _: vela.pixels().at(*bar) == immersive, read_state=False,
                          what="the game above the taskbar again")
            self.assertEqual(vela.pixels().at(*on_game), self.MAGENTA)

    def test_a_panel_elsewhere_leaves_a_game_without_dialogs_there_alone(self):
        with self.dialog_of_a_game() as (vela, _, send):
            panel(vela, "taskbar", "fullscreen-taskbar")
            before = vela.pixels().at(24, 708)
            send("move", 1280 + 200, 200)
            # On an empty output nothing is focused there: the panel opens on
            # the pointer's only with a window under it.
            window = vela.open_window(320, 240)
            vela.wait_for(lambda s: s["focused"] == window and s.window(window)["output"] == "HEADLESS-2",
                          what="a window on the other output")
            panel(vela, "menu", "fullscreen-menu")
            state = vela.wait_for(lambda s: s["focusedLayer"] == "fullscreen-menu", what="the panel focused")
            self.assertEqual(next(layer["output"] for layer in state["layers"]
                                  if layer["namespace"] == "fullscreen-menu"), "HEADLESS-2")
            self.assertEqual(vela.pixels().at(24, 708), before)

    def test_a_dialog_growing_by_itself_goes_below_an_open_panel(self):
        with self.dialog_of_a_game() as (vela, dialog, send):
            panel(vela, "taskbar", "fullscreen-taskbar")
            self.drag_dialog(vela, dialog, send, 900, 300)
            immersive = vela.pixels().at(24, 708)
            send("move", 1280 + 200, 100)
            window = vela.open_window(200, 100)
            vela.wait_for(lambda s: s["focused"] == window and s.window(window)["output"] == "HEADLESS-2",
                          what="a window on the other output")
            panel(vela, "menu", "fullscreen-menu", "--color", "00ff00") # opaque
            vela.wait_for(lambda s: s["focusedLayer"] == "fullscreen-menu", what="the panel focused")
            for width, height, across in ((980, 400, True), (320, 240, False)):
                with open(self.sizes, "w") as sizes:
                    sizes.write(f"{width} {height}\n")
                vela.wait_for(lambda s: s.window(dialog)["w"] == width, what="the dialog's new size")
                vela.wait_for(lambda _: (vela.pixels().at(24, 708) != immersive) == across, read_state=False,
                              what="the game back in front" if not across else "the game stepped back")
                pixels = vela.pixels(output=1)
                self.assertEqual(pixels.at(480, 500), (0, 255, 0), "the panel in front")
                self.assertEqual(pixels.at(100, 600) == self.MAGENTA, across)
                self.assertEqual(vela.pixels().at(1000, 400), self.MAGENTA, "the dialog above the game")
                self.assertEqual(vela.state()["focusedLayer"], "fullscreen-menu")

    def test_a_dialog_of_a_dialog_across_two_outputs_stays_above_it(self):
        with self.dialog_of_a_game("--transient-nested") as (vela, nested, send):
            panel(vela, "taskbar", "fullscreen-taskbar")
            immersive = vela.pixels().at(24, 708)
            dialog = next(w["id"] for w in vela.state().windows if w["id"] != nested and not w["fullscreen"])
            # The first dialog across the two outputs, then its own wholly on
            # the second, over part of it.
            self.drag_dialog(vela, nested, send, 1280 + 500, 60)
            self.drag_dialog(vela, dialog, send, 1280 - 40, 300)
            self.drag_dialog(vela, nested, send, 1280 + 160, 380)
            both, bar = (220, 460), (24, 708)
            self.assertEqual(vela.pixels(output=1).at(*both), self.GREEN)
            self.assertEqual(vela.pixels().at(1260, 400), self.MAGENTA)
            # Also once the first one is in front of other windows again.
            send("move", 1280 + 20, 320, "down", "up")
            vela.wait_for(lambda s: s["focused"] == dialog, what="the first dialog focused")
            self.assertEqual(vela.pixels(output=1).at(*both), self.GREEN)
            # A panel there covers both, still in this order.
            panel(vela, "menu", "fullscreen-menu", "--color", "0000ff")
            vela.wait_for(lambda s: s["focusedLayer"] == "fullscreen-menu", what="the panel focused")
            vela.wait_for(lambda _: vela.pixels().at(*bar) != immersive, read_state=False, what="the game stepped back")
            pixels = vela.pixels(output=1)
            self.assertEqual(pixels.at(470, 500), (0, 0, 255), "the panel over the second dialog")
            self.assertEqual(pixels.at(*both), self.GREEN)
            self.assertEqual(vela.pixels().at(1260, 400), self.MAGENTA)

    def test_a_dialog_reaching_its_game_through_another_stays_below_a_panel(self):
        with self.dialog_of_a_game("--transient-nested", third=True) as (vela, nested, send):
            panel(vela, "taskbar", "fullscreen-taskbar")
            bar = 24, 708
            immersive = vela.pixels().at(*bar)
            dialog = next(w["id"] for w in vela.state().windows if w["id"] != nested and not w["fullscreen"])
            # The first dialog across the first two outputs, then its own across
            # the last two, over its end: neither is on both the game's output
            # and the panel's.
            self.drag_dialog(vela, nested, send, 1280 + 900, 20)
            with open(self.sizes, "w") as sizes:
                sizes.write("1200 300\n")
            vela.wait_for(lambda s: s.window(dialog)["w"] == 1200, what="the first dialog's new size")
            self.drag_dialog(vela, dialog, send, 1280 - 40, 300)
            self.drag_dialog(vela, nested, send, 2560 - 140, 380)
            game_side, both, beside, under = (1260, 400), (1150, 460), (100, 500), (160, 500)
            self.assertEqual(vela.pixels().at(*game_side), self.MAGENTA)
            self.assertEqual(vela.pixels(output=1).at(*both), self.GREEN)
            self.assertEqual(vela.pixels(output=2).at(*under), self.GREEN)
            menu = panel(vela, "menu", "fullscreen-menu", "--color", "0000ff")
            state = vela.wait_for(lambda s: s["focusedLayer"] == "fullscreen-menu", what="the panel focused")
            box = next(layer for layer in state["layers"] if layer["namespace"] == "fullscreen-menu")
            self.assertEqual((box["output"], box["x"]), ("HEADLESS-3", 2560 + 140))
            vela.wait_for(lambda _: vela.pixels(output=2).at(*under) == (0, 0, 255), read_state=False,
                          what="the panel in front of the second dialog")
            self.assertEqual(vela.pixels(output=2).at(*beside), self.GREEN)
            self.assertEqual(vela.pixels(output=1).at(*both), self.GREEN, "still above the first dialog")
            self.assertEqual(vela.pixels().at(*game_side), self.MAGENTA, "still above the game")
            menu.terminate()
            menu.wait(timeout=3)
            vela.wait_for(lambda _: vela.pixels().at(*bar) == immersive, read_state=False,
                          what="the game above the taskbar again")
            self.assertEqual(vela.pixels(output=1).at(*both), self.GREEN)

    def dialogs(self, vela):
        """The game, its dialog, the dialog of that one and so on."""
        windows = {w["title"]: w["id"] for w in vela.state().windows}
        return [windows[title] for title in ("vela-pattern", "vela-pattern-transient", "vela-pattern-transient-2",
                                             "vela-pattern-transient-3") if title in windows]

    def test_a_dialog_back_on_the_game_stays_above_it_without_its_parent(self):
        # The first dialog on the other output, its own over the game.
        with self.dialog_of_a_game("--transient-nested") as (vela, nested, send):
            game_window, dialog, _ = self.dialogs(vela)
            self.drag_dialog(vela, nested, send, 60, 60)
            self.drag_dialog(vela, dialog, send, 1280 + 500, 300)
            send("move", 1000, 600, "down", "up")
            vela.wait_for(lambda s: s["focused"] == game_window, what="the game clicked")
            self.assertEqual(vela.pixels().at(200, 200), self.GREEN)
            self.assertEqual(vela.pixels(output=1).at(660, 420), self.MAGENTA)

    def test_a_dialog_of_a_fullscreen_dialog_shows_on_the_game(self):
        # The first dialog fullscreen on the other output, its own on the game's.
        with self.dialog_of_a_game("--transient-nested") as (vela, nested, send):
            _, dialog, _ = self.dialogs(vela)
            self.drag_dialog(vela, nested, send, 60, 60)
            self.drag_dialog(vela, dialog, send, 1280 + 500, 300)
            with open(self.sizes, "w") as sizes:
                sizes.write("fullscreen\n")
            vela.wait_for(lambda s: s.window(dialog)["fullscreen"], what="the dialog fullscreen")
            send("move", 200, 200, "down", "up")
            vela.wait_for(lambda s: s["focused"] == nested, what="the second dialog focused")
            self.assertEqual(vela.pixels().at(200, 200), self.GREEN)

    def test_dialogs_keep_their_order_when_the_game_steps_back(self):
        with self.dialog_of_a_game("--transient-nested") as (vela, nested, send):
            self.drag_dialog(vela, nested, send, 560, 300) # over part of its parent
            self.assertEqual(vela.pixels().at(700, 400), self.GREEN)
            send("move", 200, 200)
            window = vela.open_window(200, 100)
            vela.wait_for(lambda s: s["focused"] == window, what="an unrelated window in front")
            state = vela.state().window(window)
            self.assertLess(state["x"] + state["w"], 1280)
            self.drag_dialog(vela, window, send, 20, 20)
            pixels = vela.pixels()
            self.assertEqual(pixels.at(700, 400), self.GREEN, "the second dialog above the first")
            self.assertEqual(pixels.at(500, 260), self.MAGENTA, "the first above the game")

    def test_a_minimized_dialog_holds_none_over_the_panels(self):
        with self.dialog_of_a_game("--transient-nested") as (vela, nested, send):
            _, dialog, _ = self.dialogs(vela)
            panel(vela, "taskbar", "fullscreen-taskbar")
            immersive = vela.pixels().at(24, 708)
            self.drag_dialog(vela, nested, send, 1280 + 900, 20)
            self.drag_dialog(vela, dialog, send, 1280 - 40, 300)
            self.drag_dialog(vela, nested, send, 1280 + 200, 380)
            vela.command(f"window {dialog} minimize")
            vela.wait_for(lambda s: s.window(dialog)["minimized"], what="the first dialog minimized")
            send("move", 1280 + 300, 460, "down", "up")
            vela.wait_for(lambda s: s["focused"] == nested, what="the second dialog focused")
            panel(vela, "menu", "fullscreen-menu", "--color", "0000ff")
            vela.wait_for(lambda s: s["focusedLayer"] == "fullscreen-menu", what="the panel focused")
            vela.wait_for(lambda _: vela.pixels(output=1).at(480, 500) == (0, 0, 255), read_state=False,
                          what="the panel in front of the second dialog")
            self.assertEqual(vela.pixels().at(24, 708), immersive, "the game has no reason to step back")

    def test_a_game_of_a_window_leaves_the_others_in_view_behind_a_new_one(self):
        # A launcher and its game, which is a dialog of it.
        with Session(size="1280x720@60") as vela, vela.input_session() as send:
            unrelated = vela.open_window(300, 200)
            vela.wait_still(unrelated)
            self.drag_dialog(vela, unrelated, send, 20, 20)
            at = center(vela.state().window(unrelated))
            sizes = os.path.join(vela.directory, "dialog-sizes")
            os.mkfifo(sizes)
            vela.open_window(command=[tool("vela-pattern"), "--transient-delay", "0", "--transient-sizes", sizes,
                                      "320", "240"])
            state = vela.wait_for(lambda s: len(s.windows) == 3, what="the launcher's dialog")
            fullscreen = next(w["id"] for w in state.windows if w["title"] == "vela-pattern-transient")
            shown = vela.pixels().at(*at)
            with open(sizes, "w") as request:
                request.write("fullscreen\n")
            vela.wait_for(lambda s: s.window(fullscreen)["fullscreen"] and s["focused"] == fullscreen,
                          what="the game fullscreen")
            vela.wait_for(lambda _: vela.pixels().at(*at) != shown, read_state=False, what="the game over the others")
            window = vela.open_window(200, 100)
            vela.wait_for(lambda s: s["focused"] == window, what="a new window in front")
            vela.wait_for(lambda _: vela.pixels().at(*at) == shown, read_state=False,
                          what="the unrelated window in view again")

    def test_a_dialog_stays_above_every_one_it_belongs_to(self):
        # The third beside the second, but over the first, which is across the
        # two outputs and so in the game's layer.
        with self.dialog_of_a_game("--transient-nested", "--transient-nested") as (vela, third, send):
            _, first, second, _ = self.dialogs(vela)
            self.drag_dialog(vela, third, send, 1280 + 900, 400)
            self.drag_dialog(vela, second, send, 1280 + 500, 20)
            with open(self.sizes, "w") as sizes:
                sizes.write("400 300\n")
            vela.wait_for(lambda s: s.window(first)["w"] == 400, what="the first dialog's new size")
            self.drag_dialog(vela, first, send, 1280 - 40, 300)
            self.drag_dialog(vela, third, send, 1280 + 160, 400)
            self.assertEqual(vela.pixels(output=1).at(250, 500), self.BLUE)
            self.assertEqual(vela.pixels(output=1).at(100, 500), self.MAGENTA)

    def test_a_dialog_resized_onto_its_game_stays_above_it(self):
        with self.dialog_of_a_game() as (vela, dialog, send):
            self.drag_dialog(vela, dialog, send, 1280 + 60, 300)
            self.assertNotEqual(vela.pixels().at(1240, 400), self.MAGENTA)
            self.resize_dialog(vela, dialog, send, "left", -200, 0)
            vela.wait_for(lambda _: vela.pixels().at(1240, 400) == self.MAGENTA, read_state=False,
                          what="the dialog above the game")

    def test_new_app_on_secondary_does_not_demote_primary_game(self):
        with Session(size="1280x720@60") as vela:
            vela.command("test-output add 1280x720")
            state = vela.wait_for(lambda s: len(s["outputs"]) == 2, what="two monitors")
            secondary = next(o for o in state["outputs"] if o["name"] == "HEADLESS-2")
            panel(vela, "taskbar", "fullscreen-taskbar")
            vela.input("move", 20, 20)
            fullscreen = game(vela)
            primary = vela.pixels()
            empty = vela.pixels(output=1)
            vela.input("move", secondary["x"] + 200, secondary["y"] + 200)
            app = vela.open_window(320, 240)
            state = vela.wait_for(lambda s: s["focused"] == app, what="new app on secondary")
            self.assertEqual(state.window(fullscreen)["output"], "HEADLESS-1")
            # Probe where the taskbar would show through if fullscreen were
            # incorrectly demoted because the new app started at (0, 0).
            self.assertEqual(vela.pixels().at(24, 708), primary.at(24, 708))
            x, y = center(state.window(app))
            x -= secondary["x"]
            y -= secondary["y"]
            self.assertNotEqual(vela.pixels(output=1).at(x, y), empty.at(x, y))

    def test_super_preview_survives_until_start_menu_closes(self):
        with Session(size="1280x720@60") as vela:
            panel(vela, "taskbar", "fullscreen-taskbar")
            game(vela)
            x, y = 24, vela.state().output["h"] - 12
            immersive = vela.pixels().at(x, y)
            shell = vela.fake_shell()
            vela.keys("super")
            wait_pixel_change(vela, x, y, immersive)
            shell.wait_for("toggle-start")
            menu = panel(vela, "menu", "fullscreen-menu")
            try:
                vela.wait_for(lambda s: s["focusedLayer"] == "fullscreen-menu",
                              what="Start mapped and keyboard-focused")
                # Verify *after* preview's 500 ms fallback: the mapped menu
                # must keep the taskbar visible on its own.
                time.sleep(0.65)
                self.assertNotEqual(vela.pixels().at(x, y), immersive)
            finally:
                menu.terminate()
                menu.wait(timeout=3)
            vela.wait_for(lambda s: s["focused"] is not None,
                          what="keyboard focus restored to the game")
            deadline = time.monotonic() + 2
            while time.monotonic() < deadline and vela.pixels().at(x, y) != immersive:
                time.sleep(0.05)
            self.assertEqual(vela.pixels().at(x, y), immersive)

    def test_start_panel_exposes_taskbar_then_returns_to_game(self):
        with Session(size="1280x720@60") as vela:
            panel(vela, "taskbar", "fullscreen-taskbar")
            fullscreen = game(vela)
            x, y = 24, vela.state().output["h"] - 12
            immersive = vela.pixels().at(x, y)
            # TOP/ON_DEMAND layer surface models the actual Start menu, whose
            # mapping should also reveal the passive TOP taskbar on this output.
            menu = panel(vela, "menu", "fullscreen-menu")
            try:
                vela.wait_for(lambda s: s["focusedLayer"] == "fullscreen-menu",
                              what="Start has the keyboard")
                self.assertNotEqual(vela.pixels().at(x, y), immersive)
                self.assertTrue(vela.state().window(fullscreen)["fullscreen"])
            finally:
                menu.terminate()
                menu.wait(timeout=3)
            vela.wait_for(lambda s: s["focused"] == fullscreen, what="game focused after Start closes")
            deadline = time.monotonic() + 5
            while time.monotonic() < deadline and vela.pixels().at(x, y) != immersive:
                time.sleep(0.08)
            self.assertEqual(vela.pixels().at(x, y), immersive)

    def test_xwayland_fullscreen_allows_visible_wayland_app(self):
        with Session(size="1280x720@60") as vela:
            fullscreen = game(vela, x11=True)
            before = vela.pixels()
            app = vela.open_window(300, 200)
            state = vela.wait_for(lambda s: s["focused"] == app, what="app above X11 game")
            self.assertTrue(state.window(fullscreen)["fullscreen"])
            x, y = center(state.window(app))
            self.assertNotEqual(vela.pixels().at(x, y), before.at(x, y))

    def test_secondary_window_crosses_fullscreen_output(self):
        with Session(size="1280x720@60") as vela:
            vela.command("test-output add 1280x720")
            state = vela.wait_for(lambda s: len(s["outputs"]) == 2, what="two monitors")
            secondary = next(o for o in state["outputs"] if o["name"] == "HEADLESS-2")
            empty_secondary = vela.pixels(output=1)
            app = vela.open_window(320, 240, decorated=True)
            w = vela.state().window(app)
            src_x, src_y = w["x"] + 50, w["y"] + 40
            dest_x, dest_y = secondary["x"] + 240, secondary["y"] + 140
            vela.input("move", src_x, src_y, "keydown", "super", "down",
                       "move", dest_x, dest_y, "sleep", "100", "up", "keyup", "super")
            vela.wait_for(lambda s: s.window(app)["output"] == "HEADLESS-2",
                          what="app moved to second monitor")
            vela.input("move", 20, 20)
            fullscreen = game(vela)
            self.assertEqual(vela.state().window(fullscreen)["output"], "HEADLESS-1")
            baseline = vela.pixels()
            secondary_pixel = vela.pixels(output=1)
            w = vela.state().window(app)
            vela.input("move", w["x"] + 70, w["y"] + 80, "down", "up")
            vela.wait_for(lambda s: s["focused"] == app, what="app focused on secondary")
            self.assertEqual(vela.pixels().at(450, 350), baseline.at(450, 350))
            w = vela.state().window(app)
            sx, sy = center(w)
            local_x, local_y = sx - secondary["x"], sy - secondary["y"]
            # The already-open app must actually be visible on output 1,
            # not merely unchanged there while a different output is sampled.
            self.assertNotEqual(secondary_pixel.at(local_x, local_y),
                                empty_secondary.at(local_x, local_y))
            self.assertEqual(vela.pixels(output=1).at(local_x, local_y),
                             secondary_pixel.at(local_x, local_y))
            drag = subprocess.Popen([
                tool("vela-input"), "move", str(w["x"] + 70), str(w["y"] + 50),
                "keydown", "super", "down", "move", "450", "350",
                "sleep", "2000", "up", "keyup", "super"
            ], env=vela.client_env)
            try:
                state = vela.wait_for(lambda s: s.window(app)["output"] == "HEADLESS-1",
                                      what="app dragged over fullscreen game")
                x, y = center(state.window(app))
                self.assertIsNone(drag.poll(), "must inspect pixels during the drag, not after dropping")
                self.assertEqual(state["focused"], app)
                self.assertTrue(state.window(fullscreen)["fullscreen"])
                self.assertNotEqual(vela.pixels().at(x, y), baseline.at(x, y))
            finally:
                self.assertEqual(drag.wait(timeout=4), 0)
            self.assertNotEqual(vela.pixels().at(x, y), baseline.at(x, y))
            vela.input("move", 10, 10, "down", "up")
            vela.wait_for(lambda s: s["focused"] == fullscreen, what="game refocused")
            self.assertEqual(vela.pixels().at(450, 350), baseline.at(450, 350))


if __name__ == "__main__":
    unittest.main()
