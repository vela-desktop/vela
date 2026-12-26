# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Shell pieces (wlr-layer-shell) with vela-panel in place of the Qt shell:
the wallpaper, the taskbar reserving its space and blurring what's behind it
(ext-background-effect, docs/renderer.md §8.3); and damage: a frame drawn
only where something changed must be identical to one redrawn in full
(VELA_DEBUG_DAMAGE=1)."""

from contextlib import nullcontext
import select
import subprocess
import time
import unittest

from harness import TIME_SCALE, Session, build_option, tool

BAR = 48


def shell(vela, blur=True):
    """Wallpaper and taskbar, and the time to appear."""
    for args in (["wallpaper"], ["taskbar"] + (["--blur"] if blur else [])):
        vela.clients.append(subprocess.Popen([tool("vela-panel"), *args], env=vela.client_env))
    vela.wait_for(lambda s: s.output["frames"] > 0)
    time.sleep(0.6)


def drag_over_the_taskbar(vela):
    """A decorated window dragged halfway over the taskbar; the screen at the end."""
    vela.open_window(401, 301)
    window = vela.open_window(300, 200, decorated=True)
    w = vela.state().window(window)
    out = vela.state().output
    x, y = w["x"] + 60, w["y"] + 10
    steps = ["move", x, y, "keydown", "super", "down"]
    for i in range(1, 21):
        steps += ["move", x + i * 7, y + i * (out["h"] - 120 - y) // 20, "sleep", "10"]
    vela.input(*steps, "up", "keyup", "super", "move", 5, 5)
    time.sleep(0.5)
    return vela.pixels()


class Layers(unittest.TestCase):
    def test_the_panel_shown_last_is_in_front(self):
        # Two in the same place: whether one takes the keyboard (Start) or not
        # (a tooltip, a preview) doesn't matter.
        for first, last in ((True, False), (False, True), (False, False), (True, True)):
            with self.subTest(keyboard=(first, last)), Session() as vela:
                for name, color, keyboard in (("first", (255, 0, 0), first), ("last", (0, 0, 255), last)):
                    vela.clients.append(subprocess.Popen(
                        [tool("vela-panel"), "menu", "--namespace", name, "--color", "{:02x}{:02x}{:02x}".format(*color),
                         *([] if keyboard else ["--no-keyboard"])], env=vela.client_env))
                    state = vela.wait_for(lambda s: any(layer["namespace"] == name and layer["mapped"]
                                                        for layer in s["layers"]), what=f"the {name} panel")
                    box = next(layer for layer in state["layers"] if layer["namespace"] == name)
                    x, y = box["x"] + box["w"] // 2, box["y"] + box["h"] // 2
                    vela.wait_for(lambda _: vela.pixels().at(x, y) == color, read_state=False,
                                  what=f"the {name} panel in front")

    def test_the_prompt_in_front_has_the_keyboard(self):
        # Two that want all of it: the one created first and shown last is in
        # front, and gets it back when a third one closes.
        with Session() as vela:
            def prompt(name, color, *args):
                process = subprocess.Popen([tool("vela-panel"), "menu", "--modal", "--namespace", name, "--color", color,
                                            *args], env=vela.client_env, stdin=subprocess.PIPE, stdout=subprocess.PIPE)
                self.addCleanup(process.stdout.close)
                self.addCleanup(process.stdin.close)
                vela.clients.append(process)
                return process

            def shown(name):
                return vela.wait_for(lambda s: s["focusedLayer"] == name, what=f"the keyboard on {name}")
            first = prompt("first", "ff0000", "--wait")
            self.assertTrue(select.select([first.stdout], [], [], 5 * TIME_SCALE)[0], "the first prompt never configured")
            self.assertEqual(first.stdout.readline(), b"waiting\n")
            prompt("second", "0000ff")
            shown("second")
            first.stdin.write(b"\n")
            first.stdin.flush()
            box = next(layer for layer in shown("first")["layers"] if layer["namespace"] == "first")
            third = prompt("third", "00ff00")
            shown("third")
            third.terminate()
            third.wait(timeout=3)
            vela.wait_for(lambda s: s["focusedLayer"] not in (None, "third"), what="the keyboard given back")
            self.assertEqual(vela.state()["focusedLayer"], "first")
            at = box["x"] + box["w"] // 2, box["y"] + box["h"] // 2
            self.assertEqual(vela.pixels().at(*at), (255, 0, 0))

    def test_taskbar_reserves_its_space(self):
        with Session() as vela:
            shell(vela)
            window = vela.open_window()
            vela.keys("super+Up")
            state = vela.wait_for(lambda s: s.window(window)["maximized"], what="maximized")
            w, out = state.window(window), state.output
            self.assertEqual((w["y"], w["h"]), (out["y"], out["h"] - BAR))

    def test_taskbar_blurs_what_is_behind(self):
        with Session() as vela:
            shell(vela, blur=False)
            plain = vela.pixels()
        with Session() as vela:
            shell(vela, blur=True)
            blurred = vela.pixels()
        # The wallpaper has sharp bands every 24 rows: behind the bar, only
        # when blurred does it become a gradient, with many colors.
        def column(image):
            return {image.at(900, y) for y in range(image.height - BAR, image.height)}
        self.assertLessEqual(len(column(plain)), 4)
        self.assertGreaterEqual(len(column(blurred)), 12)
        # Outside the bar nothing changes.
        self.assertEqual(plain.rows[:plain.height - BAR - 40], blurred.rows[:blurred.height - BAR - 40])


class Damage(unittest.TestCase):
    def check(self, scale):
        with Session(scale=scale) as vela:
            shell(vela)
            partial = drag_over_the_taskbar(vela)
        with Session(scale=scale, env={"VELA_DEBUG_DAMAGE": "1"}) as vela:
            shell(vela)
            full = drag_over_the_taskbar(vela)
        different = sum(1 for y in range(full.height) if partial.rows[y] != full.rows[y])
        self.assertEqual(different, 0, f"{different} rows differ from a full redraw")

    def test_partial_redraw_equals_full_redraw(self):
        self.check(1.0)

    def test_partial_redraw_equals_full_redraw_at_125(self):
        self.check(1.25)


class HeldCommits(unittest.TestCase):
    """Issue #361: Qt hides a panel by destroying its layer role and committing
    a NULL buffer, and shows it again with a new role on the same wl_surface.
    A frame still held by its acquire point (linux-drm-syncobj-v1) is applied
    as the new role's initial commit; a configure sent then is forgotten when
    the NULL commit behind it resets the role, and the client's ack of it
    used to disconnect the shell ("wrong configure serial")."""

    def setUp(self):
        # vela-layer-remap is one of the GPU test tools; without them the
        # other layer tests still run, but with them a missing client fails.
        if not build_option("VELA_BUILD_GPU_TEST_TOOLS"):
            self.skipTest("vela-layer-remap not built (VELA_BUILD_GPU_TEST_TOOLS=OFF)")

    def remap(self, *args):
        with Session() as vela:
            shell(vela, blur=False)
            # --keyboard needs a keyboard on the seat: one virtual keyboard
            # for the whole run.
            with vela.input_session() if "--keyboard" in args else nullcontext():
                run = subprocess.run([tool("vela-layer-remap"), *args], env=vela.client_env, timeout=20,
                                     stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
            if run.returncode == 77:
                self.skipTest(run.stdout.strip())
            self.assertEqual(run.returncode, 0, run.stdout)
            self.assertNotIn("wrong configure serial", vela.log_text())
            # The other layer surfaces stay laid out: the bar keeps its space.
            window = vela.open_window()
            vela.keys("super+Up")
            state = vela.wait_for(lambda s: s.window(window)["maximized"], what="maximized")
            self.assertEqual(state.window(window)["h"], state.output["h"] - BAR)

    def test_shown_again_over_a_held_frame(self):
        self.remap()

    def test_shown_again_over_two_held_frames(self):
        self.remap("--frames", "2")

    def test_raised_by_a_commit_released_by_another(self):
        # Moved to the overlay by its initial commit while an empty commit
        # was held behind it: its frame is visible above the top layer.
        self.remap("--raise")

    def test_keyboard_asked_for_by_a_commit_released_by_another(self):
        # Asks for the keyboard in its initial commit while an empty commit
        # was held behind it: it gets the keyboard once it is shown.
        self.remap("--keyboard")


if __name__ == "__main__":
    unittest.main()


def to_linear(c):
    return c / 12.92 if c <= 0.04045 else ((c + 0.055) / 1.055) ** 2.4


def to_srgb(c):
    c = max(0.0, c)
    return round(255 * (c * 12.92 if c <= 0.0031308 else 1.055 * c ** (1 / 2.4) - 0.055))


class BlurPolicy(unittest.TestCase):
    """docs/visual-coherence.md §6.7: every client asking for blur gets the
    blur; Vela's acrylic recipe (saturation 1.25 and the gray tint) is only for
    Vela's surfaces, layer surfaces named vela-... Over a flat wallpaper the
    blur leaves the color as it is, so each pixel under a 50% black panel is
    computable: the wallpaper's for a client, the acrylic value for Vela."""

    WALLPAPER = (0x40, 0x80, 0xc0)
    TINT = (0.11, 0.11, 0.12, 0.55) # the dark shell's (scene.c), straight sRGB and amount

    def expected(self, acrylic, saturation=1.25, amount=TINT[3]):
        """Per channel, the lowest and highest value the dither allows: it adds
        about one encoded sRGB step either way, before the panel. A theme's
        blur-look can change the saturation and the tint's amount."""
        c = [to_linear(v / 255) for v in self.WALLPAPER]
        if acrylic:
            luma = 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2]
            c = [luma + (v - luma) * saturation for v in c]
            c = [v * (1 - amount) + to_linear(t) * amount for v, t in zip(c, self.TINT[:3])]
        under = 1 - 128 / 255 # the panel's black at 50%
        return [(to_srgb(to_linear(max(0, to_srgb(v) - 1) / 255) * under) - 1,
                 to_srgb(to_linear(min(255, to_srgb(v) + 1) / 255) * under) + 1) for v in c]

    def start(self, vela, namespace):
        color = "{:02x}{:02x}{:02x}".format(*self.WALLPAPER)
        for args in (["wallpaper", "--color", color],
                     ["taskbar", "--blur", "--clear", "--namespace", namespace]):
            vela.clients.append(subprocess.Popen([tool("vela-panel"), *args], env=vela.client_env))
        vela.wait_for(lambda s: s.output["frames"] > 0)
        time.sleep(0.6)

    def check(self, vela, label, expected, box=None):
        """Every sampled pixel of the box (x, y, width, height; the taskbar
        by default) within the expected range."""
        image = vela.pixels()
        x0, y0, w, h = box or (40, image.height - BAR + 8, image.width - 80, BAR - 16)
        for y in range(y0, y0 + h, 6):
            for x in range(x0, x0 + w, 97 if box is None else 23):
                pixel = image.at(x, y)
                self.assertTrue(all(lo <= v <= hi for v, (lo, hi) in zip(pixel, expected)),
                                f"{label} at ({x}, {y}): {pixel}, expected within {expected}")

    def test_dark_blur_dither_stays_within_one_encoded_step(self):
        self.WALLPAPER = (5, 12, 24)
        with Session() as vela:
            self.start(vela, "test")
            self.check(vela, "dark plain blur", self.expected(False))

    def test_acrylic_only_for_vela(self):
        for namespace, acrylic in (("vela-test", True), ("test", False)):
            with self.subTest(namespace=namespace), Session() as vela:
                self.start(vela, namespace)
                self.check(vela, namespace, self.expected(acrylic))

    def test_acrylic_for_vela_windows(self):
        """Windows are Vela's by app id, vela-...: Vela's apps with a theme's
        see-through background get the acrylic and the theme's blur-look; a
        client's window gets the plain blur either way."""
        for app_id, acrylic in (("vela-test", True), ("test.app", False)):
            with self.subTest(app_id=app_id), Session() as vela:
                color = "{:02x}{:02x}{:02x}".format(*self.WALLPAPER)
                vela.clients.append(subprocess.Popen([tool("vela-panel"), "wallpaper", "--color", color],
                                                     env=vela.client_env))
                vela.wait_for(lambda s: s.output["frames"] > 0)
                identifier = vela.open_window(app_id=app_id, glass=True)
                window = vela.state().window(identifier)
                time.sleep(0.6)
                # Away from the edges: there the blur also reads the window's
                # own shadow.
                box = (window["x"] + 48, window["y"] + 48, window["w"] - 96, window["h"] - 96)
                self.check(vela, app_id, self.expected(acrylic), box)
                vela.command("blur-look * 2 -1 0 0")
                time.sleep(0.4)
                self.check(vela, f"{app_id}, blur-look * 2 -1 0 0",
                           self.expected(acrylic, saturation=2, amount=0) if acrylic else self.expected(False), box)

    def test_theme_blur_look(self):
        """A theme's blur-saturation and blur-tint (the shell's blur-look)
        change Vela's acrylic, not a client's blur, and -1 is Vela's own
        again; a panel's own look changes only the panel of that layer
        namespace (docs/configuration.md, "Theme files")."""
        for namespace, acrylic in (("vela-test", True), ("test", False)):
            with self.subTest(namespace=namespace), Session() as vela:
                self.start(vela, namespace)
                vela.command("blur-look * 2 -1 0 0")
                time.sleep(0.4)
                self.check(vela, f"{namespace}, blur-look * 2 -1 0 0", self.expected(acrylic, saturation=2, amount=0))
                vela.command("blur-look * 1.5 -1 0.2 0")
                time.sleep(0.4)
                self.check(vela, f"{namespace}, blur-look * 1.5 -1 0.2 0", self.expected(acrylic, saturation=1.5, amount=0.2))
                vela.command("blur-look * -1 -1 -1 0")
                time.sleep(0.4)
                self.check(vela, f"{namespace}, blur-look * -1 -1 -1 0", self.expected(acrylic))
                # A panel's own look (its style's): only the panel with that
                # layer namespace, over the general one.
                vela.command("blur-look vela-other 2 -1 0 0")
                time.sleep(0.4)
                self.check(vela, f"{namespace}, blur-look vela-other", self.expected(acrylic))
                vela.command(f"blur-look {namespace} 2 -1 0 0")
                time.sleep(0.4)
                self.check(vela, f"{namespace}, blur-look {namespace}",
                           self.expected(acrylic, saturation=2, amount=0) if acrylic else self.expected(False))
