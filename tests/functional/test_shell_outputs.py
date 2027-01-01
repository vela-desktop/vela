# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""The real Qt shell on transformed and mixed outputs: desktop selection,
snips, the cursor and the magnifier in upright coordinates, the taskbar after
a rotation, minimizing to the button on a window's own output.

One of the real shell's modules (RealShell in test_shell.py sets it up), so
each stays well within its CTest timeout.
"""

from contextlib import contextmanager
import json
import os
import select
import re
import subprocess
import time
import unittest

from harness import BUILD, TIME_SCALE, Image, tool

import test_shell


OUTPUT_CASES = (("normal", 1, "above"), ("90", 1, "above"), ("180", 1.25, "right"),
                ("270", 1.5, "left"), ("flipped", 1, "below"), ("flipped-90", 1.25, "right"),
                ("flipped-180", 1.5, "left"), ("flipped-270", 1, "below"))


class TransformedOutputs(test_shell.RealShell):
    def settled_wallpaper(self, output=1):
        """Wait for the asynchronous wallpaper load and opacity animation to finish."""
        last, stable_since = None, time.monotonic()

        def settled(_):
            nonlocal last, stable_since
            image = self.vela.pixels(output=output)
            samples = {image.at(image.width * x // 4, image.height * y // 4)
                       for x in (1, 2, 3) for y in (1, 2, 3)}
            if last is None or image.rows != last.rows or len(samples) == 1:
                stable_since = time.monotonic()
            last = image
            return time.monotonic() - stable_since >= 0.3

        self.vela.wait_for(settled, timeout=8, read_state=False, what="wallpaper loaded and stationary")
        return last

    def check_snip(self, output, before, shortcut):
        """Drag a secondary-screen crop and compare the saved PNG with its original pixels."""
        self.vela.keys(shortcut)
        self.vela.wait_for(lambda s: {layer["output"] for layer in s["layers"]
                                    if layer["namespace"] == "vela-snip" and layer["mapped"]}
                           == {"HEADLESS-1", "HEADLESS-2"}, timeout=4,
                           what="snipping overlays on both outputs")
        self.settled_wallpaper() # The first Qt overlay frame must finish before dragging.
        pictures = os.path.join(self.vela.directory, "Pictures", "Screenshot")
        previous = {path: os.stat(os.path.join(pictures, path)).st_ino
                    for path in os.listdir(pictures)} if os.path.isdir(pictures) else {}
        # Odd edges expose independent origin/width rounding at 125% and 150%.
        x1, y1, x2, y2 = 121, 161, 522, 423
        self.vela.input("move", output["x"] + x1, output["y"] + y1, "sleep", 100, "down",
                        "sleep", 100, "move", output["x"] + x2, output["y"] + y2,
                        "sleep", 200, "up")
        self.vela.wait_for(lambda s: not any(layer["namespace"] == "vela-snip" and layer["mapped"]
                                           for layer in s["layers"]), what="snipping completed")

        def saved():
            return [os.path.join(pictures, name) for name in os.listdir(pictures)
                    if name.endswith(".png") and previous.get(name) != os.stat(os.path.join(pictures, name)).st_ino
                    ] if os.path.isdir(pictures) else []

        # The shell saves the PNG after closing its overlays: on a slow host,
        # a moment after they're gone.
        self.vela.wait_for(lambda _: saved(), read_state=False, what="the snip saved to the isolated Pictures directory")
        paths = saved()
        self.assertEqual(len(paths), 1, "one snip saved to the isolated Pictures directory")
        cut = Image.read(paths[0])
        # Qt maps screen logical coordinates to physical image pixels using
        # the actual captured dimensions (which may be odd at fractional scale).
        sx, sy = before.width / output["w"], before.height / output["h"]
        left, right = (int(x * sx + 0.5) for x in (x1, x2))
        top, bottom = (int(y * sy + 0.5) for y in (y1, y2))
        self.assertEqual((cut.width, cut.height), (right - left, bottom - top))
        self.assertEqual(cut.rows, [row[left * 3:right * 3] for row in before.rows[top:bottom]])

    @contextmanager
    def held_input(self, actions, checkpoints=False):
        """Keep a virtual button pressed until each screenshot has been checked."""
        pointer = subprocess.Popen([tool("vela-input"), *map(str, actions)], env=self.vela.client_env,
                                   stdin=subprocess.PIPE if checkpoints else None,
                                   stdout=subprocess.PIPE if checkpoints else None)
        failed = False
        try:
            yield pointer
        except BaseException:
            failed = True
            raise
        finally:
            if checkpoints:
                # EOF unblocks a client paused on checkpoint after a failed
                # image assertion. Preserve the original assertion failure.
                pointer.stdin.close()
            try:
                pointer.wait(timeout=5)
            except subprocess.TimeoutExpired:
                pointer.kill()
                pointer.wait()
            if checkpoints:
                pointer.stdout.close()
            if not failed:
                self.assertEqual(pointer.returncode, 0)

    def test_desktop_selection_matches_coordinates_on_transformed_outputs(self):
        """Growing, shrinking and releasing the band must preserve its coordinates on every transform."""
        for transform, scale, side in OUTPUT_CASES:
            with self.subTest(transform=transform, scale=scale, side=side):
                output = self.secondary_output(transform, scale, side)
                sx, sy = 120, 160
                # Avoid a half-physical-pixel endpoint in the strict framebuffer
                # oracle: at 125% scaling, y=950 maps to 1187.5 physical
                # pixels, which rasterizes to 1187 on RADV and 1188 on NVIDIA
                # for flipped-90. y=948 maps exactly to 1185 on both, keeping
                # the zero-tolerance transformed-output assertion meaningful.
                # A separate rasterization test is needed for half-pixel ties.
                ends = ((500, min(948, output["h"] - 120)), (330, min(560, output["h"] - 240)))
                self.vela.input("move", output["x"] + sx, output["y"] + sy)
                before = self.settled_wallpaper()
                trace_offset = len(self.vela.log_text())
                # Keep one virtual pointer alive throughout the complete drag,
                # including snapshots while its button is held.
                # Allow Qt to process device creation/focus before the press,
                # then the press before motion (as with an existing physical mouse).
                actions = ["move", output["x"] + sx, output["y"] + sy, "sleep", 100,
                           "down", "sleep", 100]
                for ex, ey in ends:
                    # Keep the virtual button down at each endpoint until the
                    # test confirms exactly that rendered selection. Previously
                    # a fixed sleep let the pointer reach the next endpoint or
                    # release while we were still polling a screenshot.
                    actions += ["move", output["x"] + ex, output["y"] + ey, "checkpoint"]
                actions += ["up", "move", output["x"] + sx, output["y"] + sy]
                with self.held_input(actions, checkpoints=True) as pointer:
                    # GPU traces show Qt/QML receives the requested logical
                    # coordinates unchanged, while the composited rectangle
                    # uses truncation at fractional physical-pixel boundaries
                    # (e.g. 330 * 1.25 -> 412, 950 * 1.25 -> 1187).
                    # Preserve exact bounds and interior pixel assertions; fix
                    # only the test's inconsistent round-to-nearest oracle.
                    px = before.width / output["w"]
                    py = before.height / output["h"]

                    def edge_x(x):
                        return int(x * px)

                    def edge_y(y):
                        return int(y * py)
                    for ex, ey in ends:
                        ready, _, _ = select.select([pointer.stdout], [], [], 5 * TIME_SCALE)
                        self.assertTrue(ready, f"virtual pointer did not reach {ex, ey} checkpoint")
                        self.assertEqual(pointer.stdout.readline(), b"READY\n",
                                         "virtual pointer checkpoint failed")
                        rectangle = (edge_x(sx), edge_y(sy), edge_x(ex), edge_y(ey))
                        observed = None

                        def correctly_drawn(_):
                            nonlocal observed
                            image = self.vela.pixels(output=1)
                            # Exact band edges; omit the live taskbar clock.
                            desktop_height = image.height - edge_y(48)
                            observed = image.changed_bounds(before, height=desktop_height)
                            return (observed == rectangle
                                    and all(image.at(edge_x(x), edge_y(y))
                                            != before.at(edge_x(x), edge_y(y))
                                            for x, y in ((sx + 40, sy + 40), (ex - 40, ey - 40))))

                        try:
                            self.vela.wait_for(correctly_drawn, timeout=4, read_state=False,
                                               what=f"desktop selection bounds {rectangle}")
                        except (AssertionError, TimeoutError) as error:
                            # wait_for raises TimeoutError on pixel mismatches:
                            # include the observed framebuffer bounds and input
                            # trace rather than silently losing both on timeout.
                            trace = [
                                line for line in self.vela.log_text()[trace_offset:].splitlines()
                                if "VELA_SELECTION " in line
                            ]
                            self.fail(f"{error}; observed bounds={observed}, "
                                      f"transform={transform}, scale={scale}, output={output}, "
                                      f"framebuffer={before.width}x{before.height}, "
                                      f"requested drag=({sx},{sy})->({ex},{ey}); "
                                      "Qt/QML selection trace:\n" + "\n".join(trace[-24:]))
                        pointer.stdin.write(b"\n")
                        pointer.stdin.flush()
                desktop_height = before.height - edge_y(48)
                self.vela.wait_for(lambda _: self.vela.pixels(output=1).rows[:desktop_height]
                                   == before.rows[:desktop_height],
                                   timeout=4, read_state=False, what="selection erased after release")

    def test_snipping_tool_crops_upright_pixels_on_transformed_outputs(self):
        """Both shortcuts save upright pixels for all eight transforms and four layout sides."""
        for transform, scale, side in OUTPUT_CASES:
            output = self.secondary_output(transform, scale, side)
            self.vela.input("move", 100, 100)
            before = self.settled_wallpaper()
            for shortcut in ("Print", "super+shift+s"):
                with self.subTest(shortcut=shortcut, transform=transform, scale=scale, side=side):
                    self.check_snip(output, before, shortcut)

    def test_software_cursor_damage_uses_upright_coordinates(self):
        """A moving software cursor must update both its old and new buffer regions."""
        for transform in ("90", "270", "flipped-90", "flipped-270"):
            with self.subTest(transform=transform):
                output = self.secondary_output(transform, 1, "above")
                # Qt's wallpaper owns the pointer shape. Force Vela's software
                # cursor with a shader filter, then capture WITHOUT PAINT_CURSORS.
                self.vela.command("color-filter on")
                self.vela.input("move", output["x"] + 60, output["y"] + 90, "sleep", 150)
                before = self.settled_wallpaper()
                first, second = (240, 380), (600, 780)

                def patch(image, position):
                    x, y = position
                    return tuple(row[(x - 8) * 3:(x + 40) * 3]
                                 for row in image.rows[y - 8:y + 40])

                self.vela.input("move", output["x"] + first[0], output["y"] + first[1], "sleep", 150)
                self.vela.wait_for(
                    lambda _: patch(self.vela.pixels(output=1), first) != patch(before, first),
                    read_state=False, timeout=4, what="composited cursor visible at new position")
                self.vela.input("move", output["x"] + second[0], output["y"] + second[1], "sleep", 150)

                def moved_and_erased(_):
                    image = self.vela.pixels(output=1)
                    return (patch(image, first) == patch(before, first)
                            and patch(image, second) != patch(before, second))

                self.vela.wait_for(moved_and_erased, read_state=False, timeout=4,
                                   what="software cursor erased and redrawn on rotated output")

    def test_cursor_remains_at_the_pointer_coordinates_on_every_transform(self):
        """wlroots' cursor must agree with Qt surface pixels, not an inverted capture oracle."""
        expected = None
        path = os.path.join(self.vela.directory, "with-cursor.png")
        for transform, _, side in OUTPUT_CASES:
            with self.subTest(transform=transform, side=side):
                output = self.secondary_output(transform, 1, side)
                self.vela.input("move", 100, 100)
                before = self.settled_wallpaper()
                self.vela.input("move", output["x"] + 200, output["y"] + 300, "sleep", 100)

                def cursor_at_pointer(_):
                    self.vela.screenshot(path, output=1, cursor=True)
                    image = Image.read(path)
                    bounds = image.changed_bounds(before, height=image.height - 96)
                    return (bounds is not None and bounds[0] >= 180 and bounds[1] >= 280
                            and bounds[2] <= 250 and bounds[3] <= 350)

                self.vela.wait_for(cursor_at_pointer, timeout=3, read_state=False,
                                   what="cursor drawn at its actual upright pointer coordinates")
                image = Image.read(path)
                white = {(x, y) for y in range(280, 350) for x in range(180, 250)
                         if image.at(x, y) == (255, 255, 255)}
                self.assertTrue(white, "the upright cursor's opaque white pixels")
                if expected is None:
                    expected = (image.changed_bounds(before, height=image.height - 96), white)
                else:
                    self.assertEqual((image.changed_bounds(before, height=image.height - 96), white), expected,
                                     "cursor position and shape changed with output orientation")

    def test_magnifier_keeps_portrait_selection_and_cursor_aligned(self):
        """Zoomed Qt selection and the wlroots cursor must indicate the same portrait pixels."""
        for transform, scale, side in (("90", 1, "above"), ("270", 1.5, "left")):
            with self.subTest(transform=transform, scale=scale):
                output = self.secondary_output(transform, scale, side)
                self.vela.input("move", output["x"] + 120, output["y"] + 160)
                self.vela.command("magnifier on")
                before = self.settled_wallpaper()
                # Zoom starts at 2x and keeps the initial pointer pixel still.
                # The endpoints stay inside that view, so dragging does not pan.
                left, top, right, bottom = (int(v * scale) for v in (120, 160, 540, 960))
                # A freshly created virtual pointer has no Qt hover/focus
                # until it moves. Establish it on the actual wallpaper before
                # the press; otherwise the band may never start, especially
                # with a transformed output or magnification enabled.
                actions = ["move", output["x"] + 120, output["y"] + 160,
                           "sleep", 100, "down", "sleep", 100,
                           "move", output["x"] + 330, output["y"] + 560,
                           "sleep", 2500, "up"]
                try:
                    with self.held_input(actions):
                        last_bounds = None
                        def aligned(_):
                            nonlocal last_bounds
                            path = os.path.join(self.vela.directory, "magnified-selection.png")
                            self.vela.screenshot(path, output=1, cursor=True)
                            image = Image.read(path)
                            margin = int(40 * scale)
                            bounds = image.changed_bounds(before, height=image.height - int(96 * scale))
                            last_bounds = bounds
                            # At 2x, Catmull-Rom's four-texel footprint reaches
                            # three physical pixels beyond the band, even at 150%.
                            if (bounds is None or abs(bounds[0] - left) > 3 or abs(bounds[1] - top) > 3
                                    or bounds[2] > right + margin or bounds[3] > bottom + margin):
                                return False
                            band = all(image.at(x, y) != before.at(x, y)
                                       for x, y in ((left + margin, top + margin), (right - margin, bottom - margin)))
                            cursor = any(image.at(x, y) == (255, 255, 255)
                                         for y in range(bottom - margin, bottom + margin)
                                         for x in range(right - margin, right + margin))
                            return band and cursor

                        try:
                            self.vela.wait_for(aligned, timeout=2, read_state=False,
                                               what="magnified selection and cursor aligned")
                        except AssertionError as error:
                            self.fail(f"{error}\nChanged bounds: {last_bounds}; band: {(left, top, right, bottom)}")
                finally:
                    self.vela.command("magnifier off")
                    # Reopened while still zooming out, it would keep the
                    # cursor's place on screen, not the pointer's point.
                    time.sleep(0.5)

    def test_snipping_with_odd_and_4k_output_dimensions(self):
        """Capture sizes need not divide evenly by the fractional scale."""
        for size, transform, scale in (((1367, 769), "90", 1.25), ((3840, 2160), "270", 2)):
            with self.subTest(size=size, transform=transform, scale=scale):
                output = self.secondary_output(transform, scale, "left", size=size)
                self.vela.input("move", 100, 100)
                before = self.settled_wallpaper()
                for shortcut in ("Print", "super+shift+s"):
                    self.check_snip(output, before, shortcut)

    def test_settings_rotation_keeps_upper_taskbar_out_of_main_output(self):
        """Rotate only the upper screen through Settings, with the real Qt desktop mapped."""
        settings = os.path.join(BUILD, "settings", "vela-displays-test")
        self.assertTrue(os.path.exists(settings), "native Settings test client missing")
        # Match the reported layout: 2560x1440 at 125%, with a 1080p monitor
        # immediately above it. Settings must choose the new Y itself.
        self.vela.randr("--output", "HEADLESS-1", "--mode", "2560x1440", "--scale", "1.25", "--pos", "0,0")
        self.vela.command("test-output add 1920x1080")
        self.vela.wait_for(lambda s: len(s["outputs"]) == 2, what="upper monitor connected")
        self.vela.randr("--output", "HEADLESS-2", "--scale", "1", "--pos", "0,-1080")
        self.vela.wait_for(lambda s: sum(layer["namespace"] == "vela-taskbar" and layer["mapped"]
                                       for layer in s["layers"]) == 2, timeout=15,
                           what="a real taskbar on each monitor")
        window = self.vela.open_window()
        self.vela.keys("super+up")
        self.vela.wait_for(lambda s: s.window(window)["maximized"], what="main-output pattern maximized")
        self.vela.wait_still(window)
        before = self.vela.pixels(output=0)
        # Above the main output: the layout starts at the upper monitor, so
        # the main one sits right below it, at its height.
        for transform, size in (("90", (1080, 1920)), ("270", (1080, 1920)), ("normal", (1920, 1080))):
            with self.subTest(transform=transform):
                result = subprocess.run([settings, "--apply-client", self.vela.display, "HEADLESS-2",
                                         json.dumps({"transform": transform})], env=self.vela.client_env,
                                        capture_output=True, text=True, timeout=7)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                state = self.vela.state() # The native client exits only after server confirmation.
                main, upper = (next(o for o in state["outputs"] if o["name"] == name)
                               for name in ("HEADLESS-1", "HEADLESS-2"))
                self.assertEqual((upper["x"], upper["y"], upper["w"], upper["h"]), (0, 0, *size))
                self.assertEqual(upper["y"] + upper["h"], main["y"])
                self.assertEqual((main["x"], main["y"], main["w"], main["h"]), (0, size[1], 2048, 1152))
                def layers_placed(s):
                    layers = {layer["namespace"]: layer for layer in s["layers"]
                              if layer["mapped"] and layer["output"] == "HEADLESS-2"}
                    if not {"vela-wallpaper", "vela-taskbar"} <= layers.keys():
                        return False
                    wallpaper, taskbar = layers["vela-wallpaper"], layers["vela-taskbar"]
                    return ((wallpaper["x"], wallpaper["y"], wallpaper["w"], wallpaper["h"])
                            == (0, 0, *size)
                            and (taskbar["x"], taskbar["y"], taskbar["w"], taskbar["h"])
                            == (0, size[1] - 48, size[0], 48))

                self.vela.wait_for(layers_placed, what="both upper layers confined to their own monitor")
                after = self.vela.pixels(output=0)
                # Exclude the main taskbar clock and window edges; an upper
                # taskbar at the old Y would cut directly through these rows.
                self.assertEqual(before.rows[64:-96], after.rows[64:-96],
                                 "upper-monitor contents leaked into the main monitor")
                self.check_desktop()

    def test_minimize_flies_to_the_button_on_its_own_output(self):
        """Every output has a taskbar with the window's button: minimizing (and
        restoring) flies to and from the one on the window's own output."""
        self.vela.command("test-output add 1920x1080")
        self.vela.wait_for(lambda s: sum(layer["namespace"] == "vela-taskbar" and layer["mapped"]
                                         for layer in s["layers"]) == 2, timeout=15, what="two taskbars")
        window = self.vela.open_window(400, 300)
        for name in ("HEADLESS-1", "HEADLESS-2"):
            with self.subTest(output=name):
                state = self.vela.state()
                if state.window(window)["output"] != name:
                    w = state.window(window)
                    target = next(o for o in state["outputs"] if o["name"] == name)
                    sx, sy = w["x"] + 50, w["y"] + 50
                    tx, ty = target["x"] + target["w"] // 2, target["y"] + 300
                    self.vela.input("move", sx, sy, "keydown", "super", "down", "sleep", "50",
                                    "move", (sx + tx) // 2, (sy + ty) // 2, "sleep", "50",
                                    "move", tx, ty, "sleep", "100", "up", "keyup", "super")
                    self.vela.wait_for(lambda s: s.window(window)["output"] == name, what=f"window on {name}")
                    self.vela.wait_still(window)
                output = next(o for o in self.vela.state()["outputs"] if o["name"] == name)
                for action in ("minimize", "restore"):
                    mark = len(self.vela.log_text())
                    self.vela.command(f"window {window} {action}")
                    self.vela.wait_for(lambda _: f"animation: {action} #" in self.vela.log_text()[mark:]
                                       and " retired " in self.vela.log_text()[mark:], read_state=False,
                                       what=f"{action} on {name}")
                    flight = [tuple(float(v) for v in m.groups()) for m in re.finditer(
                        rf"animation: {action} #\d+ geometry ([-\d.]+) ([-\d.]+)", self.vela.log_text()[mark:])]
                    button = flight[-1] if action == "minimize" else flight[0]
                    self.assertTrue(output["x"] <= button[0] < output["x"] + output["w"]
                                    and output["y"] + output["h"] - 48 <= button[1] < output["y"] + output["h"],
                                    f"{action} on {name}: the button at {button}, outside {output}")


