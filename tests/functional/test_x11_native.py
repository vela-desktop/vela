# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""X11 apps at native resolution (x11_root.c, docs/renderer.md §3.9): on a
2560x1440 output at 125% Xwayland sees 2560x1440, not the 2048x1152 logical
units, so a game finds the native mode in RandR and is drawn 1:1. Every X11
window is in pixels of its output and the apps get Xft.dpi to scale
themselves. The window is tools/vela-x11, with a checkerboard of single
pixels that only a 1:1 copy leaves intact."""

import os
import re
import shutil
import subprocess
import tempfile
import time
import unittest

from harness import Session, tool

GREEN = (0, 192, 0)
WHITE = (255, 255, 255)
BLACK = (0, 0, 0)
BAR = 32 # Vela's title bar, logical


def checker(x, y):
    return WHITE if (x + y) % 2 == 0 else BLACK


class X11Native(unittest.TestCase):
    def setUp(self):
        if not os.path.exists(tool("vela-x11")):
            self.skipTest("vela-x11 not built (needs xcb)")
        env = {"VELA_DEBUG_SCANOUT": "1"}
        if self._testMethodName == "test_fullscreen_game_is_drawn_one_to_one":
            # Where glamor has no implicit sync (NVIDIA), Xwayland attaches
            # explicit sync timelines, and the headless output can't scan
            # those out (frame.c). Without the protocol it waits for the GPU.
            env["WLR_RENDER_NO_EXPLICIT_SYNC"] = "1"
        # The default cursor (24, "default") whatever the runner has: no
        # inherited XCURSOR_* and no system or Global Theme kcminputrc.
        self.cursor_dirs = tempfile.mkdtemp(prefix="vela-x11-config-dirs-")
        self.addCleanup(shutil.rmtree, self.cursor_dirs, ignore_errors=True)
        env.update({"XCURSOR_THEME": "", "XCURSOR_SIZE": "24", "XDG_CONFIG_DIRS": self.cursor_dirs})
        self.vela = Session(scale=1.25, size="2560x1440@60", env=env)
        self.vela.start()
        if "Xwayland not available" in self.vela.log_text():
            self.vela.stop()
            self.skipTest("Xwayland not available")
        display = self.vela.wait_for_log("Xwayland on DISPLAY=", lambda line: line.split("DISPLAY=")[1].split()[0])
        self.env = dict(self.vela.client_env, DISPLAY=display)

    def tearDown(self):
        self.vela.stop()

    def open_x11(self, *args):
        """Opens vela-x11 and returns (view id, X window id, clicks file)."""
        xid_path = os.path.join(self.vela.directory, f"xid-{len(self.vela.clients)}")
        clicks = os.path.join(self.vela.directory, f"clicks-{len(self.vela.clients)}")
        before = {w["id"] for w in self.vela.state().windows}
        self.vela.clients.append(subprocess.Popen(
            [tool("vela-x11"), "--id-file", xid_path, "--clicks", clicks, *map(str, args)], env=self.env))
        state = self.vela.wait_for(lambda s: {w["id"] for w in s.windows} - before, timeout=15,
                                   what="the X11 window")
        view = next(iter({w["id"] for w in state.windows} - before))
        self.vela.wait_still(view)
        with open(xid_path, encoding="ascii") as f:
            return view, f.read().strip(), clicks

    def x11(self, *args):
        return subprocess.check_output([tool("vela-x11"), *map(str, args)], env=self.env, text=True)

    def geometry(self, xid):
        return tuple(map(int, self.x11("--geometry", xid).split()))

    def randr_outputs(self):
        """{name: (x, y, width, height, [modes])} as an X11 app sees them."""
        outputs = {}
        current = None
        listing = subprocess.check_output(["xrandr"], env=self.env, text=True, stderr=subprocess.DEVNULL)
        for line in listing.splitlines():
            match = re.match(r"(\S+) connected (?:primary )?(\d+)x(\d+)\+(\d+)\+(\d+)", line)
            if match:
                name, w, h, x, y = match.groups()
                current = outputs[name] = (int(x), int(y), int(w), int(h), [])
            elif current and re.match(r"\s+\d+x\d+", line):
                current[4].append(line.split()[0])
        return outputs

    def wait_geometry(self, xid, expected):
        self.vela.wait_for(lambda s: self.geometry(xid) == expected, timeout=3, read_state=False,
                           what=f"X11 geometry {expected}")

    def clicks(self, path, count):
        """Button event number `count` (presses and releases) of vela-x11."""
        def lines():
            try:
                with open(path, encoding="ascii") as f:
                    return f.read().splitlines()
            except FileNotFoundError:
                return []
        self.vela.wait_for(lambda s: len(lines()) >= count, read_state=False, what=f"{count} X11 clicks")
        return tuple(map(int, lines()[count - 1].split()))

    def needs(self, *programs):
        missing = [p for p in programs if not shutil.which(p)]
        if missing:
            self.skipTest(f"{', '.join(missing)} not installed")

    def resources(self):
        """The root's resources, one per line."""
        return subprocess.check_output(["xrdb", "-query"], env=self.env, text=True).splitlines()

    def wait_resources(self, condition, what):
        self.vela.wait_for(lambda s: condition(self.resources()), timeout=3, read_state=False, what=what)

    # ------------------------------------------------------------ tests --

    def test_randr_offers_the_native_resolution(self):
        self.needs("xrandr", "xrdb")
        self.open_x11(300, 200)
        outputs = self.randr_outputs()
        self.assertEqual(list(outputs), ["HEADLESS-1"])
        x, y, width, height, modes = outputs["HEADLESS-1"]
        self.assertEqual((x, y, width, height), (0, 0, 2560, 1440))
        self.assertEqual(modes[0], "2560x1440")
        self.assertEqual(self.x11("--root-size").split(), ["2560", "1440"])
        self.assertIn("Xft.dpi:\t120", self.resources())

    def test_replaced_resources_get_xft_dpi_back(self):
        self.needs("xrdb", "xprop")
        self.open_x11(300, 200)
        # Replaced by a client, the last line without its newline: Xft.dpi
        # comes back on a line of its own.
        subprocess.run(["xprop", "-root", "-f", "RESOURCE_MANAGER", "8s", "-set", "RESOURCE_MANAGER",
                        "Vela.test:\tyes"], env=self.env, check=True)
        self.wait_resources(lambda r: "Vela.test:\tyes" in r and "Xft.dpi:\t120" in r, "Xft.dpi back")
        # One the user chose stays.
        subprocess.run(["xrdb", "-load"], input="Xft.dpi: 144\n", env=self.env, text=True, check=True)
        self.wait_resources(lambda r: "Xft.dpi:\t144" in r, "the user's Xft.dpi")
        time.sleep(0.3)
        self.assertNotIn("Xft.dpi:\t120", self.resources())
        # Removed altogether: ours again.
        subprocess.run(["xprop", "-root", "-remove", "RESOURCE_MANAGER"], env=self.env, check=True)
        self.wait_resources(lambda r: "Xft.dpi:\t120" in r, "Xft.dpi after removal")

    def test_x11_apps_get_the_chosen_cursor(self):
        """Xcursor.theme and Xcursor.size for the X11 apps libXcursor draws
        the pointer of, the size in the root's pixels (docs/system-appearance.md
        §6): 24 at 125% is 30, and a new choice is published at once."""
        self.needs("xrdb")
        self.open_x11(300, 200)
        self.wait_resources(lambda r: "Xcursor.theme:\tdefault" in r and "Xcursor.size:\t30" in r,
                            "the default cursor")
        os.makedirs(self.vela.env["XDG_CONFIG_HOME"], exist_ok=True)
        with open(os.path.join(self.vela.env["XDG_CONFIG_HOME"], "kcminputrc"), "w") as config:
            config.write("[Mouse]\ncursorTheme=Breeze_Light\ncursorSize=32\n")
        self.vela.command("reload-cursor")
        self.wait_resources(lambda r: "Xcursor.theme:\tBreeze_Light" in r and "Xcursor.size:\t40" in r,
                            "the chosen cursor")
        self.assertIn("Xft.dpi:\t120", self.resources())

    def test_fullscreen_game_is_drawn_one_to_one(self):
        view, xid, _ = self.open_x11("--checker", "--start-fullscreen", 640, 480)
        self.vela.wait_for(lambda s: s.window(view)["fullscreen"], what="fullscreen")
        self.wait_geometry(xid, (0, 0, 2560, 1440))
        state = self.vela.state()
        w = state.window(view)
        self.assertEqual((w["x"], w["y"], w["w"], w["h"]), (0, 0, 2048, 1152))
        # A buffer as large as the output, 1:1: straight to the screen (until
        # the capture below, which composites).
        self.vela.wait_for(lambda s: s.output["scanout"], what="direct scanout of the game")
        image = self.vela.pixels()
        wrong = [(x, y) for y in range(0, 1440, 3) for x in range(2560) if image.at(x, y) != checker(x, y)]
        self.assertEqual(wrong[:5], [], f"{len(wrong)} pixels differ from the game's")

    def test_fullscreen_game_at_nonintegral_logical_width(self):
        # 2560 / 1.5 = 1706 2/3. An integer logical configure would give
        # 2559 or 2561 pixels. With a neighbour on the right, the extra
        # pixel would also push the game one pixel left of the output.
        self.vela.randr("--output", "HEADLESS-1", "--scale", "1.5")
        self.vela.wait_for(lambda s: s.output["scale"] == 1.5, what="150% scale")
        self.vela.command("test-output add 1920x1080")
        self.vela.wait_for(lambda s: len(s["outputs"]) == 2, what="second output")
        self.vela.input("move", 500, 300)
        view, xid, _ = self.open_x11("--start-fullscreen", 600, 450)
        self.vela.wait_for(lambda s: s.window(view)["fullscreen"], what="fullscreen at 150%")
        self.assertEqual(self.geometry(xid), (0, 0, 2560, 1440))
        self.x11("--fullscreen", xid, "off")
        self.vela.wait_for(lambda s: not s.window(view)["fullscreen"], what="windowed")
        self.x11("--fullscreen", xid, "on")
        self.vela.wait_for(lambda s: s.window(view)["fullscreen"], what="fullscreen again")
        self.wait_geometry(xid, (0, 0, 2560, 1440))

    def test_fullscreen_game_on_a_narrow_middle_output(self):
        # A stale frame from either neighbour has its centre outside
        # the 800x600 output. It must not choose the game's resolution.
        self.vela.command("test-output add 800x600")
        self.vela.wait_for(lambda s: len(s["outputs"]) == 2, what="narrow output")
        self.vela.command("test-output add 1920x1080")
        self.vela.wait_for(lambda s: len(s["outputs"]) == 3, what="right neighbour")
        self.vela.input("move", 2200, 250)
        view, xid, _ = self.open_x11("--start-fullscreen", 640, 480)
        self.wait_geometry(xid, (2560, 0, 800, 600))
        self.assertEqual(self.vela.state().window(view)["output"], "HEADLESS-2")

    def test_restore_preserves_native_pixels_between_logical_sizes(self):
        view, xid, _ = self.open_x11("--checker", 402, 302)
        # Neither the origin nor the size survives a round trip through
        # integer logical coordinates at 125%.
        self.x11("--move", xid, 202, 202)
        before = (202, 202, 402, 302)
        self.wait_geometry(xid, before)
        for enter, leave, width in (("Left", "Right", 1280), ("Up", "Down", 2560)):
            with self.subTest(enter=enter):
                self.vela.keys(f"super+{enter}")
                self.wait_geometry(xid, (0, 40, width, 1400))
                self.vela.keys(f"super+{leave}")
                self.vela.wait_still(view)
                self.assertEqual(self.geometry(xid), before)

    def test_restore_fits_fractional_edges_after_output_shrinks(self):
        view, xid, _ = self.open_x11(403, 303)
        # 702.4 + 322.4 fits 1024 only if both values are rounded first.
        self.x11("--move", xid, 878, 202)
        self.wait_geometry(xid, (878, 202, 403, 303))
        self.vela.keys("super+Left")
        self.wait_geometry(xid, (0, 40, 1280, 1400))
        self.vela.randr("--output", "HEADLESS-1", "--scale", "2.5")
        self.vela.wait_for(lambda s: s.window(view)["w"] == 512, what="half at 250%")
        self.vela.keys("super+Right")
        self.vela.wait_still(view)
        x, _, width, height = self.geometry(xid)
        self.assertEqual((width, height), (806, 606))
        self.assertEqual(x + width, 2560)

    def test_restore_keeps_pixel_rounding_inside_the_output(self):
        # A 151.5-unit surface rounds to 455 pixels. Rounding the fitted
        # origin separately from 985.5 to 986 would lose the bottom row.
        # The title bar itself can span a fractional pixel. At 113/64
        # scale it occupies 57 pixels, leaving only 1383 for the client.
        cases = ((2, 3, 303, 700, 455), (1, 461 / 256, 252, 1000, 454), (1, 113 / 64, 900, 150, 1383))
        for start, target, height, top, expected in cases:
            with self.subTest(target=target):
                self.vela.randr("--output", "HEADLESS-1", "--scale", start)
                view, xid, _ = self.open_x11(403, height)
                self.x11("--move", xid, 202, top)
                self.wait_geometry(xid, (202, top, 403, height))
                self.vela.keys("super+Left")
                self.wait_geometry(xid, (0, BAR * start, 1280, 1440 - BAR * start))
                self.vela.randr("--output", "HEADLESS-1", "--scale", target)
                self.vela.wait_for(lambda s: abs(s.output["scale"] - target) < 0.001, what="new scale")
                self.vela.keys("super+Right")
                self.vela.wait_still(view)
                _, y, _, restored = self.geometry(xid)
                self.assertEqual((y, restored), (1440 - expected, expected))

    def test_keyboard_resize_preserves_native_pixels_on_cancel(self):
        view, xid, _ = self.open_x11(402, 302)
        before = self.geometry(xid)
        self.vela.keys("super+Left")
        self.wait_geometry(xid, (0, 40, 1280, 1400))
        self.vela.keyboard_interaction("resize")
        self.wait_geometry(xid, before)
        self.vela.keys("Right", "Right")
        self.vela.wait_still(view)
        resized = self.geometry(xid)
        self.vela.keys("Escape")
        self.vela.wait_still(view)
        self.assertEqual(self.geometry(xid), before)
        self.assertGreater(resized[2], before[2])
        self.assertEqual(resized[3], before[3])

    def test_native_edges_survive_rounding_the_floating_frame(self):
        # At 125% this centered 403x303 client spans 322.4x242.4 logical
        # units. Rounding the frame to 322x242 before placing its edges
        # would clip the last column and row to 402x302 output pixels.
        _, xid, _ = self.open_x11("--checker", 403, 303)
        x, y, width, height = self.geometry(xid)
        self.assertEqual((width, height), (403, 303))
        time.sleep(0.3)
        image = self.vela.pixels()
        for px, py in ((width - 1, 100), (100, height - 1)):
            with self.subTest(px=px, py=py):
                self.assertEqual(image.at(x + px, y + py), checker(px, py))
        # The title bar must end on the same column as the native image.
        middle = y - round(BAR * 1.25 / 2)
        self.assertNotEqual(image.at(x + width - 1, middle), BLACK)
        self.assertEqual(image.at(x + width, middle), BLACK)

    def test_window_is_in_pixels_of_its_output(self):
        view, xid, clicks = self.open_x11("--checker", 400, 300)
        w = self.vela.state().window(view)
        # 400x300 pixels are 320x240 units at 125%, below Vela's bar.
        self.assertEqual((w["w"], w["h"]), (320, 240 + BAR))
        x, y, width, height = self.geometry(xid)
        self.assertEqual((width, height), (400, 300))
        self.assertEqual((x, y), (round(w["x"] * 1.25), round((w["y"] + BAR) * 1.25)))
        time.sleep(0.3)
        image = self.vela.pixels()
        left, top = x, y # the root is the output's pixels here
        corner = 10 # the window's rounded bottom corners
        wrong = [(px, py) for py in range(top, top + 300) for px in range(left, left + 400)
                 if not (py >= top + 300 - corner and (px < left + corner or px >= left + 400 - corner))
                 and image.at(px, py) != checker(px - left, py - top)]
        self.assertEqual(wrong[:5], [], f"{len(wrong)} pixels differ from the window's")

        # The pointer in the window's pixels, where X11 apps expect it.
        self.vela.input("move", w["x"] + 100, w["y"] + BAR + 50, "sleep", "100", "click")
        self.assertEqual(self.clicks(clicks, 1), (125, 62, x + 125, y + 62))
        self.vela.input("move", w["x"] + 319, w["y"] + BAR + 239, "sleep", "100", "click")
        self.assertEqual(self.clicks(clicks, 3), (398, 298, x + 398, y + 298))
        # Held, the button keeps the pointer with the window even outside it.
        self.vela.input("move", w["x"] + 20, w["y"] + BAR + 20, "sleep", "100", "down", "sleep", "50",
                        "move", w["x"] + 400, w["y"] + BAR + 300, "sleep", "100", "up")
        self.assertEqual(self.clicks(clicks, 5), (25, 25, x + 25, y + 25))
        self.assertEqual(self.clicks(clicks, 6), (500, 375, x + 500, y + 375))

        # Maximized: the usable area in pixels.
        self.vela.keys("super+Up")
        state = self.vela.wait_for(lambda s: s.window(view)["maximized"], what="maximized")
        w = state.window(view)
        self.wait_geometry(xid, (round(w["x"] * 1.25), round((w["y"] + BAR) * 1.25), round(w["w"] * 1.25),
                                 round((w["h"] - BAR) * 1.25)))

    def test_menu_is_placed_in_pixels(self):
        self.open_x11("--menu", "1000,500", 300, 200)
        time.sleep(0.4)
        image = self.vela.pixels()
        # 120x80 pixels where the app put them.
        for x, y in ((1000, 500), (1119, 500), (1000, 579), (1119, 579)):
            self.assertEqual(image.at(x, y), GREEN, (x, y))
        for x, y in ((999, 540), (1120, 540), (1060, 499), (1060, 580)):
            self.assertNotEqual(image.at(x, y), GREEN, (x, y))

    def test_each_output_in_its_own_pixels(self):
        # The user's desk: 1080p at 100% above 1440p at 125%.
        self.needs("xrandr")
        self.vela.command("test-output add 1920x1080")
        self.vela.wait_for(lambda s: len(s["outputs"]) == 2, what="second output")
        self.vela.randr("--output", "HEADLESS-2", "--pos", "0,-1080", "--scale", "1")
        self.vela.wait_for(lambda s: any(o["name"] == "HEADLESS-1" and o["y"] == 1080 for o in s["outputs"]),
                           what="the layout")
        self.vela.input("move", 1000, 1600) # opens on the 125% output
        view, xid, clicks = self.open_x11(400, 300)
        outputs = self.randr_outputs()
        self.assertEqual(outputs["HEADLESS-1"][:4], (0, 1350, 2560, 1440))
        self.assertEqual(outputs["HEADLESS-1"][4][0], "2560x1440")
        self.assertEqual(outputs["HEADLESS-2"][:4], (0, 0, 1920, 1080))
        self.assertEqual(outputs["HEADLESS-2"][4][0], "1920x1080")
        self.assertEqual(self.geometry(xid)[2:], (400, 300))

        # Onto the 100% output: the same logical size, so as many pixels.
        self.drag(view, -1100)
        state = self.vela.wait_for(lambda s: s.window(view)["output"] == "HEADLESS-2", what="on the 100% output")
        w = state.window(view)
        self.assertEqual((w["w"], w["h"]), (320, 240 + BAR))
        self.wait_geometry(xid, (w["x"], w["y"] + BAR, 320, 240))
        # The pointer follows: one pixel per unit here.
        self.vela.input("move", w["x"] + 100, w["y"] + BAR + 50, "sleep", "100", "click")
        self.assertEqual(self.clicks(clicks, 1)[:2], (100, 50))
        self.x11("--fullscreen", xid, "on")
        self.vela.wait_for(lambda s: s.window(view)["fullscreen"], what="fullscreen at 100%")
        self.wait_geometry(xid, (0, 0, 1920, 1080))
        self.x11("--fullscreen", xid, "off")
        self.vela.wait_for(lambda s: not s.window(view)["fullscreen"], what="windowed at 100%")

        # Back at 125%.
        self.drag(view, 1100)
        state = self.vela.wait_for(lambda s: s.window(view)["output"] == "HEADLESS-1", what="on the 125% output")
        w = state.window(view)
        x, y = round(w["x"] * 1.25), 1350 + round((w["y"] + BAR - 1080) * 1.25)
        self.wait_geometry(xid, (x, y, 400, 300))
        self.vela.input("move", w["x"] + 100, w["y"] + BAR + 50, "sleep", "100", "click")
        self.assertEqual(self.clicks(clicks, 3), (125, 62, x + 125, y + 62))
        self.x11("--fullscreen", xid, "on")
        self.vela.wait_for(lambda s: s.window(view)["fullscreen"], what="fullscreen at 125%")
        self.wait_geometry(xid, (0, 1350, 2560, 1440))

    def test_urgency_tool_keeps_the_other_hints(self):
        # vela-x11 --urgency changes the flag alone: the window's input
        # hint (flags bit 0, input 1) stays through on and off.
        self.needs("xprop")
        _, xid, _ = self.open_x11(400, 300)
        subprocess.run(["xprop", "-id", xid, "-f", "WM_HINTS", "32i", "-set", "WM_HINTS", "1,1,0,0,0,0,0,0,0"],
                       env=self.env, check=True)

        def hints():
            return subprocess.check_output(["xprop", "-id", xid, "WM_HINTS"], env=self.env, text=True)

        self.x11("--urgency", xid, "on")
        self.assertIn("accepts input or input focus: True", hints())
        self.assertIn("urgency hint bit is set", hints())
        self.x11("--urgency", xid, "off")
        self.assertIn("accepts input or input focus: True", hints())
        self.assertNotIn("urgency hint bit is set", hints())

    def test_urgency_marks_the_background_window_until_focus_or_clear(self):
        view, xid, _ = self.open_x11(400, 300)
        foreground = self.vela.open_window()
        self.x11("--urgency", xid, "on")
        self.vela.wait_for(lambda _: view in self.vela.query("workspaces")["attention"],
                           what="X11 urgency in taskbar state")
        self.assertEqual(self.vela.state()["focused"], foreground)
        self.x11("--urgency", xid, "off")
        self.vela.wait_for(lambda _: view not in self.vela.query("workspaces")["attention"],
                           what="withdrawn X11 urgency")
        self.x11("--activate", xid)
        self.vela.wait_for(lambda _: view in self.vela.query("workspaces")["attention"],
                           what="refused X11 activation marks attention")
        self.assertEqual(self.vela.state()["focused"], foreground)
        self.vela.command(f"window {view} activate")
        self.vela.wait_for(lambda s: s["focused"] == view
                           and view not in self.vela.query("workspaces")["attention"],
                           what="explicit focus clears X11 attention")

    def test_a_window_moving_itself_follows_on_the_taskbar(self):
        # An app that moves itself to another output, at the same size and
        # scale: the taskbar there gets its button, though no new frame
        # says so.
        self.vela.command("test-output add 2560x1440")
        self.vela.wait_for(lambda s: len(s["outputs"]) == 2, what="second output")
        self.vela.randr("--output", "HEADLESS-2", "--pos", "2048,0", "--scale", "1.25")
        self.vela.input("move", 500, 500)
        view, xid, _ = self.open_x11(320, 240)
        self.assertEqual(self.vela.state().window(view)["output"], "HEADLESS-1")
        shell = self.vela.fake_shell()
        x, y, _, _, _ = self.randr_outputs()["HEADLESS-2"]
        self.x11("--move", xid, x + 200, y + 200)
        self.vela.wait_for(lambda s: s.window(view)["output"] == "HEADLESS-2", what="moved to the second output")
        shell.wait_for("workspaces ", containing=f'"{view}":"HEADLESS-2"')

    def test_initial_fullscreen_restores_fractional_client_size(self):
        # 507 native pixels are 405.6 logical units. Rounding the frame to
        # 406 before sending it back would turn that into 508 pixels.
        view, xid, _ = self.open_x11("--ask-size", "--start-fullscreen", 963, 507)
        self.assertTrue(self.vela.state().window(view)["fullscreen"])
        self.x11("--fullscreen", xid, "off")
        self.vela.wait_for(lambda s: not s.window(view)["fullscreen"], what="windowed")
        self.vela.wait_still(view)
        self.assertEqual(self.geometry(xid)[2:], (963, 507))

    def test_initial_size_restores_in_the_pixels_it_was_asked_in(self):
        # A game opening fullscreen on the 100% output, rescued onto the
        # 125% one when that is unplugged: back to a window, it gets the
        # logical size its 640x480 pixels had where it opened.
        self.vela.command("test-output add 1920x1080")
        self.vela.wait_for(lambda s: len(s["outputs"]) == 2, what="second output")
        self.vela.randr("--output", "HEADLESS-2", "--pos", "2048,0", "--scale", "1")
        self.vela.input("move", 2500, 500)
        view, xid, _ = self.open_x11("--ask-size", "--start-fullscreen", 640, 480)
        state = self.vela.wait_for(lambda s: s.window(view)["fullscreen"], what="fullscreen")
        self.assertEqual(state.window(view)["output"], "HEADLESS-2")
        self.vela.command("test-output remove HEADLESS-2")
        self.vela.wait_for(lambda s: s.window(view)["output"] == "HEADLESS-1", what="rescued at 125%")
        self.x11("--fullscreen", xid, "off")
        state = self.vela.wait_for(lambda s: not s.window(view)["fullscreen"], what="windowed")
        w = state.window(view)
        self.assertEqual(w["w"], 640)
        self.wait_geometry(xid, (round(w["x"] * 1.25), round((w["y"] + BAR) * 1.25), 800, 600))

    def drag(self, view, dy):
        """Moves the window by dy with Super+drag."""
        w = self.vela.state().window(view)
        x, y = w["x"] + 50, w["y"] + 50
        self.vela.input("move", x, y, "keydown", "super", "down", "sleep", "50", "move", x, y + dy // 2,
                        "sleep", "50", "move", x, y + dy, "sleep", "100", "up", "keyup", "super")


if __name__ == "__main__":
    unittest.main()
