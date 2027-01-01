# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""How the real Qt shell's panels look and what they cost: graphics memory
released by hidden panels, the blur behind them while they move, the
expressive theme's variants.

One of the real shell's modules (RealShell in test_shell.py sets it up), so
each stays well within its CTest timeout.
"""

import os
import re
import time
import unittest

from harness import Image

import test_shell
from test_shell import SHELL


def resident_gpu_kib(pid):
    """VRAM and GTT the process's DRM clients hold (/proc fdinfo), or None
    where the driver doesn't report VRAM (amdgpu does)."""
    clients, total = set(), None
    for fd in os.scandir(f"/proc/{pid}/fdinfo"):
        try:
            with open(fd.path) as file:
                info = file.read()
        except FileNotFoundError:
            continue
        client = re.search(r"^drm-client-id:\s+(\d+)", info, re.M)
        regions = dict(re.findall(r"^drm-resident-(vram|gtt):\s+(\d+) KiB", info, re.M))
        if client and "vram" in regions and client[1] not in clients:
            clients.add(client[1])
            total = (total or 0) + sum(map(int, regions.values()))
    return total


def task_view_log(desktop):
    """Include the graphics settings of windows assigned a role on first use."""
    desktop.check_desktop()
    desktop.shell_command("task-view")
    desktop.vela.wait_for(lambda s: desktop.mapped(s, "vela-task-view"), what="Task View open")
    return desktop.vela.log_text()