class TaskbarSurfaces(test_shell.RealShell):
    change_surfaces = True

    def button_rects(self, mark=0):
        rects = {}
        for match in re.finditer(r"zwlr_foreign_toplevel_handle_v1([@#]\d+)\.set_rectangle\("
                                 r"wl_surface([@#]\d+), (-?\d+), (-?\d+), (\d+), (\d+)\)",
                                 self.vela.log_text()[mark:]):
            if int(match[5]) > 0:
                rects[match[1], match[2]] = tuple(map(int, match.groups()[2:]))
        return rects

    def test_move_buttons_while_one_key_is_ambiguous(self):
        self.vela.command("test-output add 1920x1080")
        self.vela.wait_for(lambda s: sum(layer["namespace"] == "vela-taskbar" and layer["mapped"]
                                         for layer in s["layers"]) == 2, timeout=15, what="two taskbars")
        self.vela.open_window(app_id="org.vela.first")
        self.vela.wait_for(lambda _: len(self.button_rects()) == 2, read_state=False,
                           what="one task with two minimize targets")
        initial = self.button_rects()
        self.assertEqual(len({handle for handle, _ in initial}), 1)
        self.assertEqual(len({surface for _, surface in initial}), 2)
        mark = len(self.vela.log_text())
        self.surfaces.change(b"t")
        self.vela.wait_for(lambda _: re.search(r"vela_surface_watch_v1[@#]\d+\.surface\(nil\)",
                                               self.vela.log_text()[mark:]), read_state=False,
                           what="one ambiguous taskbar")
        mark = len(self.vela.log_text())
        self.vela.open_window(app_id="org.vela.second")
        self.vela.wait_for(lambda _: len(self.button_rects(mark)) >= 2, read_state=False,
                           what="two buttons on the unambiguous output")
        visible = self.button_rects(mark)
        shown = {surface for _, surface in visible}
        self.assertEqual(len(shown), 1)
        for key in initial.keys() & visible.keys():
            self.assertNotEqual(initial[key], visible[key])
        self.assertEqual(len(initial.keys() & visible.keys()), 1)
        other = next(surface for _, surface in initial if surface not in shown)
        mark = len(self.vela.log_text())
        self.surfaces.change(b"r")
        self.vela.wait_for(lambda _: len(self.button_rects(mark)) >= 2, read_state=False,
                           what="both new positions replayed on the recovered taskbar")
        restored = self.button_rects(mark)
        self.assertEqual(restored, {(handle, other): rect for (handle, _), rect in visible.items()})
        self.check_desktop()


if __name__ == "__main__":
    unittest.main()
