# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""How the real Qt shell's panels look and what they cost: graphics memory
released by hidden panels, the blur behind them while they move, the
expressive theme's variants.

One of the real shell's modules (RealShell in test_shell.py sets it up), so
each stays well within its CTest timeout.
"""

import configparser
import os
import re
import shlex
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


@unittest.skipUnless(os.path.exists(SHELL), "vela-shell not built (VELA_BUILD_SHELL=OFF)")
class PanelGraphics(test_shell.RealShell):
    """A hidden panel keeps its QRhi for 10 s, then gives it back
    (docs/shell-graphics-memory.md)."""

    shell_env = {"QT_LOGGING_RULES": "vela.shell.panels.debug=true"}
    KEPT = 10 # panelGraphicsKept in shell/src/main.cpp
    NC = "vela-notification-center"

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
        effect = re.findall(r'get_background_effect\(new id ext_background_effect_surface_v1[@#](\d+), '
                            rf'wl_surface[@#]{surface}\)', log)[-1]
        start = log.rindex(f"ext_background_effect_surface_v1#{effect}, wl_surface#{surface}")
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


class OrbitShell(test_shell.RealShell):
    """The shipped Orbit theme and its two independent styles."""

    shell_env = {"DBUS_SYSTEM_BUS_ADDRESS": "unix:path=/nonexistent/vela-test-system-bus",
                 "PIPEWIRE_REMOTE": "vela-no-audio", "VELA_STILL": "2026-01-14T10:30:00"}
    compositor_env = {"VELA_LOCK": f"{shlex.quote(test_shell.tool('vela-testlock'))} 700"}
    shell_settings = ("[taskbar]\nposition=left\n[start]\npinned=shared.desktop, vela-orbit-probe.desktop\n"
                      "orbitPinned=vela-orbit-probe.desktop\n")

    def prepare_shell(self):
        self.use_checkout_themes()
        with open(self.vela.config_path(), "w") as conf:
            conf.write("theme=vela-orbit\n")
        applications = os.path.join(self.vela.env["XDG_DATA_HOME"], "applications")
        os.makedirs(applications, exist_ok=True)
        self.marker = os.path.join(self.vela.directory, "orbit-launched")
        with open(os.path.join(applications, "vela-orbit-probe.desktop"), "w") as file:
            file.write("[Desktop Entry]\nType=Application\nName=Orbit Probe\nCategories=Development;\n"
                       f"Exec=/usr/bin/touch {self.marker}\nIcon=application-x-executable\n")

    def assert_clean(self):
        self.check_desktop()
        warnings = [line for line in self.vela.log_text().splitlines()
                    if re.search(r"/(Orbit\w+|NotificationPopups|NotificationList|QuickSettings|CalendarMonth|"
                                 r"Taskbar|TaskbarApps|StartMenu|Styles)\.qml:", line)]
        self.assertEqual(warnings, [])

    def use(self, text, size):
        with open(self.vela.config_path(), "w") as conf:
            conf.write(text)
        self.vela.command("reload-config")

        def settled(state):
            bar = self.layer(state, "vela-taskbar")
            return bar and (bar["w"], bar["h"]) == size

        self.vela.wait_for(settled, timeout=8, what=f"taskbar resized to {size}")

    def test_islands_and_overview_follow_their_own_style(self):
        bar = self.layer(self.vela.state(), "vela-taskbar")
        self.assertEqual((bar["y"], bar["w"], bar["h"]), (0, 1920, 64))
        with self.input_session() as send:
            menu = self.open_panel(send, "super", "vela-start-menu")
            self.assertEqual((menu["x"], menu["y"], menu["w"], menu["h"]), (0, 64, 1920, 1016))
            # The second level and All apps both go back to the ring.
            send("keydown", "Shift_L", "key", "s", "keyup", "Shift_L", "sleep", 150,
                 "key", "Escape", "sleep", 350)
            self.assertTrue(self.mapped(self.vela.state(), "vela-start-menu"))
            send("move", 960, 558, "click", "sleep", 250, "key", "Escape", "sleep", 350)
            self.assertTrue(self.mapped(self.vela.state(), "vela-start-menu"))
            send("keydown", "Shift_L", "key", "q", "keyup", "Shift_L")
            self.vela.wait_for(lambda _: os.path.exists(self.marker), timeout=6, read_state=False,
                               what="the first pin launched from the ring")
            self.vela.wait_for(lambda s: not self.mapped(s, "vela-start-menu"), what="Start closed")
            self.use("theme=vela\nstartmenu-style=orbit\n", (56, 1080))
            menu = self.open_panel(send, "super", "vela-start-menu")
            self.assertEqual((menu["x"], menu["w"], menu["h"]), (56, 1864, 1080))
            self.close_panel(send, "vela-start-menu")
            self.use("theme=vela\ntaskbar-style=orbit\n", (1920, 64))
            menu = self.open_panel(send, "super", "vela-start-menu")
            self.assertLess(menu["w"], 1000)
            self.close_panel(send, "vela-start-menu")
            self.use("theme=vela\n", (56, 1080))
            self.use("theme=vela-orbit\n", (1920, 64))
            send("move", 42, 32, "sleep", 300, "click")
            self.vela.wait_for(lambda s: self.mapped(s, "vela-start-menu"), what="Start uncovered after a side bar")
            self.close_panel(send, "vela-start-menu")
        self.assert_clean()

    def test_switching_to_orbit_clears_the_previous_footer(self):
        self.use("theme=vela\n", (56, 1080))
        with self.input_session() as send:
            self.open_panel(send, "super", "vela-start-menu")
            # Open Power with no action selected. Its hidden menu must not
            # swallow Escape after the ring replaces the old layout.
            send("key", "shift+Tab", "sleep", 160, "key", "Return", "sleep", 250)
            self.use("theme=vela-orbit\n", (1920, 64))
            self.vela.wait_for(lambda s: (menu := self.layer(s, "vela-start-menu")) and menu["w"] == 1920,
                               what="ring on the open Start menu")
            self.close_panel(send, "vela-start-menu")
        self.assert_clean()

    def test_unpin_on_ring_keeps_the_other_start_pins(self):
        path = os.path.join(self.vela.env["XDG_CONFIG_HOME"], "Vela", "vela-shell.conf")

        def pins():
            settings = configparser.RawConfigParser()
            settings.read(path)
            return settings["start"]

        with self.input_session() as send:
            self.open_panel(send, "super", "vela-start-menu")
            send("sleep", 450, "move", 737, 429, "sleep", 100, "click", "right")
            self.vela.wait_for(lambda s: self.mapped(s, "vela-context-menu"), what="first pin menu")
            send("sleep", 250, "key", "u")
            self.vela.wait_for(lambda _: "vela-orbit-probe.desktop" not in pins()["orbitPinned"],
                               read_state=False, what="unpinned from the ring")
            self.assertEqual(pins()["pinned"], "shared.desktop, vela-orbit-probe.desktop")
        self.assert_clean()

    def set_islands(self, edge, compact):
        path = os.path.join(self.vela.env["XDG_CONFIG_HOME"], "Vela", "vela-shell.conf")
        with open(path) as file:
            lines = [line for line in file.read().splitlines() if not line.startswith(("orbitPosition=", "orbitCompact="))]
        lines.insert(lines.index("[taskbar]") + 1, f"orbitPosition={edge}\norbitCompact={int(compact)}")
        with open(path + ".new", "w") as file:
            file.write("\n".join(lines) + "\n")
        os.replace(path + ".new", path)
        height = 44 if compact else 64
        top = 0 if edge == "top" else 1080 - height
        self.vela.wait_for(lambda s: (bar := self.layer(s, "vela-taskbar")) and (bar["y"], bar["h"]) == (top, height),
                           what=f"Orbit at {edge}, height {height}")

    def test_unified_orbit_panel(self):
        """Both islands and both shortcuts use the right panel, including history."""
        panel = "vela-quick-settings"
        center = "vela-notification-center"
        with self.input_session() as send:
            for x in (960, 1884):  # clock, network
                send("move", x, 32, "sleep", 160, "click", "sleep", 450)
                state = self.vela.wait_for(lambda s: self.mapped(s, panel), what="Orbit panel from taskbar")
                self.assertFalse(self.mapped(state, center))
                window = self.layer(state, panel)
                self.assertEqual((window["x"] + window["w"], window["y"]), (1920, 64))
                self.close_panel(send, panel)
            send("move", 300, 400)
            for summary in ("First item", "Second item"):
                self.send_notification(summary)
            history = self.open_panel(send, "super+n", panel)
            self.assertFalse(self.mapped(self.vela.state(), center))
            self.vela.wait_for(lambda s: not self.mapped(s, "vela-notifications"), what="popups collected")
            # Header below two 62-unit rows, then the first history card.
            top = history["y"] + 12
            send("move", 1640, top + 225, "click", "right")
            self.vela.wait_for(lambda s: (p := self.layer(s, panel)) and p["h"] < history["h"],
                               what="dismissing a history item shrank the combined panel")
            self.close_panel(send, panel)
            controls = self.open_panel(send, "super+a", panel)
            self.assertEqual((controls["x"], controls["y"]), (history["x"], history["y"]))
            # The calendar opens in place. Escape backs out before closing.
            send("move", 1846, top + 172, "click", "sleep", 450)
            self.vela.wait_for(lambda s: (p := self.layer(s, panel)) and p["h"] > controls["h"],
                               what="calendar in Orbit panel")
            send("key", "Escape", "sleep", 450)
            self.vela.wait_for(lambda s: (p := self.layer(s, panel)) and p["h"] == controls["h"],
                               what="back from calendar")
            # Open and dismiss the power menu without invoking a command.
            room = controls["w"] - 372
            footer = controls["y"] + controls["h"] - room - 24
            send("move", 1881, footer, "click", "sleep", 400)
            self.vela.wait_for(lambda s: self.mapped(s, "vela-context-menu") and self.mapped(s, panel),
                               what="Power opens over the panel")
            self.close_panel(send, "vela-context-menu")
            self.close_panel(send, panel)
            self.use("theme=vela\n", (56, 1080))
            self.open_panel(send, "super+n", center)
            self.assertFalse(self.mapped(self.vela.state(), panel))
            self.close_panel(send, center)
        self.assert_clean()

    def test_moving_and_resizing_the_islands(self):
        with self.input_session() as send:
            self.open_panel(send, "super", "vela-start-menu")
            for position, compact in (("bottom", False), ("top", True), ("bottom", True)):
                self.set_islands(position, compact)
                height = 44 if compact else 64
                area = (height if position == "top" else 0, 1080 - height)
                self.vela.wait_for(lambda s: (menu := self.layer(s, "vela-start-menu"))
                                   and (menu["y"], menu["h"]) == area, what="Start fits beside the islands")
            self.close_panel(send, "vela-start-menu")
            send("move", 300, 400)
            self.send_notification("Orbit")
            self.vela.wait_for(lambda s: (popup := self.layer(s, "vela-notifications"))
                               and popup["y"] + popup["h"] == 1076 and popup["x"] * 2 + popup["w"] == 1920
                               and popup["w"] == 398 and 54 <= popup["h"] < 100,
                               what="notification replaces the compact clock")
            send("move", 960, 1058)
            self.vela.wait_for(lambda s: (popup := self.layer(s, "vela-notifications"))
                               and popup["y"] + popup["h"] == 1076 and popup["x"] * 2 + popup["w"] == 1920
                               and popup["w"] == 430 and popup["h"] >= 112,
                               what="hover expands the notification toward the desktop")
            send("move", 300, 400, "keydown", "super")
            self.vela.wait_for(lambda s: (popup := self.layer(s, "vela-notifications"))
                               and popup["y"] + popup["h"] <= 1036,
                               what="numbered buttons stay outside the input surface")
            send("keydown", "Shift_L", "keyup", "Shift_L", "keyup", "super")
            self.use("theme=vela\n", (56, 1080))
            self.use("theme=vela-orbit\n", (1920, 44))
            self.assertEqual(self.layer(self.vela.state(), "vela-taskbar")["y"], 1036)
        self.assert_clean()

    def test_search_and_switch_to_a_real_window(self):
        window = self.vela.open_window(app_id="orbit-source", title="Orbit document")

        def outlined():
            # The left edge of the first preview is 4.6% of the output
            # width. Sample outside its pixels, away from the caption.
            image = self.vela.pixels()
            edge = round(image.width * 0.046)
            samples = [image.at(x, y) for x in range(edge - 10, edge) for y in range(470, 611, 10)]
            return sum(r > 125 and r > g + 25 and g > b + 60 for r, g, b in samples) >= 30

        with self.input_session() as send:
            self.open_panel(send, "super", "vela-start-menu")
            send("move", 960, 558, "type", "doc")
            self.vela.wait_for(lambda _: outlined(), read_state=False, what="gold outline on a matching preview")
            send("key", "Escape", "sleep", 350)
            self.assertFalse(outlined())
            self.assertTrue(self.mapped(self.vela.state(), "vela-start-menu"))
            send("keydown", "Shift_L", "key", "1", "keyup", "Shift_L")
            self.vela.wait_for(lambda s: s["focused"] == window and not self.mapped(s, "vela-start-menu"),
                               what="Shift+1 chose the window")
            self.open_panel(send, "super", "vela-start-menu")
            send("type", "Orbit Probe", "sleep", 500, "key", "Return")
            self.vela.wait_for(lambda _: os.path.exists(self.marker), timeout=6, read_state=False,
                               what="the normal Start search launched the app")
        self.assert_clean()

    def test_keyboard_visits_desktops_and_limits_previews_to_one(self):
        first = self.vela.open_window(app_id="orbit-one")
        self.vela.command("workspace new")
        with self.input_session() as send:
            self.open_panel(send, "super", "vela-start-menu")
            # Backtab from the center reaches the last desktop.
            send("keydown", "Shift_L", "key", "Tab", "keyup", "Shift_L", "key", "Return")
            self.vela.wait_for(lambda s: s["workspace"] == 1 and not self.mapped(s, "vela-start-menu"),
                               what="second desktop chosen with Backtab")
            self.open_panel(send, "super", "vela-start-menu")
            send("sleep", 450, "keydown", "Shift_L", "key", "1", "keyup", "Shift_L", "sleep", 300)
            self.assertTrue(self.mapped(self.vela.state(), "vela-start-menu"))
            self.assertEqual(self.vela.state()["workspace"], 1)
            send("key", "Left", "key", "Left", "key", "Return")
            self.vela.wait_for(lambda s: s["workspace"] == 0 and not self.mapped(s, "vela-start-menu"),
                               what="back to the desktop with one window")
            self.open_panel(send, "super", "vela-start-menu")
            send("sleep", 450, "keydown", "Shift_L", "key", "1", "keyup", "Shift_L")
            self.vela.wait_for(lambda s: s["focused"] == first and not self.mapped(s, "vela-start-menu"),
                               what="original window chosen")
        self.assert_clean()

    def test_running_app_and_shortcuts_while_searching(self):
        probe = self.vela.open_window(app_id="vela-orbit-probe", title="First document")
        other = self.vela.open_window(app_id="orbit-other", title="Second document")
        with self.input_session() as send:
            for keys, window in ((("type", "orbit probe", "key", "Return"), probe),
                                 (("type", "second", "key", "shift+2"), other),
                                 (("type", "second", "key", "shift+q"), probe),
                                 (("key", "Return", "key", "shift+2"), other),
                                 (("key", "Return", "key", "Down", "key", "Return"), probe),
                                 (("key", "shift+q"), probe)):
                self.open_panel(send, "super", "vela-start-menu")
                send(*keys)
                self.vela.wait_for(lambda s: s["focused"] == window and not self.mapped(s, "vela-start-menu"),
                                   what=f"existing window via {keys}")
            self.assertFalse(os.path.exists(self.marker), "a running probe was launched again")
        self.assert_clean()

    def test_orbit_power_and_lock(self):
        with self.input_session() as send:
            self.open_panel(send, "super", "vela-start-menu")
            # Power, then Escape, must leave the ring open.
            send("move", 1886, 1050, "sleep", 120, "click", "sleep", 200, "key", "Escape", "sleep", 300)
            self.assertTrue(self.mapped(self.vela.state(), "vela-start-menu"))
            # Lock is the last result, after any matching Settings pages.
            send("type", "lock", "sleep", 200, "key", "Tab", "key", "Up", "key", "Return", "sleep", 300)
            self.assertFalse(self.vela.state()["locked"])
            self.assertTrue(self.mapped(self.vela.state(), "vela-start-menu"))
            send("key", "Return")
            self.vela.wait_for(lambda s: s["locked"], what="confirmed lock with the test locker")
            self.vela.wait_for(lambda s: not s["locked"], what="test locker finished")
        self.assert_clean()

    def test_task_view_after_an_orbit_preview(self):
        # A cached thumbnail from Orbit must not resize a Task View card
        # while Qt is still building it. Each surface gets its own capture.
        self.vela.open_window(880, 620, app_id="orbit-document", title="Orbit document")

        def shows_pattern(_):
            # vela-pattern's red and green bands distinguish the rendered
            # image from the fallback icon and the dimmed desktop behind it.
            image = self.vela.pixels()
            pixels = [image.at(x, y) for y in range(0, image.height, 12) for x in range(0, image.width, 12)]
            red = sum(r > 170 and g < 58 and b < 85 for r, g, b in pixels)
            green = sum(g > 170 and r < 58 and b < 85 for r, g, b in pixels)
            return min(red, green) >= 10

        with self.input_session() as send:
            for key, panel in (("super", "vela-start-menu"), ("super+Tab", "vela-task-view")):
                self.open_panel(send, key, panel)
                self.vela.wait_for(shows_pattern, read_state=False, what=f"{panel} preview")
                self.close_panel(send, panel)
        warnings = [line for line in self.vela.log_text().splitlines() if "/TaskView.qml:" in line]
        self.assertEqual(warnings, [])
        self.assert_clean()

    def test_overview_on_a_second_fractional_output(self):
        for transform, scale in (("normal", 1.25), ("90", 1.5)):
            output = self.secondary_output(transform, scale, "right")
            # vela-input takes the current layout at startup.
            with self.input_session() as send:
                for edge, compact in (("top", False), ("bottom", True)):
                    self.set_islands(edge, compact)
                    y = 32 if edge == "top" else output["h"] - 22
                    send("move", output["x"] + 42, output["y"] + y, "sleep", 300, "click")
                    self.vela.wait_for(lambda s: self.mapped(s, "vela-start-menu"), what="Start on second monitor")
                    menu = self.layer(self.vela.state(), "vela-start-menu")
                    self.assertEqual(menu["output"], output["name"])
                    self.assertEqual((menu["x"], menu["y"], menu["w"], menu["h"]),
                                     (output["x"], output["y"] + (64 if edge == "top" else 0),
                                      output["w"], output["h"] - (44 if compact else 64)))
                    self.close_panel(send, "vela-start-menu")
        self.assert_clean()

    def test_six_previews_and_a_second_page(self):
        windows = [self.vela.open_window(app_id=f"orbit-{i}", title=f"Document {i}") for i in range(7)]
        before = self.vela.state()["readback"]

        def previews(count):
            def ready(state):
                stats = state["readback"]
                return stats["completed"] >= before["completed"] + count and stats["pending"] == 0

            stats = self.vela.wait_for(ready, what=f"{count} window previews")["readback"]
            self.assertEqual(stats["completed"], before["completed"] + count)
            self.assertEqual(stats["rejected"], before["rejected"])
            self.assertEqual(stats["failed"], before["failed"])

        with self.input_session() as send:
            self.open_panel(send, "super", "vela-start-menu")
            previews(6)
            send("key", "Page_Down")
            previews(7)
            send("keydown", "Shift_L", "key", "1", "keyup", "Shift_L")
            self.vela.wait_for(lambda s: s["focused"] == windows[-1] and not self.mapped(s, "vela-start-menu"),
                               what="the seventh window chosen on the second page")
        self.assert_clean()

    def drag_windows(self):
        source_log = self.vela.next_client_log()
        source = self.vela.open_window(command=[test_shell.tool("vela-pattern"), "--drag-source", "400", "300"])
        target_log = self.vela.next_client_log()
        target = self.vela.open_window(command=[test_shell.tool("vela-pattern"), "--drop-target", "400", "300"])
        self.vela.command(f"window {source} snap-left")
        self.vela.command(f"window {target} snap-right")
        self.vela.wait_for(lambda s: s.window(source)["snap"] and s.window(target)["snap"], what="two applications")
        self.vela.wait_still(source)
        self.vela.wait_still(target)
        return source_log, target_log, target

    def satellite_x(self, present=True, y=32):
        # Find the amber outline independently of the date format,
        # font metrics and icon theme.
        image = self.vela.pixels()
        accent = [x for x in range(990, 1220)
                  if image.at(x, y)[0] > 220 and image.at(x, y)[1] > 150 and image.at(x, y)[2] < 110]
        self.assertEqual(bool(accent), present, "Relay satellite visibility")
        return (min(accent) + max(accent)) // 2 if accent else None

    def hold_at_clock(self, send):
        send("move", 300, 400, "sleep", 200, "down", "sleep", 100, "move", 400, 380, "sleep", 100,
             "move", 960, 32, "sleep", 200, "up", "sleep", 300)
        return self.satellite_x()

    def test_held_text_is_cleared_on_lock_delete_and_theme_change(self):
        self.drag_windows()
        with self.input_session() as send:
            self.hold_at_clock(send)
            self.vela.command("lock")
            self.vela.wait_for(lambda s: s["locked"], what="test locker")
            self.vela.wait_for(lambda s: not s["locked"], what="test locker finished")
            send("sleep", 350)
            self.satellite_x(present=False)
            self.hold_at_clock(send)
            self.open_panel(send, "super", "vela-start-menu")
            send("key", "Delete", "sleep", 300)
            self.satellite_x(present=False)
            self.close_panel(send, "vela-start-menu")
            self.hold_at_clock(send)
            self.use("theme=vela\n", (56, 1080))
            self.use("theme=vela-orbit\n", (1920, 64))
            send("sleep", 350)
            self.satellite_x(present=False)
        self.assert_clean()

    def test_text_drag_via_clock(self):
        source_log, target_log, _ = self.drag_windows()
        with self.input_session() as send:
            x = self.hold_at_clock(send)
            self.vela.wait_for_client_log(source_log, lambda t: "drag-finished" in t, "clock accepted text")
            # A rejected drop keeps the text available for a second drag.
            for destination in (300, 1400):
                send("move", x, 32, "sleep", 200, "down", "sleep", 120, "move", x, 54, "sleep", 180,
                     "move", destination, 400, "sleep", 220, "up", "sleep", 350)
            self.vela.wait_for_client_log(target_log, lambda t: "vela-pattern: drop " in t, "client received the drop")
            self.satellite_x(present=False)
        self.assert_clean()

    def test_relay_survives_moving_to_the_compact_bottom_bar(self):
        _, target_log, _ = self.drag_windows()
        with self.input_session() as send:
            self.hold_at_clock(send)
            self.set_islands("bottom", True)
            send("sleep", 350)
            x = self.satellite_x(y=1058)
            send("move", x, 1058, "sleep", 200, "down", "sleep", 100, "move", x, 1040, "sleep", 200,
                 "move", 1400, 400, "sleep", 200, "up", "sleep", 350)
            self.vela.wait_for_client_log(target_log, lambda t: "vela-pattern: drop " in t, "drop from bottom bar")
            self.satellite_x(present=False, y=1058)
        self.assert_clean()

    def drag_through_ring(self, from_center):
        source_log, target_log, target = self.drag_windows()
        with self.input_session() as send:
            send("move", 300, 400, "sleep", 200, "down", "sleep", 100, "move", 400, 380, "sleep", 100,
                 "move", 42, 32)
            self.vela.wait_for(lambda s: self.mapped(s, "vela-start-menu"), what="drag opened the overview")
            send("sleep", 350, "move", 960, 558, "sleep", 200, "up", "sleep", 350)
            self.vela.wait_for_client_log(source_log, lambda t: "drag-finished" in t, "ring accepted the text")
            x, y = (960, 558) if from_center else (self.satellite_x(), 32)
            if not from_center:
                # The center can also pin an item with a click. Its drag
                # handler must not eat the click or start another drag.
                send("move", 960, 586, "sleep", 200, "click")
                self.vela.wait_for(lambda s: not self.mapped(s, "vela-start-menu"), what="held in the island")
                send("sleep", 300, "move", x, y, "sleep", 200, "click")
                self.vela.wait_for(lambda s: self.mapped(s, "vela-start-menu"), what="resumed from the island")
                send("sleep", 400)
            send("move", x, y, "sleep", 200, "down", "sleep", 100, "move", x, y + 24, "sleep", 200,
                 "move", 1650, 558)
            # Wayland keeps the drag grab until release.
            self.vela.wait_for(lambda s: not self.mapped(s, "vela-start-menu"), what="drag left the overview")
            send("move", 1400, 400, "sleep", 250, "up", "sleep", 350)
            self.vela.wait_for_client_log(target_log, lambda t: "vela-pattern: drop " in t, "drop in target app")
            self.vela.wait_for(lambda s: s["focused"] == target, what="second window activated")
            self.satellite_x(present=False)
        self.assert_clean()

    def test_pause_on_start_then_on_a_preview(self):
        self.drag_through_ring(False)

    def test_drag_from_center_to_a_preview(self):
        self.drag_through_ring(True)


if __name__ == "__main__":
    unittest.main()