@unittest.skipUnless(os.path.exists(SHELL), "vela-shell not built (VELA_BUILD_SHELL=OFF)")
class PanelGraphics(test_shell.RealShell):
    """A hidden panel keeps its QRhi for 10 s, then gives it back
    (docs/shell-graphics-memory.md)."""

    shell_env = {"QT_LOGGING_RULES": "vela.shell.panels.debug=true"}
    KEPT = 10 # panelGraphicsKept in shell/src/main.cpp
    NC = "vela-notification-center"

    def test_start_first_sample(self):
        # The layer can be present while all its content is transparent.
        # Inspect the value set by open() before the animation advances.
        for _ in range(2):
            offset = len(self.vela.log_text())
            self.vela.input("key", "super")
            self.vela.wait_for(lambda s: self.mapped(s, "vela-start-menu"), what="Start mapped")
            openings = re.findall(r"Start entrance opacity ([0-9.e+-]+)", self.vela.log_text()[offset:])
            self.assertEqual(len(openings), 1)
            self.assertGreater(float(openings[0]), 0)
            self.assertLess(float(openings[0]), 1)
            self.vela.input("sleep", 400, "key", "Escape")
            self.vela.wait_for(lambda s: not self.mapped(s, "vela-start-menu"), what="Start closed")

    def test_shell_windows_default_to_no_depth_buffer(self):
        log = task_view_log(self)
        for window in ("vela-taskbar", "vela-start-menu", self.NC, "vela-quick-settings",
                       "vela-clipboard", "vela-task-view"):
            self.assertIn(f"{window} 2D depth buffer off", log)

    def released(self, offset):
        return self.vela.log_text()[offset:].count(f"{self.NC} released its graphics")

    def toggle(self, opening):
        self.shell_command("notification-center")
        self.vela.wait_for(lambda s: self.mapped(s, self.NC) == opening,
                           what="Notification Center " + ("open" if opening else "closed"))

    def surface(self, offset):
        """The wl_surface of the last Notification Center opened since offset."""
        found = re.findall(r'get_layer_surface\(new id zwlr_layer_surface_v1[@#]\d+, '
                           rf'wl_surface([@#]\d+).*?"{self.NC}"', self.vela.log_text()[offset:])
        self.assertTrue(found, "Notification Center layer surface missing from protocol trace")
        return found[-1]

    def destroyed(self, surface, offset):
        return re.search(rf'wl_surface{re.escape(surface)}\.destroy\(\)', self.vela.log_text()[offset:])

    def capture(self):
        """The open panel once its animation is over, in its window's pixels."""
        time.sleep(1.5)
        layer = self.layer(self.vela.state(), self.NC)
        path = os.path.join(self.vela.directory, "panel.png")
        self.vela.screenshot(path, region=(layer["x"], layer["y"], layer["w"], layer["h"]))
        return Image.read(path)

    def test_a_hidden_panel_releases_its_graphics_after_a_while(self):
        time.sleep(2)
        idle = resident_gpu_kib(self.shell.pid)
        offset = len(self.vela.log_text())
        self.toggle(True)
        warm = self.capture()
        surface = self.surface(offset)
        self.toggle(False)
        # Reopened before the delay is over, on the same surface, it keeps
        # them while open, longer than the delay, and the delay starts again
        # on closing.
        time.sleep(self.KEPT * 0.6)
        self.toggle(True)
        self.assertEqual(self.surface(offset), surface, "reopened within 10 s on another surface")
        time.sleep(self.KEPT * 0.6)
        held = resident_gpu_kib(self.shell.pid)
        self.toggle(False)
        closed = time.monotonic()
        time.sleep(self.KEPT * 0.6)
        self.assertEqual(self.released(offset), 0, "released within 10 s of its last closing")
        self.assertIsNone(self.destroyed(surface, offset), "gave its surface back within 10 s")
        self.vela.wait_for(lambda _: self.released(offset) == 1, timeout=self.KEPT, read_state=False,
                           what="Notification Center released its graphics")
        self.assertGreaterEqual(time.monotonic() - closed, self.KEPT - 0.5)
        self.vela.wait_for(lambda _: self.destroyed(surface, offset), timeout=1, read_state=False,
                           what="Notification Center gave its surface back")
        if idle is not None:
            # On RADV each window's allocator holds tens of MiB.
            self.assertGreater(held - idle, 32 * 1024, "an open panel's graphics weren't measured")
            time.sleep(0.5)
            self.assertLess(resident_gpu_kib(self.shell.pid) - idle, 8 * 1024,
                            "the shell kept the hidden panel's VRAM and GTT")
        # Back with a new QRhi, the same pixels; closed again, released again.
        reopened = len(self.vela.log_text())
        self.toggle(True)
        cold = self.capture()
        fresh = re.escape(self.surface(reopened))
        trace = self.vela.log_text()[reopened:]
        self.assertRegex(trace, rf'create_surface\(new id wl_surface{fresh}\)')
        self.assertRegex(trace, rf'vela_surface_watch_v1[@#]\d+\.surface\(wl_surface{fresh}\)')
        # A new glyph cache, filled in another order: text antialiasing can
        # differ by a level or two.
        difference = max(abs(a - b) for new, old in zip(cold.rows, warm.rows) for a, b in zip(new, old))
        self.assertLessEqual(difference, 3, "reopened after the release, it looks different")
        self.toggle(False)
        closed = time.monotonic()
        self.vela.wait_for(lambda _: self.released(offset) == 2, timeout=self.KEPT * 1.5, read_state=False,
                           what="released again")
        self.assertGreaterEqual(time.monotonic() - closed, self.KEPT - 0.5, "released again at once")
        self.check_desktop()

    def test_curve_shapes_are_drawn_again_after_the_release(self):
        """Start's power symbol and Sign out's in the power menu, Shapes on
        the curve renderer, which Qt leaves empty on a new scene graph (#326):
        reopened after the release, Start looks as before."""
        start = "vela-start-menu"
        offset = len(self.vela.log_text())
        with self.input_session() as send:

            def open_power_menu(name):
                send("key", "super")
                self.vela.wait_for(lambda s: self.mapped(s, start), what="Start open")
                layer = self.layer(self.vela.state(), start)
                # The power button, 24 from the panel's right side, in its bottom bar.
                send("move", layer["x"] + 641, layer["y"] + 716, "sleep", "300", "click")
                time.sleep(1.5)
                # The button and its menu above it, Sign out included.
                path = os.path.join(self.vela.directory, f"{name}.png")
                self.vela.screenshot(path, region=(layer["x"] + 420, layer["y"] + 480, 280, 270))
                send("key", "super")
                self.vela.wait_for(lambda s: not self.mapped(s, start), timeout=5, what="Start closed")
                return Image.read(path)

            warm = open_power_menu("warm")
            self.vela.wait_for(lambda _: f"{start} released its graphics" in self.vela.log_text()[offset:],
                               timeout=self.KEPT * 1.5, read_state=False, what="Start released its graphics")
            cold = open_power_menu("cold")
        self.assertIn(f"{start} rebuilds 2 curve shapes", self.vela.log_text()[offset:])
        # A new glyph cache, as in the test above: a level or two on text.
        difference = max(abs(a - b) for new, old in zip(cold.rows, warm.rows) for a, b in zip(new, old))
        self.assertLessEqual(difference, 3, "reopened after the release, Start's symbols are missing")
        self.check_desktop()


class ExplicitPanelDepth(test_shell.RealShell):
    # Qt reads the setting once per process. An empty value restores depth.
    shell_env = {**PanelGraphics.shell_env, "QSG_NO_DEPTH_BUFFER": ""}

    def test_shell_honors_an_inherited_empty_value(self):
        self.assertIn("vela-task-view 2D depth buffer on", task_view_log(self))


# Black and white stripes 4 pixels wide: blurred they become one gray, seen
# through a translucent panel or a shadow they stay stripes.
STRIPES = ('<svg xmlns="http://www.w3.org/2000/svg" width="1920" height="1080" viewBox="0 0 1920 1080">'
           '<pattern id="p" width="8" height="8" patternUnits="userSpaceOnUse">'
           '<rect width="4" height="8" fill="#fff"/></pattern>'
           '<rect width="1920" height="1080" fill="#000"/><rect width="1920" height="1080" fill="url(#p)"/></svg>')


class PanelBlur(test_shell.RealShell):
    """The blur under a sliding panel (docs/visual-coherence.md §6.9, D17)."""

    wallpaper = STRIPES
    # How much of the stripes a row shows (0-255): through the panel with blur
    # behind it nothing; through the panel without blur about 110; through its
    # shadow or nothing, more than 130 (one row of the panel's antialiased
    # edge can be anything).
    BLURRED = 6
    UNCOVERED = 125
    EDGE = 3
    PARTIAL = 60 # the panel over the output's edge

    def blur_regions(self, namespace):
        """The blur regions the shell asked for this layer's latest surface,
        in order, from the protocol log: each a list of (x, y, w, h)."""
        log = self.vela.log_text()
        surface = re.findall(rf'get_layer_surface\(.*?wl_surface[@#](\d+).*?"{namespace}"', log)[-1]
        effects = list(re.finditer(r'get_background_effect\(new id ext_background_effect_surface_v1[@#](\d+), '
                                   rf'wl_surface[@#]{surface}\)', log))
        effect, start = effects[-1][1], effects[-1].end()
        rects, regions = {}, []
        for line in log[start:].splitlines():
            add = re.search(r'-> wl_region[@#](\d+)\.add\((-?\d+), (-?\d+), (\d+), (\d+)\)', line)
            if add:
                rects.setdefault(add[1], []).append(tuple(int(v) for v in add.groups()[1:]))
            region = re.search(rf'-> ext_background_effect_surface_v1[@#]{effect}\.set_blur_region\('
                               r'wl_region[@#](\d+)\)', line)
            if region:
                regions.append(rects.pop(region[1], []))
        return regions

    @staticmethod
    def stripes(image, x):
        """For each row, the contrast between the 8 pixels from x and the
        stripes 4 pixels further."""
        return [max(max(abs(a - b) for a, b in zip(image.at(x + i, y), image.at(x + i + 4, y))) for i in range(4))
                for y in range(image.height)]

    def rising_blur(self, key, namespace, room_left=46, width=360, inset=8):
        """Every frame of the entrance has blur behind the whole panel, also
        below where it rests (it rises from behind the taskbar); at rest its
        shadow there isn't blurred. A strip `inset` units into the panel,
        where it is plain surface."""
        self.slow_animations()
        self.vela.input("key", key)
        layer = self.vela.wait_for(lambda s: self.layer(s, namespace), what=f"{namespace} open")
        layer = self.layer(layer, namespace)
        x = layer["x"] + room_left + inset
        bottom = layer["y"] + layer["h"] # the window's, on the taskbar
        rest_bottom = bottom - 12
        path = os.path.join(self.vela.directory, "strip.png")
        frames = []
        deadline = time.monotonic() + 1.2
        while time.monotonic() < deadline:
            self.vela.screenshot(path, region=(x, 0, 12, bottom))
            frames.append(self.stripes(Image.read(path), 0))
        time.sleep(1.5)
        settled = self.layer(self.vela.state(), namespace)
        self.assertEqual((settled["y"], settled["h"]), (layer["y"], layer["h"]), "the window changed size")
        self.vela.screenshot(path, region=(x, 0, 12, bottom))
        rest = self.stripes(Image.read(path), 0)
        top = next(y for y, c in enumerate(rest) if c <= self.BLURRED)
        panel_rows = rest_bottom - (layer["y"] + 46)
        enough = panel_rows * 3 // 4
        self.assertGreater(sum(1 for c in rest if c <= self.BLURRED), enough)
        # At rest the blur is the panel's only: its shadow, in the same
        # surface, shows the stripes, darker.
        shadow = rest[rest_bottom + 2:bottom]
        self.assertTrue(all(c > self.UNCOVERED for c in shadow), f"the shadow is blurred: {shadow}")
        regions = self.blur_regions(namespace)
        self.assertEqual(regions[-1], [(room_left, 46, width, layer["h"] - 46 - 12)],
                         "the region at rest isn't the panel")

        sliding = 0
        for number, rows in enumerate(frames):
            blurred = [y for y, c in enumerate(rows) if c <= self.BLURRED]
            if len(blurred) < enough:
                continue # still faint: the blur follows its opacity
            if blurred[0] <= top + 1:
                continue # at rest
            # Below the blurred rows down to the window's bottom: the shadow
            # or the wallpaper, never the panel without blur. EDGE rows: the
            # panel's antialiased edge and the shadow just below it, blurred
            # a little inside the travel (§6.9); without the travel the
            # band would be as tall as the slide.
            unblurred = [y for y in range(blurred[-1] + 1, bottom) if rows[y] <= self.UNCOVERED]
            self.assertLessEqual(len(unblurred), self.EDGE, f"frame {number}: the panel without blur at rows "
                                                            f"{unblurred} ({[rows[y] for y in unblurred]})")
            if blurred[-1] > rest_bottom + 2:
                sliding += 1
        self.assertGreater(sliding, 0, "no capture landed while the panel was below where it rests")

    def test_quick_settings_has_blur_behind_it_while_it_slides(self):
        self.rising_blur("super+a", "vela-quick-settings")

    def test_start_has_blur_behind_it_while_it_rises(self):
        self.rising_blur("super", "vela-start-menu", width=640)

    def test_the_clipboard_has_blur_behind_it_while_it_rises(self):
        # Left of its title: 3 units in.
        self.rising_blur("super+v", "vela-clipboard", inset=3)

    def test_the_notification_center_has_blur_behind_it_while_it_slides(self):
        """It comes from the right: every frame has blur behind the whole
        panel, also right of where it rests (the window cuts it at the
        output's edge); at rest its shadow there isn't blurred."""
        self.slow_animations()
        namespace = "vela-notification-center"
        self.vela.input("key", "super+n")
        layer = self.vela.wait_for(lambda s: self.layer(s, namespace), what="the Notification Center open")
        layer = self.layer(layer, namespace)
        # A row in the calendar's bottom margin, from the window's left edge
        # to the output's.
        y = layer["y"] + layer["h"] - 12 - 6
        x0, right = layer["x"], layer["x"] + layer["w"]
        rest_right = right - 12 - x0
        path = os.path.join(self.vela.directory, "row.png")

        def columns():
            """For each column, the contrast with the stripe 4 pixels to its
            right (to its left in the last 4, at the output's edge)."""
            self.vela.screenshot(path, region=(x0, y, layer["w"], 1))
            image = Image.read(path)
            return [max(abs(a - b) for a, b in zip(image.at(x, 0), image.at(x + 4 if x + 4 < image.width else x - 4, 0)))
                    for x in range(image.width)]

        frames = []
        deadline = time.monotonic() + 1.2
        while time.monotonic() < deadline:
            frames.append(columns())
        time.sleep(1.5)
        rest = columns()
        resting = [x for x, c in enumerate(rest) if c <= self.BLURRED]
        left = resting[0]
        self.assertLessEqual(abs(left - 47), 1, f"the panel doesn't rest where expected: {left}") # after its border
        # How many columns from the first are blurred when all of the panel
        # is in the window.
        span = resting[-1] - left
        shadow = rest[rest_right + 2:]
        self.assertTrue(all(c > self.UNCOVERED for c in shadow), f"the shadow is blurred: {shadow}")
        regions = self.blur_regions(namespace)
        self.assertEqual(len(regions[-1]), 2, "at rest the region isn't the two panels")
        for rect in regions[-1]:
            self.assertEqual((rect[0], rect[2]), (46, 360))
        self.assertEqual(sum(r[3] for r in regions[-1]) + 12, layer["h"] - 46 - 12, "not the two panels")

        sliding = 0
        for number, cols in enumerate(frames):
            blurred = [x for x, c in enumerate(cols) if c <= self.BLURRED]
            if len(blurred) < 300:
                continue # still faint: the blur follows its opacity
            if blurred[0] <= left + 1:
                continue # at rest
            # As many columns as at rest, from where the panel is in this
            # frame, cut by the output's edge: blurred, if only partly at
            # the edge (the blur there reads the pixels it has), but for its
            # right edge and the columns that read past it (4). Without the
            # travel the 12 and more right of where it rests show the
            # stripes.
            unblurred = [x for x in range(blurred[0], min(blurred[0] + span, len(cols)))
                         if cols[x] > self.PARTIAL]
            self.assertLessEqual(len(unblurred), 4, f"frame {number}: the panel without blur at columns "
                                                    f"{unblurred} ({[cols[x] for x in unblurred]})")
            sliding += 1
        self.assertGreater(sliding, 0, "no capture landed while the panel was sliding")


# Vela Expressive's shell (themes/vela-expressive.conf is not shipped yet):
# its keys in a theme of the session's own, as docs/theme-system.md's variant
# contract asks of a variant.
EXPRESSIVE_THEME = ("# Vela Test Expressive: the shell's expressive variants\n"
                    "schema-version=1\n"
                    "controls-variant=expressive\n"
                    "motion-variant=expressive\n"
                    "color-source=wallpaper\n"
                    "quicksettings-variant=expressive\n"
                    "notifications-variant=expressive\n"
                    "startmenu-variant=expressive\n")
# The QML the variants touch: a warning from them in the log fails a test.
EXPRESSIVE_QML = ("QsTile.qml", "QuickSettingsTile.qml", "QuickSettings.qml", "StartMenu.qml", "AppTile.qml",
                  "NotificationCenter.qml", "NotificationList.qml", "NotificationToast.qml",
                  "NotificationPopups.qml", "SmallButton.qml", "Styles.qml")


class BarContrast(test_shell.RealShell):
    """Check the final bar and button pixels on both sides of a live theme change."""

    def check_mode(self, light):
        mode = "light" if light else "dark"
        other = "dark" if light else "light"
        shell = os.path.join(self.vela.env["XDG_CONFIG_HOME"], "Vela", "vela-shell.conf")
        with open(shell + ".tmp", "w") as file:
            file.write(f"[appearance]\nshellTheme={other}\nappTheme={mode}\n")
        os.replace(shell + ".tmp", shell)
        path = self.vela.config_path("themes/contrast.conf")
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(self.vela.config_path(), "w") as conf:
            conf.write("theme=contrast\n")

        def change(keys):
            with open(path + ".tmp", "w") as file:
                file.write(keys)
            os.replace(path + ".tmp", path)

        def bar(image, window):
            return image.at(window["x"] + window["w"] - 150, window["y"] + 16)

        def bars():
            image = self.vela.pixels()
            return [bar(image, w) for w in self.windows]

        def wait(expected):
            self.vela.wait_for(lambda _: bars() == expected, read_state=False,
                               what=f"{mode} active and inactive backgrounds {expected}")

        good = (255, 254, 253) if light else (8, 15, 25)
        readable = f"{mode}.background=#{bytes(good).hex()}\n"
        change(readable)
        wait([good, good])
        change("schema-version=1\n")
        self.vela.wait_for(lambda _: good not in bars(), read_state=False, what="both standard Mica fills")
        mica = bars()
        self.assertNotEqual(*mica)
        for key in ("background", "surfaceBase"):
            with self.subTest(key=key):
                variant = "controls-variant=expressive\n" if key == "surfaceBase" else ""
                change(variant + readable.replace("background", key))
                wait([good, good])
                wrong = "000000" if light else "ffffff"
                change(variant + f"{mode}.{key}=#{wrong}\n")
                wait(mica)
                self.check_ink(light)

    def check_ink(self, light):
        direction = -1 if light else 1

        def check(image, x, y, width, background, sign):
            # Include the partially covered pixels at the glyph edges. Look
            # for ink on the expected side of the measured fill.
            delta = max(sign * (sum(image.at(i, j)) - sum(background))
                        for i in range(x, x + width) for j in range(y - 6, y + 7))
            self.assertGreater(delta, 60)

        for window in self.windows:
            x = window["x"] + window["w"]
            y = window["y"] + 16
            image = self.vela.pixels()
            fill = image.at(x - 150, y)
            check(image, window["x"] + 40, y, 120, fill, direction)
            for offset in (115, 69, 23):
                center = x - offset
                check(image, center - 6, y, 13, fill, direction)
                self.vela.input("move", center, y)
                time.sleep(0.25)
                hovered = self.vela.pixels()
                hover = hovered.at(center - 12, y)
                self.assertNotEqual(hover, fill)
                if offset == 23:
                    self.assertTrue(hover[0] > 170 and hover[1] < 65, hover)
                check(hovered, center - 6, y, 13, hover, 1 if offset == 23 else direction)
            self.vela.input("move", x - 200, y + 140)
            time.sleep(0.25)

    def test_title_and_buttons_follow_the_apps_mode(self):
        first = self.vela.open_focused(decorated=True, title="Window title")
        self.vela.keys("super+Left")
        second = self.vela.open_focused(decorated=True, title="Window title")
        self.vela.keys("super+Right")
        self.vela.wait_still(second)
        state = self.vela.state()
        self.windows = [state.window(second), state.window(first)]
        for light in (False, True):
            with self.subTest(light=light):
                self.check_mode(light)


class ExpressiveShell(test_shell.RealShell):
    """Start, quick settings and the notification center with their
    expressive variants: they open and close, Start launches from the
    keyboard, a tile toggles with Enter, the blur stays behind each panel."""

    # No system bus: no Wi-Fi, Bluetooth or power profile of this machine's
    # among the tiles, so the keys below reach Night light, whose state the
    # compositor reports.
    shell_env = {"DBUS_SYSTEM_BUS_ADDRESS": "unix:path=/nonexistent/vela-test-system-bus"}

    def use_expressive_theme(self):
        themes = os.path.join(self.vela.env["XDG_CONFIG_HOME"], "vela", "themes")
        os.makedirs(themes, exist_ok=True)
        with open(os.path.join(themes, "vela-test-expressive.conf"), "w") as file:
            file.write(EXPRESSIVE_THEME)
        with open(self.vela.config_path(), "w") as conf:
            conf.write("theme=vela-test-expressive\n")
        self.vela.command("reload-config")
        time.sleep(1.5) # the shell rereads the theme

    def assert_clean_log(self):
        warnings = [line for line in self.vela.log_text().splitlines()
                    if any(f"{name}:" in line for name in EXPRESSIVE_QML)]
        self.assertEqual(warnings, [], "QML warnings from the expressive variants")

    def test_panels_open_and_close_with_blur(self):
        # Quick settings' tiles are two to a row, 56 high: its window differs
        # from the default look's.
        with self.input_session() as send:
            default = self.open_panel(send, "super+a", "vela-quick-settings")
            self.close_panel(send, "vela-quick-settings")
        self.use_expressive_theme()
        with self.input_session() as send:
            for key, namespace in (("super", "vela-start-menu"), ("super+a", "vela-quick-settings"),
                                   ("super+n", "vela-notification-center")):
                with self.subTest(panel=namespace):
                    layer = self.open_panel(send, key, namespace)
                    time.sleep(1.0) # at rest
                    if namespace == "vela-quick-settings":
                        self.assertNotEqual(layer["h"], default["h"], "quick settings kept the default tiles")
                    # The blur is asked for the panel at rest, rounded like
                    # it (a region of many rectangles): it spans the panel,
                    # its shadow's room on the left (and on the right for
                    # Start, 12 for the others), 12 above the window's bottom
                    # (the taskbar).
                    regions = PanelBlur.blur_regions(self, namespace)
                    self.assertTrue(regions and regions[-1], f"{namespace} has no blur region")
                    rects = regions[-1]
                    x0, y0 = min(r[0] for r in rects), min(r[1] for r in rects)
                    x1, y1 = max(r[0] + r[2] for r in rects), max(r[1] + r[3] for r in rects)
                    start = namespace == "vela-start-menu"
                    self.assertEqual(x1 - x0, 640 if start else 360)
                    self.assertEqual(layer["w"] - x1, x0 if start else 12)
                    self.assertEqual(y1, layer["h"] - 12)
                    self.assertGreaterEqual(y0, 0)
                    area = sum(r[2] * r[3] for r in rects)
                    self.assertGreater(area, 0.9 * (x1 - x0) * (y1 - y0), f"{namespace}'s blur doesn't cover it")
                    self.close_panel(send, namespace)
        self.check_desktop()
        self.assert_clean_log()

    def test_notifications_of_one_app_in_the_center(self):
        self.use_expressive_theme()
        for summary in ("First", "Second", "Third"):
            self.send_notification(summary)
        with self.input_session() as send:
            center = self.open_panel(send, "super+n", "vela-notification-center")
            time.sleep(1.0)
            self.assertGreater(center["h"], 300)
            self.close_panel(send, "vela-notification-center")
        self.check_desktop()
        self.assert_clean_log()

    def test_start_launches_from_the_keyboard(self):
        applications = os.path.join(self.vela.env["XDG_DATA_HOME"], "applications")
        os.makedirs(applications, exist_ok=True)
        marker = os.path.join(self.vela.directory, "launched-probe")
        with open(os.path.join(applications, "vela-expressive-probe.desktop"), "w") as file:
            file.write(f"[Desktop Entry]\nType=Application\nName=Expressive Probe\nExec=/usr/bin/touch {marker}\n")
        self.use_expressive_theme()
        with self.input_session() as send:
            self.open_panel(send, "super", "vela-start-menu")
            send("type", "Expressive Probe", "sleep", 800, "key", "Return")
            self.vela.wait_for(lambda _: os.path.exists(marker), timeout=8, read_state=False,
                               what="the app launched from Start")
            self.vela.wait_for(lambda s: not self.mapped(s, "vela-start-menu"), timeout=5, what="Start closed")
        self.check_desktop()
        self.assert_clean_log()

    def test_a_tile_toggles_with_enter(self):
        self.use_expressive_theme()
        self.assertFalse(self.vela.query("accessibility")["nightLight"])
        with self.input_session() as send:
            self.open_panel(send, "super+a", "vela-quick-settings")
            # Without Wi-Fi the network's tile first, then Night light.
            send("key", "Tab", "sleep", 200, "key", "Tab", "sleep", 200, "key", "Return", "sleep", 300)
            self.vela.wait_for(lambda _: self.vela.query("accessibility")["nightLight"], timeout=5,
                               read_state=False, what="Night light on")
            self.assertTrue(self.mapped(self.vela.state(), "vela-quick-settings"), "a tile closed quick settings")
            send("key", "Return", "sleep", 300)
            self.vela.wait_for(lambda _: not self.vela.query("accessibility")["nightLight"], timeout=5,
                               read_state=False, what="Night light off")
            self.close_panel(send, "vela-quick-settings")
        self.check_desktop()
        self.assert_clean_log()

    def test_style_files_on_the_default_theme(self):
        # themes/startmenu/expressive.conf and themes/notifications/
        # expressive.conf, chosen as styles over Vela Official: the variants
        # alone, in a theme of Fluent controls and acrylic panels.
        with self.input_session() as send:
            default = self.open_panel(send, "super+a", "vela-quick-settings")
            self.close_panel(send, "vela-quick-settings")
        self.use_checkout_themes()
        with open(self.vela.config_path(), "w") as conf:
            conf.write("theme=vela\nstartmenu-style=expressive\nnotifications-style=expressive\n")
        self.vela.command("reload-config")
        time.sleep(1.5) # the shell rereads the styles
        self.send_notification("Grouped")
        with self.input_session() as send:
            for key, namespace in (("super", "vela-start-menu"), ("super+a", "vela-quick-settings"),
                                   ("super+n", "vela-notification-center")):
                with self.subTest(panel=namespace):
                    layer = self.open_panel(send, key, namespace)
                    time.sleep(1.0) # at rest
                    if namespace == "vela-quick-settings":
                        self.assertNotEqual(layer["h"], default["h"], "the style kept the default tiles")
                    # The blur at rest spans the panel, as with the theme.
                    regions = PanelBlur.blur_regions(self, namespace)
                    self.assertTrue(regions and regions[-1], f"{namespace} has no blur region")
                    rects = regions[-1]
                    x0, x1 = min(r[0] for r in rects), max(r[0] + r[2] for r in rects)
                    self.assertEqual(x1 - x0, 640 if namespace == "vela-start-menu" else 360)
                    self.close_panel(send, namespace)
            # A tile of the style turns Night light on and off from the keyboard.
            self.assertFalse(self.vela.query("accessibility")["nightLight"])
            self.open_panel(send, "super+a", "vela-quick-settings")
            send("key", "Tab", "sleep", 200, "key", "Tab", "sleep", 200, "key", "Return", "sleep", 300)
            self.vela.wait_for(lambda _: self.vela.query("accessibility")["nightLight"], timeout=5,
                               read_state=False, what="Night light on")
            send("key", "Return", "sleep", 300)
            self.vela.wait_for(lambda _: not self.vela.query("accessibility")["nightLight"], timeout=5,
                               read_state=False, what="Night light off")
            self.close_panel(send, "vela-quick-settings")
        self.check_desktop()
        self.assert_clean_log()


class SharedPanelWindows(test_shell.RealShell):
    """Reuse only a hidden full-size surface with compatible layer settings."""

    shell_env = PanelGraphics.shell_env
    compositor_env = {"VELA_SCALE": "HEADLESS-1=1,HEADLESS-2=1.5"}
    TASK = "vela-task-view"
    ASSIST = "vela-snap-assist"

    def cycle(self, send, key, name, output=None):
        offset = len(self.vela.log_text())
        send("key", key)
        state = self.vela.wait_for(lambda s: self.mapped(s, name) and s["focusedLayer"] == name,
                                   what=f"{name} with keyboard focus")
        layer = self.layer(state, name)
        if output is not None:
            self.assertEqual(layer["output"], output)
        send("sleep", 300, "key", "Escape")
        self.vela.wait_for(lambda s: not self.mapped(s, name) and s["focused"], what=f"{name} dismissed")
        self.check_desktop()
        log = self.vela.log_text()[offset:]
        surface = test_shell.QtShell.reopen_trace(self, log, name)
        if name in (self.TASK, self.ASSIST):
            w, h = layer["w"], layer["h"]
            expected = (0, 0, w, h) if name == self.TASK else ((w + 1) // 2 + 4, 4, w // 2 - 8, h - 8)
            self.assertEqual(PanelBlur.blur_regions(self, name)[-1], [expected])
        return surface

    def test_previews_share_one_surface_and_release_once(self):
        self.vela.open_window(401, 301)
        self.vela.open_focused(640, 360)
        offset = len(self.vela.log_text())
        with self.input_session() as send:
            task = self.cycle(send, "super+Tab", self.TASK)
            self.assertEqual(self.cycle(send, "super+Left", self.ASSIST), task)
            self.assertEqual(self.cycle(send, "super+Tab", self.TASK), task)
            self.assertNotIn(f"wl_surface{task}.destroy()", self.vela.log_text()[offset:])
            self.vela.wait_for_log("workspace previews released its graphics", timeout=15)
            log = self.vela.log_text()[offset:]
            self.assertEqual(log.count(f"wl_surface{task}.destroy()"), 1)
            self.assertEqual(log.count("workspace previews released its graphics"), 1)
            self.cycle(send, "super+Tab", self.TASK)

    def test_menu_overlays_share_a_different_surface(self):
        self.vela.open_focused(640, 360, decorated=True)
        with self.input_session() as send:
            task = self.cycle(send, "super+Tab", self.TASK)
            menu = self.cycle(send, "alt+space", "vela-context-menu")
            self.assertNotEqual(menu, task)
            self.assertEqual(self.cycle(send, "super+z", "vela-snap-layouts"), menu)
            self.assertEqual(self.cycle(send, "alt+space", "vela-context-menu"), menu)

    def test_a_window_menu_can_overlap_snap_layouts(self):
        window = self.vela.open_focused(640, 360, decorated=True)
        layout, menu = "vela-snap-layouts", "vela-context-menu"
        with self.input_session() as send:
            send("key", "super+z")
            self.vela.wait_for(lambda s: s["focusedLayer"] == layout, what="Snap Layouts has focus")
            self.shell_command(f"window-menu {window} HEADLESS-1 320 180 0 1 1")
            self.vela.wait_for(lambda s: s["focusedLayer"] == menu and self.mapped(s, layout),
                               what="window menu above Snap Layouts")
            send("key", "Escape")
            self.vela.wait_for(lambda s: not self.mapped(s, menu) and s["focusedLayer"] == layout,
                               what="focus returned to Snap Layouts")
            send("key", "Escape")
            self.vela.wait_for(lambda s: not self.mapped(s, layout) and s["focused"] == window,
                               what="focus returned to the window")
        self.check_desktop()

    def test_alternating_displays_keep_one_surface_each_after_the_first_move(self):
        window = self.vela.open_focused(640, 360, decorated=True)
        self.vela.command("test-output add 1920x1080")
        state = self.vela.wait_for(lambda s: len(s["outputs"]) == 2, what="two displays")
        second = next(o for o in state["outputs"] if o["name"] == "HEADLESS-2")
        self.assertEqual(second["scale"], 1.5)
        layout = "vela-snap-layouts"
        with self.input_session() as send:
            def on_first():
                return self.cycle(send, "alt+space", "vela-context-menu", "HEADLESS-1")

            def on_second(replacing=None):
                start = len(self.vela.log_text())
                self.shell_command(f"snap-layouts {window} HEADLESS-2 320 180 1")
                state = self.vela.wait_for(lambda s: s["focusedLayer"] == layout, what="Snap Layouts has focus")
                layer = self.layer(state, layout)
                self.assertEqual(layer["output"], second["name"])
                self.assertEqual((layer["w"], layer["h"]), (second["w"], second["h"]))
                if replacing:
                    self.assertIn(f"wl_surface{replacing}.destroy()", self.vela.log_text()[start:])
                    # The retention period starts on hide, not on the move.
                    time.sleep(PanelGraphics.KEPT + 1)
                send("key", "Escape")
                self.vela.wait_for(lambda s: not self.mapped(s, layout), what="Snap Layouts closed")
                return test_shell.QtShell.reopen_trace(self, self.vela.log_text()[start:], layout)

            # A one-way move keeps a single device. A return trip should stop
            # replacing the swapchain on every subsequent change of display.
            menu = on_first()
            other = on_second(replacing=menu)
            offset = len(self.vela.log_text())
            first = on_first()
            self.assertNotEqual(first, other)
            for _ in range(2):
                self.assertEqual(on_second(), other)
                self.assertEqual(on_first(), first)
            log = self.vela.log_text()[offset:]
            for surface in (first, other):
                self.assertNotIn(f"wl_surface{surface}.destroy()", log)
            self.vela.wait_for(lambda _: self.vela.log_text()[offset:].count("menu overlays released its graphics") == 2,
                               timeout=15, read_state=False, what="both menu windows released")
            for surface in (first, other):
                self.assertEqual(self.vela.log_text()[offset:].count(f"wl_surface{surface}.destroy()"), 1)
        self.check_desktop()

    def test_a_visible_assist_keeps_its_own_surface(self):
        self.vela.open_window(401, 301)
        self.vela.open_focused(640, 360)
        with self.input_session() as send:
            send("key", "super+Left")
            self.vela.wait_for(lambda s: s["focusedLayer"] == self.ASSIST, what="Snap Assist has focus")
            self.shell_command("task-view")
            self.vela.wait_for(lambda s: s["focusedLayer"] == self.TASK and not self.mapped(s, self.ASSIST),
                               what="Task View has focus and Snap Assist lost focus")
            log = self.vela.log_text()
            def surface(name):
                return re.findall(rf'get_layer_surface\(.*?wl_surface[@#](\d+).*?"{name}"', log)[-1]
            self.assertNotEqual(surface(self.TASK), surface(self.ASSIST))
            send("key", "Escape")
            self.vela.wait_for(lambda s: not self.mapped(s, self.TASK) and s["focused"], what="client has focus")
        self.check_desktop()


if __name__ == "__main__":
    unittest.main()
