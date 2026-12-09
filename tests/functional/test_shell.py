# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""The actual Qt shell: panels, mixed-output coordinates, selection and snips.

Fake shell sockets and vela-panel cannot exercise Qt's layer-surface lifecycle.
Run the real shell on a private session bus and isolated configuration.
"""

from contextlib import contextmanager
import json
import os
import select
import re
import shutil
import socket
import subprocess
import struct
import time
import sys
import unittest
import zlib

import harness
from harness import BUILD, ROOT, TIME_SCALE, Image, PrivateBus, Session, tool

SHELL = os.path.join(BUILD, "shell", "vela-shell")
HERE = os.path.dirname(os.path.abspath(__file__))
OUTPUT_CASES = (("normal", 1, "above"), ("90", 1, "above"), ("180", 1.25, "right"),
                ("270", 1.5, "left"), ("flipped", 1, "below"), ("flipped-90", 1.25, "right"),
                ("flipped-180", 1.5, "left"), ("flipped-270", 1, "below"))


GRADIENT = ('<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">'
            '<linearGradient id="g" x2="1" y2="1">'
            '<stop stop-color="#15324a"/><stop offset="1" stop-color="#da805a"/>'
            '</linearGradient><path fill="url(#g)" d="M0 0H100V100H0Z"/></svg>')


@unittest.skipUnless(os.path.exists(SHELL), "vela-shell not built (VELA_BUILD_SHELL=OFF)")
class RealShell(unittest.TestCase):
    """The real Qt desktop on a headless output: its setup, no tests."""

    wallpaper = GRADIENT
    compositor_env = {} # more for the compositor (fake monitors, test_brightness.py)
    shell_env = {} # more for the shell (a stopped clock, test_personalization.py)
    shell_settings = ""

    def prepare_shell(self):
        pass

    def setUp(self):
        # Nothing it would activate may reach the session these tests run in.
        self.bus = PrivateBus()
        address = self.bus.start()
        self.addCleanup(self.bus.stop)
        self.vela = Session(size="1920x1080@100", env={
            "VELA_SYNC_FILE": os.environ.get("VELA_QT_SYNC_FILE", "0"), "DBUS_SESSION_BUS_ADDRESS": address,
            "VELA_DEBUG_ANIMATION": "1", **self.compositor_env})
        self.vela.start()
        self.addCleanup(self.vela.stop)
        # Snips and desktop files must stay in this isolated test session.
        pictures = os.path.join(self.vela.directory, "Pictures")
        desktop = os.path.join(self.vela.directory, "Desktop")
        os.makedirs(pictures)
        os.makedirs(desktop)
        os.makedirs(self.vela.env["XDG_CONFIG_HOME"], exist_ok=True)
        # Config watches this directory for atomic preference updates.
        shell_config_dir = os.path.join(self.vela.env["XDG_CONFIG_HOME"], "Vela")
        os.makedirs(shell_config_dir, exist_ok=True)
        if self.shell_settings:
            with open(os.path.join(shell_config_dir, "vela-shell.conf"), "w") as file:
                file.write(self.shell_settings)
        self.prepare_shell()
        with open(os.path.join(self.vela.env["XDG_CONFIG_HOME"], "user-dirs.dirs"), "w") as file:
            file.write(f'XDG_PICTURES_DIR="{pictures}"\nXDG_DESKTOP_DIR="{desktop}"\n')
        wallpaper = os.path.join(self.vela.directory, "wallpaper.svg")
        with open(wallpaper, "w") as file:
            file.write(self.wallpaper)
        env = dict(self.vela.client_env, QT_QPA_PLATFORM="wayland",
                   QT_WAYLAND_SHELL_INTEGRATION="layer-shell", QT_WAYLAND_RECONNECT="0",
                   QT_FORCE_STDERR_LOGGING="1", QSG_RENDER_LOOP="threaded",
                   WAYLAND_DEBUG="client", VELA_WALLPAPER=wallpaper,
                   VELA_DEBUG_SELECTION="1", **self.shell_env)
        # Check with this private HOME/config/bus, not the developer's theme
        # preferences. Missing theme packages must not masquerade as dozens
        # of unrelated expressive-QML failures.
        icons = subprocess.run([SHELL, "--check-icons"], env=dict(env, QT_QPA_PLATFORM="offscreen"),
                               capture_output=True, text=True, timeout=10 * TIME_SCALE)
        self.assertEqual(icons.returncode, 0, icons.stderr)
        self.shell_environment = env
        self.start_shell()

    def start_shell(self):
        self.shell = subprocess.Popen([SHELL], env=self.shell_environment,
                                      stdout=self.vela.log, stderr=self.vela.log)
        self.vela.clients.append(self.shell)
        # In a session the shell is the compositor's child; here, this one is
        # (its previews are not screen sharing, docs/screen-sharing.md §4.2).
        self.vela.command(f"test-shell {self.shell.pid}")
        self.vela.wait_for(lambda s: self.mapped(s, "vela-taskbar") and self.mapped(s, "vela-wallpaper"),
                           timeout=20, what="the real Qt desktop")

    @staticmethod
    def mapped(state, namespace):
        return any(layer["namespace"] == namespace and layer["mapped"] for layer in state["layers"])

    def check_desktop(self):
        self.assertIsNone(self.shell.poll(), self.vela.log_text()[-4000:])
        state = self.vela.state()
        self.assertTrue(self.mapped(state, "vela-taskbar"))
        self.assertTrue(self.mapped(state, "vela-wallpaper"))
        self.assertNotIn("layer_surface has never been configured", self.vela.log_text())
        self.assertIn("vela-shell: Qt Quick renders with Vulkan", self.vela.log_text())

    def slow_animations(self):
        """animation-duration=300 (Settings' slider), so captures land inside
        the animations."""
        os.makedirs(os.path.dirname(self.vela.config_path()), exist_ok=True)
        with open(self.vela.config_path(), "w") as conf:
            conf.write("animation-duration=300\n")
        self.vela.command("reload-config")
        time.sleep(1.0) # the shell sees the file

    def background_input(self, *actions):
        """vela-input running while the test watches: one virtual keyboard
        for the whole sequence (a new one takes the focus from the panels)."""
        process = subprocess.Popen([tool("vela-input"), *map(str, actions)], env=self.vela.client_env,
                                   stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        self.addCleanup(process.wait)
        return process

    def input_session(self):
        return self.vela.input_session()

    @staticmethod
    def layer(state, namespace):
        return next((layer for layer in state["layers"] if layer["namespace"] == namespace and layer["mapped"]), None)

    def shell_command(self, line):
        """A line on the shell's own socket, as Files sends them
        ("properties [...]")."""
        path = os.path.join(os.environ.get("XDG_RUNTIME_DIR", "/tmp"), f"vela-shell-{self.vela.display}.sock")
        with socket.socket(socket.AF_UNIX) as connection:
            connection.connect(path)
            connection.sendall(line.encode() + b"\n")


@unittest.skipUnless(shutil.which("wl-paste"), "wl-paste needed to read the selected PNG")
class ClipboardHistory(RealShell):
    shell_settings = "[clipboard]\nhistory=true\n"

    def prepare_shell(self):
        directory = os.path.join(self.vela.env["XDG_DATA_HOME"], "vela", "clipboard")
        os.makedirs(directory)
        # The previous shell wrote numbered PNG files. Include ancillary data
        # so decoding and re-encoding the right pixels would still fail.
        def chunk(kind, data):
            return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data))

        width, height = 800, 360
        self.png = (b"\x89PNG\r\n\x1a\n"
                    + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
                    + chunk(b"tEXt", b"Title\0Original clipboard bytes")
                    + chunk(b"IDAT", zlib.compress((b"\0" + b"\x20\x60\xe0" * width) * height))
                    + chunk(b"IEND", b""))
        with open(os.path.join(directory, "1.png"), "wb") as image:
            image.write(self.png)
        with open(os.path.join(directory, "pinned.json"), "w") as manifest:
            json.dump([{"text": f"Pin {i}"} for i in range(16)] + [{"image": "1.png"}], manifest)

    def test_paste_a_legacy_pin_beyond_the_viewport(self):
        with self.input_session() as send:
            send("sleep", 50)
            self.shell_command("clipboard")
            self.vela.wait_for(lambda s: s["focusedLayer"] == "vela-clipboard", what="clipboard keyboard focus")
            send(*(["key", "Down"] * 16 + ["key", "Return"]))
            self.vela.wait_for(lambda s: not self.mapped(s, "vela-clipboard"), what="paste closes clipboard")
        paste = subprocess.run(["wl-paste", "--type", "image/png"], env=self.vela.client_env,
                               capture_output=True, check=True, timeout=5 * TIME_SCALE)
        self.assertEqual(paste.stdout, self.png)

    def test_delete_selects_the_next_pin(self):
        # Del on "Pin 15", at the bottom of the view: the selection moves to
        # the image after it, which Enter then pastes.
        with self.input_session() as send:
            send("sleep", 50)
            self.shell_command("clipboard")
            self.vela.wait_for(lambda s: s["focusedLayer"] == "vela-clipboard", what="clipboard keyboard focus")
            send(*(["key", "Down"] * 15 + ["key", "Delete", "key", "Return"]))
            self.vela.wait_for(lambda s: not self.mapped(s, "vela-clipboard"), what="paste closes clipboard")
        paste = subprocess.run(["wl-paste", "--type", "image/png"], env=self.vela.client_env,
                               capture_output=True, check=True, timeout=5 * TIME_SCALE)
        self.assertEqual(paste.stdout, self.png)
        with open(os.path.join(self.vela.env["XDG_DATA_HOME"], "vela", "clipboard", "pinned.json")) as manifest:
            texts = [entry.get("text") for entry in json.load(manifest)]
        self.assertNotIn("Pin 15", texts)
        self.assertIn("Pin 14", texts)


@unittest.skipUnless(os.path.exists(SHELL), "vela-shell not built (VELA_BUILD_SHELL=OFF)")
class TaskbarShortcuts(RealShell):
    shell_settings = "[taskbar]\npinned=\nappsOn=window\n"

    def test_taskbar_number_activates_and_cycles_app_windows(self):
        first = self.vela.open_window(app_id="taskbar-shortcuts")
        second = self.vela.open_window(app_id="taskbar-shortcuts")
        self.assertEqual(self.vela.state()["focused"], second)
        with self.input_session() as send:
            send("keydown", "super", "key", "1")
            self.vela.wait_for(lambda s: self.mapped(s, "vela-taskbar-preview"),
                               what="the taskbar window chooser")
            send("keyup", "super")
            self.vela.wait_for(lambda s: s["focused"] == first,
                               what="the chosen taskbar window")
            send("keydown", "super", "key", "1")
            self.vela.wait_for(lambda s: self.mapped(s, "vela-taskbar-preview"),
                               what="the reopened taskbar window chooser")
            send("key", "1", "keyup", "super")
            self.vela.wait_for(lambda s: s["focused"] == first and not self.mapped(s, "vela-taskbar-preview"),
                               what="the next taskbar result")

    def test_taskbar_cycling_keeps_the_chosen_window_when_another_closes(self):
        first = self.vela.open_window(app_id="taskbar-cycle-close")
        second = self.vela.open_window(app_id="taskbar-cycle-close")
        third = self.vela.open_window(app_id="taskbar-cycle-close")
        self.vela.wait_for(lambda s: s["focused"] == third, what="the last window in front")
        with self.input_session() as send:
            # Cycling from the one in front: the first, then the second.
            send("keydown", "super", "key", "1")
            self.vela.wait_for(lambda s: self.mapped(s, "vela-taskbar-preview"),
                               what="the taskbar window chooser")
            send("key", "1")
            time.sleep(0.3)
            # The first closes before Super is let go: the choice stays on
            # the second, not on the card that slid into its place.
            self.vela.command(f"window {first} close")
            self.vela.wait_for(lambda s: not s.has(first),
                               what="the first window closed")
            time.sleep(0.5)
            send("keyup", "super")
            self.vela.wait_for(lambda s: not self.mapped(s, "vela-taskbar-preview"),
                               what="the chooser closed")
        state = self.vela.wait_for(lambda s: s["focused"] in (second, third), what="a window chosen")
        self.assertEqual(state["focused"], second, {"first": first, "second": second, "third": third})

    def test_taskbar_number_toggles_a_single_window(self):
        window = self.vela.open_window(app_id="taskbar-toggle")
        self.vela.wait_for(lambda s: s["focused"] == window, what="the app in front")
        # In front with one window: a press minimizes it, the next brings it
        # back, as clicking its button does.
        self.vela.keys("super+1")
        self.vela.wait_for(lambda s: s.window(window)["minimized"], what="the app minimized")
        self.vela.keys("super+1")
        self.vela.wait_for(lambda s: not s.window(window)["minimized"] and s["focused"] == window,
                           what="the app back in front")

    def test_taskbar_number_uses_the_focused_windows_display(self):
        first = self.vela.open_window(app_id="taskbar-first-display")
        second = self.vela.open_window(app_id="taskbar-second-display")
        self.vela.command("test-output add 1280x800")
        state = self.vela.wait_for(
            lambda s: sum(layer["namespace"] == "vela-taskbar" and layer["mapped"] for layer in s["layers"]) == 2,
            what="both taskbars mapped")
        extra = next(output for output in state["outputs"] if output["name"] == "HEADLESS-2")
        window = state.window(second)
        x, y = window["x"] + 50, window["y"] + 50
        tx, ty = extra["x"] + extra["w"] // 2, extra["y"] + 250
        self.vela.input("move", x, y, "keydown", "super", "down", "sleep", "50",
                        "move", tx, ty, "sleep", "150", "up", "keyup", "super")
        self.vela.wait_for(lambda s: s.window(second)["output"] == "HEADLESS-2",
                           what="the second app moved to the second display")
        # A third app focused on the second display: Super+1 is that
        # display's first button, the second app, not the first display's.
        third = self.vela.open_window(app_id="taskbar-third-display")
        self.vela.wait_for(lambda s: s["focused"] == third and s.window(third)["output"] == "HEADLESS-2",
                           what="the third app focused on the second display")
        self.vela.keys("super+1")
        self.vela.wait_for(lambda s: s["focused"] == second,
                           what="the second display's first app activated")
        self.vela.command(f"window {first} activate")
        self.vela.wait_for(lambda s: s["focused"] == first, what="the first display focused")
        self.shell_command("taskbar-app 1 activate HEADLESS-2")
        self.vela.wait_for(lambda s: s["focused"] == second,
                           what="the only app on the second taskbar activated")

    def test_taskbar_number_falls_back_to_the_only_shown_window(self):
        first = self.vela.open_window(app_id="taskbar-desktops")
        self.vela.command("workspace new switch")
        second = self.vela.open_window(app_id="taskbar-desktops")
        # Another app in front: the first button has two windows, one of them
        # on this desktop, which Super+1 brings back without a chooser.
        other = self.vela.open_window(app_id="taskbar-desktops-other")
        self.vela.wait_for(lambda s: s["focused"] == other, what="the other app focused")
        self.vela.keys("super+1")
        self.vela.wait_for(lambda s: s["focused"] == second, what="the window on this desktop activated")
        for _ in range(5):
            time.sleep(0.1)
            self.assertFalse(self.mapped(self.vela.state(), "vela-taskbar-preview"))
        self.assertNotEqual(first, second)

class TaskbarAllDesktops(RealShell):
    shell_settings = "[taskbar]\npinned=\nwindowsFrom=all\n"

    def test_taskbar_number_reaches_a_window_on_another_desktop(self):
        first = self.vela.open_window(app_id="taskbar-all-first")
        self.vela.command("workspace new switch")
        self.vela.open_window(app_id="taskbar-all-second")
        # The first app's button is still the first one: Super+1 goes back to
        # its desktop.
        self.vela.keys("super+1")
        self.vela.wait_for(lambda s: s["focused"] == first and s["workspace"] == 0,
                           what="the window on the other desktop activated")

@unittest.skipUnless(os.path.exists(SHELL), "vela-shell not built (VELA_BUILD_SHELL=OFF)")
class TrayDrawer(RealShell):
    shell_settings = "[taskbar]\npinned=\ntrayShown=vela-fake\n"

    def fake_item(self):
        item = subprocess.Popen([sys.executable, os.path.join(HERE, "fake_tray_item.py"), "vela-fake", "ff00ff"],
                                env=dict(self.vela.client_env, DBUS_SESSION_BUS_ADDRESS=self.bus.address),
                                stdout=subprocess.PIPE, stderr=self.vela.log, text=True)
        self.addCleanup(item.wait)
        self.addCleanup(item.kill)
        self.assertEqual(item.stdout.readline().strip(), "ready")

    def magenta(self, region):
        """The center of the fake icon's pixels in (x0, y0, x1, y1), or None."""
        image = self.vela.pixels()
        x0, y0, x1, y1 = region
        found = [(x, y) for y in range(y0, y1) for x in range(x0, x1, 2)
                 if image.at(x, y) == (255, 0, 255)]
        if not found:
            return None
        return (sum(x for x, _ in found) // len(found), sum(y for _, y in found) // len(found))

    def wait_magenta(self, region, what):
        """The icon's center once it stays put: the bar settles its layout
        (the tray, the clock) after the icon appears."""
        deadline = time.monotonic() + 10 * TIME_SCALE
        last = None
        while time.monotonic() < deadline:
            found = self.magenta(region)
            if found and found == last:
                return found
            last = found
            time.sleep(0.25)
        self.fail(f"timed out waiting for {what}")

    def shown_keys(self):
        path = os.path.join(self.vela.env["XDG_CONFIG_HOME"], "Vela", "vela-shell.conf")
        with open(path) as file:
            line = next((line for line in file if line.startswith("trayShown=")), "trayShown=")
        return [key.strip() for key in line.strip()[len("trayShown="):].split(",") if key.strip()]

    # The bar's region on the 1920x1080 output, the drawer's beside it, and
    # where "off the bar" is: overridden for a bar on another edge.
    bar_region = (0, 1080 - 48, 1920, 1080)
    drawer_region = (0, 1080 - 48 - 300, 1920, 1080 - 48)
    away = (0, -120)
    into_bar = (0, 20)

    def test_an_icon_dragged_into_the_drawer_and_back(self):
        self.fake_item()
        x, y = self.wait_magenta(self.bar_region, "the chosen icon on the taskbar")
        # One virtual keyboard for the whole scene: a new one would take the
        # keyboard from the drawer, which then closes.
        with self.input_session() as send:
            # Off the taskbar, towards the screen: into the drawer.
            ax, ay = self.away
            send("move", x, y, "sleep", "100", "down", "move", x + ax // 6, y + ay // 6, "sleep", "50",
                 "move", x + ax, y + ay, "sleep", "100", "up")
            self.vela.wait_for(lambda s: "vela-fake" not in self.shown_keys(), what="the icon saved in the drawer")
            self.vela.wait_for(lambda s: self.magenta(self.bar_region) is None, what="the icon off the taskbar")
            # "^" took its place; the drawer opens beside it, with the icon.
            send("move", x, y, "sleep", "100", "click")
            self.vela.wait_for(lambda s: self.mapped(s, "vela-tray-overflow"), what="the drawer")
            dx, dy = self.wait_magenta(self.drawer_region, "the icon in the drawer")
            # Back onto the taskbar: out of the drawer.
            bx, by = self.into_bar
            send("move", dx, dy, "sleep", "100", "down", "move", dx + bx, dy + by, "sleep", "50", "move", x, y,
                 "sleep", "100", "up")
            self.vela.wait_for(lambda s: self.shown_keys() == ["vela-fake"], what="the icon saved on the taskbar")
            self.wait_magenta(self.bar_region, "the icon back on the taskbar")


@unittest.skipUnless(os.path.exists(SHELL), "vela-shell not built (VELA_BUILD_SHELL=OFF)")
class TrayDrawerOnTheLeft(TrayDrawer):
    """The same with the taskbar on the left (docs/taskbar.md §11): a column
    56 wide, the drawer to its right."""
    shell_settings = "[taskbar]\npinned=\ntrayShown=vela-fake\nposition=left\n"
    bar_region = (0, 0, 56, 1080)
    drawer_region = (56, 0, 400, 1080)
    away = (120, 0)
    into_bar = (-20, 0)

    def test_the_bar_reserves_its_edge(self):
        window = self.vela.open_window(app_id="taskbar-left")
        self.vela.command(f"window {window} maximize")
        self.vela.wait_for(lambda s: (s.window(window)["x"], s.window(window)["w"]) == (56, 1920 - 56),
                           what="a maximized window right of the bar")
        state = self.vela.state()
        bar = self.layer(state, "vela-taskbar")
        self.assertEqual((bar["x"], bar["y"], bar["w"], bar["h"]), (0, 0, 56, 1080))


@unittest.skipUnless(os.path.exists(SHELL), "vela-shell not built (VELA_BUILD_SHELL=OFF)")
class TaskbarEdges(RealShell):
    """The bar moved to every edge and back to the bottom is laid out as at
    first (docs/taskbar.md §11): the clock's lines still end on the right."""
    shell_settings = "[taskbar]\npinned=\nshowDate=true\n"

    def move_to(self, position):
        path = os.path.join(self.vela.env["XDG_CONFIG_HOME"], "Vela", "vela-shell.conf")
        with open(path) as file:
            lines = [line for line in file.read().splitlines() if not line.startswith("position=")]
        lines.insert(lines.index("[taskbar]") + 1, f"position={position}")
        with open(path + ".new", "w") as file:
            file.write("\n".join(lines) + "\n")
        os.replace(path + ".new", path)
        vertical = position in ("left", "right")
        self.vela.wait_for(lambda s: (self.layer(s, "vela-taskbar") or {}).get("w") == (56 if vertical else 1920),
                           what=f"the taskbar on the {position}")
        time.sleep(0.5)

    def line_ends(self):
        """Where the time's and the date's text ends, in the clock's corner."""
        image = self.vela.pixels()
        ends = []
        for top, bottom in ((1080 - 40, 1080 - 26), (1080 - 22, 1080 - 6)):
            xs = [x for y in range(top, bottom) for x in range(1700, 1915)
                  if sum(image.at(x, y)) > 600]
            ends.append(max(xs) if xs else None)
        return ends

    def test_back_at_the_bottom_after_every_edge(self):
        self.vela.wait_for(lambda s: self.layer(s, "vela-taskbar"), what="the taskbar")
        time.sleep(1)
        time_end, date_end = self.line_ends()
        self.assertIsNotNone(time_end)
        self.assertLessEqual(abs(time_end - date_end), 2, "the time ends with the date at first")
        for position in ("left", "right", "top", "bottom"):
            self.move_to(position)
        time_end, date_end = self.line_ends()
        self.assertLessEqual(abs(time_end - date_end), 2, "the time still ends with the date")


class TaskbarDrag(RealShell):
    shell_settings = "[taskbar]\npinned=\nalignment=left\n"

    def prepare_shell(self):
        applications = os.path.join(self.vela.env["XDG_DATA_HOME"], "applications")
        os.makedirs(applications)
        with open(os.path.join(applications, "vela-test-taskbar.desktop"), "w") as file:
            file.write("[Desktop Entry]\nType=Application\nName=TaskbarDragFixture\n"
                       f"Exec={tool('vela-pattern')} --app-id vela-test-taskbar 400 300\n"
                       "Icon=application-x-executable\n")

    def test_taskbar_drag_raises_a_window_and_rejects_the_file_drop(self):
        source = os.path.join(self.vela.directory, "Desktop", "drag-source.txt")
        with open(source, "w") as file:
            file.write("Keep this file on the desktop.")
        target = self.vela.open_window(app_id="taskbar-drop-target")
        other = self.vela.open_window(app_id="taskbar-drop-other")
        self.assertEqual(self.vela.state().windows[0]["id"], other)
        self.vela.wait_still(target)
        # The recycle bin is the first desktop cell; the file is the second.
        taskbar = self.layer(self.vela.state(), "vela-taskbar")
        mark = len(self.vela.log_text())
        with self.input_session() as send:
            send("move", 45, 127, "down", "sleep", "100", "move", 74, 134, "sleep", "200",
                 "move", taskbar["x"] + 120, taskbar["y"] + 24)
            # The Wayland drag keeps the keyboard grab. Test stacking while
            # the button is held, so releasing it cannot explain the raise.
            self.vela.wait_for(lambda s: s.windows[0]["id"] == target,
                               what="the dragged file raises its hovered app")
            send("up")
        self.vela.wait_for(lambda _: re.search(r"wl_data_source#\d+\.destroy", self.vela.log_text()[mark:]),
                           read_state=False, what="the source drag ended")
        self.assertNotRegex(self.vela.log_text()[mark:], r"wl_data_offer#\d+\.finish")
        self.assertTrue(os.path.isfile(source))

    def test_taskbar_drop_on_a_preview_card_raises_nothing(self):
        source = os.path.join(self.vela.directory, "Desktop", "drag-card.txt")
        with open(source, "w") as file:
            file.write("Dropped on a preview card.")
        first = self.vela.open_window(app_id="taskbar-drop-cards")
        second = self.vela.open_window(app_id="taskbar-drop-cards")
        other = self.vela.open_window(app_id="taskbar-drop-cards-other")
        self.assertEqual(self.vela.state().windows[0]["id"], other)
        self.vela.wait_still(second)
        taskbar = self.layer(self.vela.state(), "vela-taskbar")
        with self.input_session() as send:
            # A second move on the button: the drag may start after the first.
            send("move", 45, 127, "down", "sleep", "100", "move", 74, 134, "sleep", "200",
                 "move", taskbar["x"] + 120, taskbar["y"] + 24, "sleep", "200",
                 "move", taskbar["x"] + 122, taskbar["y"] + 24)
            state = self.vela.wait_for(lambda s: self.mapped(s, "vela-taskbar-preview"),
                                       what="the previews of the hovered app")
            preview = self.layer(state, "vela-taskbar-preview")
            # On a card, let go before its raise (600 ms): the drop is
            # refused, the previews close, and no window comes up after.
            send("move", preview["x"] + preview["w"] // 2 - 110, preview["y"] + preview["h"] // 2, "sleep", "200", "up")
            self.vela.wait_for(lambda s: not self.mapped(s, "vela-taskbar-preview"), what="the previews closed")
        for _ in range(10):
            time.sleep(0.1)
            self.assertEqual(self.vela.state().windows[0]["id"], other)
        self.assertTrue(os.path.isfile(source))
        self.assertNotEqual(first, second)

    def test_taskbar_drag_pins_a_start_tile(self):
        with self.input_session() as send:
            send("key", "super")
            state = self.vela.wait_for(lambda s: s["focusedLayer"] == "vela-start-menu",
                                       what="focused Start menu")
            start = self.layer(state, "vela-start-menu")
            taskbar = self.layer(state, "vela-taskbar")
            x, y = start["x"] + 86, start["y"] + 165
            send("type", "TaskbarDragFixture", "sleep", "400",
                 "move", x, y, "down", "sleep", "100",
                 "move", x + 30, y + 10, "sleep", "200",
                 "move", taskbar["x"] + 160, taskbar["y"] + 24, "sleep", "300", "up")
            path = os.path.join(self.vela.env["XDG_CONFIG_HOME"], "Vela", "vela-shell.conf")

            def pinned(_):
                with open(path) as file:
                    return "pinned=vela-test-taskbar.desktop" in file.read()

            self.vela.wait_for(pinned, read_state=False, what="Start tile pinned to the taskbar")
            send("key", "super+1")
            self.vela.wait_for(lambda s: any(w["app"] == "vela-test-taskbar" for w in s.windows),
                               what="the pinned launcher started through Super+1")


@unittest.skipUnless(os.path.exists(SHELL), "vela-shell not built (VELA_BUILD_SHELL=OFF)")
class CapsLockDisplay(RealShell):
    """The Caps Lock display (docs/keyboard.md §8.3): each change of Caps
    Lock by a key shows it for a moment, other keys don't, and
    caps-lock-osd=no turns it off."""

    def caps_shown(self, state):
        return self.mapped(state, "vela-caps-lock-osd")

    def test_each_toggle_shows_it_until_turned_off(self):
        with self.input_session() as send:
            for what in ("on", "off"):
                send("key", "Caps_Lock")
                self.vela.wait_for(self.caps_shown, what=f"the display for Caps Lock {what}")
                self.vela.wait_for(lambda s: not self.caps_shown(s), timeout=10,
                                   what=f"the display for Caps Lock {what} gone by itself")
            send("key", "a", "key", "shift+b")
            time.sleep(1.0 * TIME_SCALE)
            self.assertFalse(self.caps_shown(self.vela.state()), "other keys show nothing")
            os.makedirs(os.path.dirname(self.vela.config_path()), exist_ok=True)
            # command() doesn't wait, and the key comes on another connection:
            # wait for a change "reload-config" applies after the keyboard's
            # (vela_a11y_load), harmless headless, before pressing it.
            with open(self.vela.config_path(), "a") as conf:
                conf.write("caps-lock-osd=no\nnight-light-nvidia-fix=yes\n")
            self.vela.command("reload-config")
            self.vela.wait_for(lambda _: self.vela.query("accessibility")["nightLightNvidiaFix"],
                               what="vela.conf reloaded", read_state=False)
            send("key", "Caps_Lock")
            time.sleep(1.0 * TIME_SCALE)
            self.assertFalse(self.caps_shown(self.vela.state()), "caps-lock-osd=no")


class CustomShortcuts(RealShell):
    """The user's custom shortcuts (docs/keyboard.md §9.5): the compositor
    matches the combination from shortcuts.conf and sends only that to the
    shell, which runs the line: a command, an app, a link."""

    def prepare_shell(self):
        self.marks = os.path.join(self.vela.directory, "marks")
        os.makedirs(self.marks)
        # The default app for links: a fake xdg-open that notes the link.
        bin_dir = os.path.join(self.vela.directory, "bin")
        os.makedirs(bin_dir)
        opener = os.path.join(bin_dir, "xdg-open")
        with open(opener, "w") as file:
            file.write(f'#!/bin/sh\nprintf "%s" "$QSG_RHI_BACKEND/$QT_QUICK_BACKEND" > {self.marks}/backend\n'
                       f'printf "%s" "$1" > {self.marks}/opened\n')
        os.chmod(opener, 0o700)
        # The shell requires Vulkan even when launched apps request a different backend.
        self.shell_env = {"PATH": bin_dir + ":" + os.environ.get("PATH", "/usr/bin:/bin"),
                          "QSG_RHI_BACKEND": "opengl", "QT_QUICK_BACKEND": "software"}
        applications = os.path.join(self.vela.env["XDG_DATA_HOME"], "applications")
        os.makedirs(applications, exist_ok=True)
        with open(os.path.join(applications, "vela-test-shortcut.desktop"), "w") as file:
            file.write(f"[Desktop Entry]\nType=Application\nName=Shortcut probe\nExec=touch {self.marks}/app\n")
        os.makedirs(os.path.dirname(self.vela.config_path()), exist_ok=True)
        with open(self.vela.config_path("shortcuts.conf"), "w") as file:
            file.write("# made by the test\n"
                       f"Ctrl+Alt+AE01=command touch {self.marks}/command\n"
                       "Shift+Super+e=app vela-test-shortcut.desktop\n"
                       "Super+FK05=open https://example.org/vela\n"
                       "Ctrl+Alt+AE02=command\n")  # no target: skipped
        self.vela.command("reload-config")

    def wait_for_mark(self, name, what):
        path = os.path.join(self.marks, name)
        deadline = time.monotonic() + 10 * TIME_SCALE
        while not os.path.exists(path):
            self.assertLess(time.monotonic(), deadline, f"{what}: {self.vela.log_text()[-3000:]}")
            time.sleep(0.05)
        return path

    def wait_for_text(self, name, text, what):
        """Waits until the mark holds `text`: the fake xdg-open creates it
        before writing."""
        path = self.wait_for_mark(name, what)
        deadline = time.monotonic() + 10 * TIME_SCALE
        while True:
            with open(path) as file:
                if file.read() == text:
                    return
            self.assertLess(time.monotonic(), deadline, f"{what}: {self.vela.log_text()[-3000:]}")
            time.sleep(0.05)

    def test_each_kind_runs(self):
        with self.input_session() as send:
            send("key", "ctrl+alt+1")
            self.wait_for_mark("command", "the command")
            # Win+Shift+E is free since the modifiers are exact.
            send("key", "super+shift+e")
            self.wait_for_mark("app", "the app")
            send("key", "super+F5")
            self.wait_for_text("opened", "https://example.org/vela", "the link")
            # A line without a target is skipped: the key reaches nobody's
            # shortcut, and nothing runs.
            send("key", "ctrl+alt+2")
            time.sleep(0.5 * TIME_SCALE)
        self.wait_for_text("backend", "opengl/software", "the launched process kept its Qt settings")
        self.check_desktop()
        self.assertEqual(sorted(os.listdir(self.marks)), ["app", "backend", "command", "opened"])
        self.assertIn("Custom shortcuts: line 5", self.vela.log_text())

    def test_vela_keeps_its_own(self):
        """A hand-written line with one of Vela's combinations: Vela's wins."""
        with open(self.vela.config_path("shortcuts.conf"), "a") as file:
            file.write(f"Super+d=command touch {self.marks}/stolen\n")
        self.vela.command("reload-config")
        with self.input_session() as send:
            send("key", "super+d")
            time.sleep(1.0 * TIME_SCALE)
        self.assertFalse(os.path.exists(os.path.join(self.marks, "stolen")))


class QtShell(RealShell):
    def test_snap_assist_closes_when_origin_closes(self):
        self.vela.open_window(401, 301)
        origin = self.vela.open_window(640, 360)
        self.vela.keys("super+Left")
        self.vela.wait_for(lambda s: self.mapped(s, "vela-snap-assist"), what="Snap Assist")
        # A client exits while the exclusive shell layer has keyboard focus.
        self.vela.command(f"window {origin} close")
        self.vela.wait_for(lambda s: not self.mapped(s, "vela-snap-assist"), what="Snap Assist dismissed")
        window = self.vela.open_window(640, 360)
        self.vela.keys("super+Right")
        self.vela.wait_for(lambda s: s.window(window)["snap"] == [6, 0, 12, 12],
                           what="next window receives the snap shortcut")

    def secondary_output(self, transform="90", scale=1, side="above", size=(1920, 1080)):
        """Configure a real Qt desktop at any side of the main output. Above or
        left of it means a negative position: the compositor then moves the
        layout's origin back to (0, 0), and the main output with it."""
        if not any(o["name"] == "HEADLESS-2" for o in self.vela.state()["outputs"]):
            self.vela.command(f"test-output add {size[0]}x{size[1]}")
            self.vela.wait_for(lambda s: len(s["outputs"]) == 2, what="secondary output")
        swapped = "90" in transform or "270" in transform
        width, height = size[::-1] if swapped else size
        width, height = int(width / scale), int(height / scale)
        main = next(o for o in self.vela.state()["outputs"] if o["name"] == "HEADLESS-1")
        x, y = {"above": (0, -height), "left": (-width, 0),
                "right": (main["w"], 0), "below": (0, main["h"])}[side]
        x, y = main["x"] + x, main["y"] + y
        self.vela.randr("--output", "HEADLESS-2", "--mode", f"{size[0]}x{size[1]}",
                        "--scale", str(scale), "--pos", f"{x},{y}",
                        "--transform", transform)
        state = self.vela.wait_for(
            lambda s: any(layer["namespace"] == "vela-wallpaper" and layer["mapped"]
                          and layer["output"] == "HEADLESS-2" and layer["w"] == width
                          and layer["h"] == height for layer in s["layers"]),
            what="secondary Qt wallpaper configured")
        return next(o for o in state["outputs"] if o["name"] == "HEADLESS-2")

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


    def send_notification(self, summary, actions="['default', 'Open']", body="Notification body", expire_timeout=120000):
        """Send an isolated D-Bus notification and return the exact ID assigned by Vela."""
        if not shutil.which("gdbus"):
            self.skipTest("gdbus required for desktop notification")
        result = subprocess.run([
            "gdbus", "call", "--session", "--dest", "org.freedesktop.Notifications",
            "--object-path", "/org/freedesktop/Notifications",
            "--method", "org.freedesktop.Notifications.Notify",
            "Vela functional test", "0", "", summary, body, actions, "{}", str(expire_timeout),
        ], env=self.vela.client_env, check=True, capture_output=True, text=True, timeout=8)
        match = re.search(r"\buint32\s+(\d+)", result.stdout)
        self.assertIsNotNone(match, f"Notify did not return an ID: {result.stdout!r}")
        return int(match.group(1))

    @contextmanager
    def notification_signal_monitor(self):
        """Monitor the private D-Bus server; drain the log after stopping gdbus."""
        if not shutil.which("gdbus"):
            self.skipTest("gdbus required for desktop notification")
        path = os.path.join(self.vela.directory, f"notification-signals-{time.monotonic_ns()}.log")
        with open(path, "w+") as log:
            monitor = subprocess.Popen([
                "gdbus", "monitor", "--session", "--dest", "org.freedesktop.Notifications",
                "--object-path", "/org/freedesktop/Notifications",
            ], env=self.vela.client_env, stdout=log, stderr=subprocess.STDOUT)

            def stop():
                if monitor.poll() is None:
                    monitor.terminate()
                try:
                    monitor.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    monitor.kill()
                    monitor.wait(timeout=3)

            def finish():
                stop()
                log.seek(0)
                return log.read()
            try:
                time.sleep(0.3)  # Subscribe before Notify() can emit a signal.
                yield finish
            finally:
                stop()

    @staticmethod
    def notification_closed_events(signals):
        """Extract notification IDs and freedesktop close reasons, not just signal counts."""
        return [(int(notification_id), int(reason)) for notification_id, reason in re.findall(
            r"NotificationClosed[^\n]*?\(\s*(?:uint32\s+)?(\d+)\s*,\s*(?:uint32\s+)?(\d+)\s*\)",
            signals)]

    @staticmethod
    def notification_action_events(signals):
        """Extract (notification ID, action key) from each ActionInvoked signal."""
        return [(int(notification_id), action) for notification_id, action in re.findall(
            r"ActionInvoked[^\n]*?\(\s*(?:uint32\s+)?(\d+)\s*,\s*['\"]([^'\"]+)['\"]", signals)]

    def open_notification_center(self, send):
        """Open the center with the session's keyboard; return its layer and panel origin.

        NotificationCenter.qml: the window is room + 360 + 12 wide, and while
        it is not cut by the output's height the panels start room units from
        its top and left edges."""
        send("key", "super+n", "sleep", 900)
        state = self.vela.wait_for(lambda s: self.layer(s, "vela-notification-center"),
                                   timeout=8, what="notification center open")
        center = self.layer(state, "vela-notification-center")
        room = center["w"] - 372
        self.assertGreaterEqual(room, 0)
        return center, center["x"] + room, center["y"] + room

    def notification_center_after_removal(self, previous):
        """The bottom-anchored center gets shorter as cards go: its top moves down."""
        state = self.vela.wait_for(
            lambda s: (c := self.layer(s, "vela-notification-center")) and c["h"] < previous["h"],
            timeout=8, what="notification center shrank after removing a card")
        center = self.layer(state, "vela-notification-center")
        room = center["w"] - 372
        return center, center["x"] + room, center["y"] + room

    def assert_center_stays_open(self, send):
        # Closing animates before the layer unmaps: give it time to finish.
        send("sleep", 500)
        self.assertTrue(self.mapped(self.vela.state(), "vela-notification-center"),
                        "the notification center closed")

    # The first history card, from the panel's origin: one app section header
    # ("Vela functional test") above it, then the summary, body and actions.
    CARD_BODY = (145, 100)
    # The card's first action button: the list's 8 + the card's 12 + the 28
    # icon + 12 spacing = 60 to its left edge, then at least "Reply" + 20
    # padding wide.
    CARD_FIRST_ACTION = (80, 145)

    def test_right_click_dismisses_the_hovered_notification(self):
        """Only the clicked toast closes, with reason 2 and no default action."""
        with self.notification_signal_monitor() as capture:
            first = self.send_notification("First toast")
            second = self.send_notification("Second toast")
            state = self.vela.wait_for(
                lambda s: (p := self.layer(s, "vela-notifications")) and p["h"] > 160,
                timeout=8, what="two notification popups")
            popup = self.layer(state, "vela-notifications")
            initial_height = popup["h"]
            time.sleep(0.3)  # Allow the toast entrance animation to finish.

            # The first toast is at the top of the bottom-anchored stack.
            self.vela.input("move", popup["x"] + 75, popup["y"] + 55,
                            "sleep", 100, "click", "right")
            remaining_state = self.vela.wait_for(
                lambda s: (p := self.layer(s, "vela-notifications"))
                and p["h"] < initial_height - 20,
                timeout=8, what="only the selected toast dismissed")

            # Recompute coordinates: the bottom-anchored window moved downward.
            remaining = self.layer(remaining_state, "vela-notifications")
            self.vela.input("move", remaining["x"] + 75, remaining["y"] + 55,
                            "sleep", 100, "click", "right")
            self.vela.wait_for(
                lambda s: not self.mapped(s, "vela-notifications"),
                timeout=8, what="remaining toast dismissed")
            self.check_desktop()
            signals = capture()

        self.assertEqual(self.notification_closed_events(signals),
                         [(first, 2), (second, 2)], signals)
        self.assertEqual(self.notification_action_events(signals), [], signals)

    def test_right_click_notification_keeps_hovered_timeout_paused(self):
        """Hover prevents expiry; right-click then closes with reason 2, not reason 1."""
        with self.notification_signal_monitor() as capture:
            # Hover the popups before the short notification exists: Notify()
            # then never starts its timer, however slow the runner is.
            anchor = self.send_notification("Hover anchor")
            state = self.vela.wait_for(
                lambda s: self.layer(s, "vela-notifications"),
                timeout=8, what="anchor notification appeared")
            popup = self.layer(state, "vela-notifications")
            one_toast = popup["h"]
            self.vela.input("move", popup["x"] + 100, popup["y"] + popup["h"] - 40, "sleep", 200)

            short = self.send_notification("Hover timeout", expire_timeout=1500)
            state = self.vela.wait_for(
                lambda s: (p := self.layer(s, "vela-notifications")) and p["h"] > one_toast + 40,
                timeout=8, what="short-timeout notification appeared under the pointer")
            # Longer than its timeout: it must still be there, as the pointer
            # never left the popups (the stack grows upward around it).
            time.sleep(2.5)
            popup = self.layer(self.vela.state(), "vela-notifications")
            self.assertIsNotNone(popup, "both toasts expired while the pointer was hovering")
            self.assertGreater(popup["h"], one_toast + 40, "a toast expired while the pointer was hovering")

            # The newest toast is the bottom one: right-click it, then the anchor.
            self.vela.input("move", popup["x"] + 100, popup["y"] + popup["h"] - 40,
                            "sleep", 100, "click", "right")
            state = self.vela.wait_for(
                lambda s: (p := self.layer(s, "vela-notifications")) and p["h"] < one_toast + 20,
                timeout=8, what="hovered short-timeout toast dismissed by right click")
            remaining = self.layer(state, "vela-notifications")
            self.vela.input("move", remaining["x"] + 100, remaining["y"] + remaining["h"] - 40,
                            "sleep", 100, "click", "right")
            self.vela.wait_for(
                lambda s: not self.mapped(s, "vela-notifications"),
                timeout=8, what="anchor toast dismissed by right click")
            self.check_desktop()
            signals = capture()

        self.assertEqual(self.notification_closed_events(signals), [(short, 2), (anchor, 2)], signals)
        self.assertEqual(self.notification_action_events(signals), [], signals)

    def test_notifications_expire_after_the_hovered_last_toast_is_dismissed(self):
        """The popups unmap under the pointer: later notifications must still expire."""
        with self.notification_signal_monitor() as capture:
            dismissed = self.send_notification("Dismissed while hovered")
            state = self.vela.wait_for(
                lambda s: self.layer(s, "vela-notifications"),
                timeout=8, what="notification appeared")
            popup = self.layer(state, "vela-notifications")
            self.vela.input("move", popup["x"] + 100, popup["y"] + popup["h"] - 40,
                            "sleep", 200, "click", "right")
            self.vela.wait_for(
                lambda s: not self.mapped(s, "vela-notifications"),
                timeout=8, what="hovered toast dismissed")
            # Away from where the next popup appears.
            self.vela.input("move", 400, 300, "sleep", 200)

            # Long enough to be seen before it expires, even on slow runners.
            self.send_notification("Expires normally", expire_timeout=int(2000 * TIME_SCALE))
            self.vela.wait_for(
                lambda s: self.mapped(s, "vela-notifications"),
                timeout=8, what="next notification appeared")
            self.vela.wait_for(
                lambda s: not self.mapped(s, "vela-notifications"),
                timeout=8, what="next notification expired (hover state was released)")
            self.check_desktop()
            signals = capture()

        # Expiry moves it to the center without a NotificationClosed signal.
        self.assertEqual(self.notification_closed_events(signals), [(dismissed, 2)], signals)

    def test_right_click_notification_nested_controls(self):
        """Right-click on a link, action button, or close button still dismisses the toast."""
        with self.notification_signal_monitor() as capture:
            ids = []
            for target in ("link", "action", "close"):
                notification_id = self.send_notification(
                    f"Nested {target}", "['default', 'Open', 'reply', 'Reply']",
                    "<a href='https://example.invalid/'>Visit link</a>")
                ids.append(notification_id)
                state = self.vela.wait_for(
                    lambda s: self.layer(s, "vela-notifications"),
                    timeout=8, what=f"{target} popup appeared")
                popup = self.layer(state, "vela-notifications")
                time.sleep(0.3)
                if target == "link":
                    x, y = popup["x"] + 80, popup["y"] + 82
                elif target == "action":
                    # First secondary action button, 41 px above the popup bottom.
                    x, y = popup["x"] + 68, popup["y"] + popup["h"] - 41
                else:
                    # Close button at the top-right of the toast.
                    x, y = popup["x"] + popup["w"] - 32, popup["y"] + 32
                self.vela.input("move", x, y, "sleep", 130, "click", "right")
                self.vela.wait_for(
                    lambda s: not self.mapped(s, "vela-notifications"),
                    timeout=8, what=f"right-click on {target} dismissed toast")
            self.check_desktop()
            signals = capture()

        self.assertEqual(self.notification_closed_events(signals),
                         [(notification_id, 2) for notification_id in ids], signals)
        self.assertEqual(self.notification_action_events(signals), [], signals)

    def test_right_click_notification_center_history_and_action_button(self):
        """Dismiss precise history IDs without invoking actions or closing the center."""
        with self.notification_signal_monitor() as capture, self.input_session() as send:
            first = self.send_notification(
                "Older history entry", "['default', 'Open', 'reply', 'Reply']")
            second = self.send_notification(
                "Newer history entry", "['default', 'Open', 'reply', 'Reply']")
            center, left, top = self.open_notification_center(send)
            # The newest history card comes first.
            send("move", left + self.CARD_BODY[0], top + self.CARD_BODY[1],
                 "sleep", 130, "click", "right")
            center, left, top = self.notification_center_after_removal(center)
            self.assert_center_stays_open(send)
            # The older card is now first: right-click its nested Reply button.
            send("move", left + self.CARD_FIRST_ACTION[0], top + self.CARD_FIRST_ACTION[1],
                 "sleep", 130, "click", "right")
            self.notification_center_after_removal(center)
            self.assert_center_stays_open(send)
            self.check_desktop()
            signals = capture()

        self.assertEqual(self.notification_closed_events(signals),
                         [(second, 2), (first, 2)], signals)
        self.assertEqual(self.notification_action_events(signals), [], signals)

    def test_notification_center_scrolled_history_right_click(self):
        """A long history still scrolls; right-click dismisses a card scrolled into view."""
        with self.notification_signal_monitor() as capture, self.input_session() as send:
            ids = [self.send_notification(f"History #{n}", "['default', 'Open', 'reply', 'Reply']")
                   for n in range(12)]
            center, left, _ = self.open_notification_center(send)
            # Twelve cards exceed the panel: the window is cut to the output's
            # height, so the panels no longer start `room` below its top.
            # Stay in the list's middle third.
            x = left + self.CARD_BODY[0]
            y = center["y"] + center["h"] // 3
            send("move", x, y, "sleep", 300)
            before = self.vela.pixels()
            send("scroll", 6, "sleep", 450)
            # The pointer has not moved: only the list's content can differ.
            self.assertNotEqual(before.rows, self.vela.pixels().rows, "History did not scroll")

            # Hover pixels vary with Qt RHI; use the rendered card's body.
            # Compare two interior strips with the surrounding panel, without
            # depending on any particular theme color or a rounded corner.
            # Pick the middle of a continuous card run, not its edge, a 6px
            # gap or the app-name section heading.
            image = self.vela.pixels()

            def card_row(row):
                outside = image.at(left + 3, row)
                return all(max(abs(a - b) for a, b in zip(image.at(left + offset, row), outside)) >= 4
                           for offset in (18, 300))

            runs, run = [], []
            for sample_y in range(max(12, y - 70), min(image.height - 12, y + 71)):
                if all(card_row(sample_y + delta) for delta in (-8, 0, 8)):
                    run.append(sample_y)
                elif run:
                    runs.append(run)
                    run = []
            if run:
                runs.append(run)
            candidates = [run for run in runs if len(run) >= 18]
            self.assertTrue(candidates, "no visible history card in the scrolled list")
            best = max(candidates, key=len)
            target_y = best[len(best) // 2]
            send("move", x, target_y, "sleep", 150)
            # Still cut to the output's height with eleven cards: the D-Bus
            # signal below, not the window's size, proves the removal.
            send("click", "right")
            self.assert_center_stays_open(send)
            self.check_desktop()
            signals = capture()

        closed = self.notification_closed_events(signals)
        self.assertEqual(len(closed), 1, signals)
        self.assertIn(closed[0][0], ids, signals)
        self.assertEqual(closed[0][1], 2, signals)
        self.assertEqual(self.notification_action_events(signals), [], signals)

    def test_left_click_notification_center_secondary_action_preserved(self):
        """The secondary action button still invokes its action on a left click."""
        with self.notification_signal_monitor() as capture, self.input_session() as send:
            notification_id = self.send_notification(
                "History action", "['default', 'Open', 'reply', 'Reply']")
            center, left, top = self.open_notification_center(send)
            send("move", left + self.CARD_FIRST_ACTION[0], top + self.CARD_FIRST_ACTION[1],
                 "sleep", 130, "click", "left")
            self.notification_center_after_removal(center)
            self.assert_center_stays_open(send)
            self.check_desktop()
            signals = capture()

        self.assertEqual(self.notification_closed_events(signals), [(notification_id, 2)], signals)
        self.assertEqual(self.notification_action_events(signals), [(notification_id, "reply")], signals)

    def test_left_click_notification_center_default_and_plain_cards(self):
        """Default action closes the center; a plain card ignores left clicks."""
        with self.notification_signal_monitor() as capture, self.input_session() as send:
            actionable = self.send_notification("Default history action")
            _, left, top = self.open_notification_center(send)
            send("move", left + self.CARD_BODY[0], top + self.CARD_BODY[1],
                 "sleep", 130, "click", "left")
            self.vela.wait_for(
                lambda s: not self.mapped(s, "vela-notification-center"),
                timeout=8, what="default action closes notification center")

            plain = self.send_notification("Plain history entry", actions="[]")
            center, left, top = self.open_notification_center(send)
            send("move", left + self.CARD_BODY[0], top + self.CARD_BODY[1],
                 "sleep", 130, "click", "left")
            self.assert_center_stays_open(send)
            self.assertEqual(self.layer(self.vela.state(), "vela-notification-center")["h"], center["h"],
                             "a left click removed the plain history entry")
            send("click", "right")
            self.notification_center_after_removal(center)
            self.assert_center_stays_open(send)
            self.check_desktop()
            signals = capture()

        self.assertEqual(self.notification_closed_events(signals),
                         [(actionable, 2), (plain, 2)], signals)
        self.assertEqual(self.notification_action_events(signals), [(actionable, "default")], signals)

    def test_left_click_notifications_preserve_default_action_semantics(self):
        """Left-click default actions still invoke once; plain toasts only dismiss."""
        with self.notification_signal_monitor() as capture:
            ids = []
            for summary, actions in (("Actionable toast", "['default', 'Open']"),
                                     ("Plain toast", "[]")):
                notification_id = self.send_notification(
                    summary, actions, "Clicking must preserve the original behavior")
                ids.append(notification_id)
                state = self.vela.wait_for(
                    lambda s: self.layer(s, "vela-notifications"),
                    timeout=8, what=f"{summary} appeared")
                popup = self.layer(state, "vela-notifications")
                self.vela.input("move", popup["x"] + 75, popup["y"] + 55,
                                "sleep", 150, "click", "left")
                self.vela.wait_for(
                    lambda s: not self.mapped(s, "vela-notifications"),
                    timeout=8, what=f"{summary} closed")
            self.check_desktop()
            signals = capture()

        self.assertEqual(self.notification_closed_events(signals),
                         [(notification_id, 2) for notification_id in ids], signals)
        self.assertEqual(self.notification_action_events(signals), [(ids[0], "default")], signals)

    def test_selected_primary_controls_notification_remap_and_keyboard_follows_pointer(self):
        """Notifications follow the selected output; keyboard panels follow the pointer."""
        if not shutil.which("gdbus"):
            self.skipTest("gdbus required for desktop notification")

        self.secondary_output(transform="normal", side="right")
        conf_path = os.path.join(self.vela.env["XDG_CONFIG_HOME"], "Vela", "vela-shell.conf")
        with open(conf_path, "w") as conf:
            conf.write("[display]\nprimaryOutput=HEADLESS-2\n")
        # Allow Config's QFileSystemWatcher/debounce to deliver the update.
        time.sleep(0.5)

        main = next(o for o in self.vela.state()["outputs"] if o["name"] == "HEADLESS-1")
        with self.input_session() as send:
            send("move", main["x"] + 200, main["y"] + 200, "key", "super+v")
            self.vela.wait_for(
                lambda s: (layer := self.layer(s, "vela-clipboard")) and layer["output"] == "HEADLESS-1"
                          and s["focusedLayer"] == "vela-clipboard",
                timeout=8, what="clipboard focused on the pointer's output")
            send("key", "Escape")
            self.vela.wait_for(lambda s: not self.mapped(s, "vela-clipboard"), what="clipboard closed")

        self.send_notification("Hotplug notification", body="Must remain actionable after remapping")
        self.vela.wait_for(
            lambda s: (layer := self.layer(s, "vela-notifications")) and layer["output"] == "HEADLESS-2",
            timeout=8, what="popup on explicitly selected output")

        self.vela.randr("--output", "HEADLESS-2", "--off")
        self.vela.wait_for(
            lambda s: (layer := self.layer(s, "vela-notifications")) and layer["output"] == "HEADLESS-1",
            timeout=8, what="existing popup remapped to fallback")
        self.vela.randr("--output", "HEADLESS-2", "--on")
        state = self.vela.wait_for(
            lambda s: (layer := self.layer(s, "vela-notifications")) and layer["output"] == "HEADLESS-2",
            timeout=8, what="existing popup remapped back to preferred")
        popup = self.layer(state, "vela-notifications")
        # The existing QML delegate must retain its default action after remap.
        self.vela.input("move", popup["x"] + 75, popup["y"] + 55,
                        "sleep", 100, "click", "left")
        self.vela.wait_for(lambda s: not self.mapped(s, "vela-notifications"),
                           timeout=8, what="notification action dismissed the popup")
        self.check_desktop()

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

    def test_a_qt_app_animates_with_its_own_images(self):
        """Settings (Qt, drawn on the GPU) through Vela's title bar and its taskbar
        button: every animation starts, and its snapshots hold the app's images."""
        env = dict(self.vela.client_env)
        env.pop("QT_WAYLAND_RECONNECT", None)
        settings = subprocess.Popen([os.path.join(BUILD, "settings", "vela-settings")], env=env,
                                    stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        self.vela.clients.append(settings)
        state = self.vela.wait_for(lambda s: any(w["app"] == "vela-settings" for w in s.windows), timeout=15,
                                   what="Settings")
        window = next(w["id"] for w in state.windows if w["app"] == "vela-settings")
        self.vela.wait_still(window)
        time.sleep(1.0) # its first frames

        def act(name, *actions):
            mark = len(self.vela.log_text())
            self.vela.input(*actions, "sleep", 400)
            self.vela.wait_for(lambda _: re.search(rf"animation: {name} #\d+ retired", self.vela.log_text()[mark:]),
                               read_state=False, what=name)
            text = self.vela.log_text()[mark:]
            surfaces = [int(m[1]) for m in re.finditer(rf"animation: {name} #\d+ geometry .* surfaces (\d+)", text)]
            self.assertTrue(surfaces and min(surfaces) > 0, f"{name}: the snapshot lacks Settings' images")
            return text

        def button(part):
            w = self.vela.state().window(window)
            return w["x"] + w["w"] - {"close": 23, "maximize": 69, "minimize": 115}[part], w["y"] + 15

        act("morph", "move", *button("maximize"), "sleep", 300, "down", "sleep", 30, "up")
        act("morph", "move", *button("maximize"), "sleep", 300, "down", "sleep", 30, "up")
        text = act("minimize", "move", *button("minimize"), "sleep", 300, "down", "sleep", 30, "up")
        x, y = (float(v) for v in re.findall(r"animation: minimize #\d+ geometry ([-\d.]+) ([-\d.]+)", text)[-1])
        act("restore", "move", int(x), int(y), "sleep", 300, "down", "sleep", 30, "up") # its taskbar button
        self.assertFalse(self.vela.state().window(window)["minimized"])
        act("close", "move", *button("close"), "sleep", 300, "down", "sleep", 30, "up")

    def test_settings_bar_continues_its_content(self):
        """docs/visual-coherence.md §6.6, D8: the shell sends the bars' Mica
        colors, computed as Vela's apps compute their content's, so the bar
        (the compositor's) and Settings' content (Qt's) meet without a seam,
        tinted by the wallpaper."""
        env = dict(self.vela.client_env)
        env.pop("QT_WAYLAND_RECONNECT", None)
        settings = subprocess.Popen([os.path.join(BUILD, "settings", "vela-settings")], env=env,
                                    stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        self.vela.clients.append(settings)
        state = self.vela.wait_for(lambda s: any(w["app"] == "vela-settings" for w in s.windows), timeout=15,
                                   what="Settings")
        window = next(w["id"] for w in state.windows if w["app"] == "vela-settings")
        self.vela.wait_still(window)

        def seam(_):
            w = self.vela.state().window(window)
            image = self.vela.pixels()
            x = w["x"] + w["w"] - 3 * 46 - 10 # between the title and the buttons
            bar, content = image.at(x, w["y"] + 16), image.at(x, w["y"] + 32 + 6)
            return bar == content and bar != (32, 32, 32) # the same, and not the untinted gray
        self.vela.wait_for(seam, timeout=8, read_state=False, what="the bar continuing Settings' content")

    def test_panels_animate(self):
        """Start, Quick Settings, the notification center and Task View don't
        just appear (docs/visual-coherence.md K5): at 300% (Settings' slider,
        so a capture lands inside the animation) the panel's first frames still
        show what's behind its top edge."""
        self.slow_animations()
        for name, key, namespace in (("Start", "super", "vela-start-menu"),
                                     ("Quick Settings", "super+a", "vela-quick-settings"),
                                     ("the notification center", "super+n", "vela-notification-center"),
                                     ("Task View", "super+Tab", "vela-task-view")):
            with self.subTest(panel=name):
                before = self.vela.pixels()
                self.vela.input("key", key)
                # Its first frames: an instant panel would already look settled.
                self.vela.wait_for(lambda s: self.mapped(s, namespace), what=f"{name} open")
                early = self.vela.pixels()
                time.sleep(1.5)
                settled = self.vela.pixels()
                box = settled.changed_bounds(before, height=settled.height - 48)
                self.assertIsNotNone(box, f"{name} didn't open")
                # The panel's top band: sliding in or fading, its first frames
                # still show what's behind it there.
                x0, y0, x1, _ = box
                band = [(x, y) for y in range(y0 + 2, y0 + 42, 4) for x in range(x0 + 4, x1 - 4, 8)]
                moving = sum(1 for x, y in band
                             if max(abs(a - b) for a, b in zip(early.at(x, y), settled.at(x, y))) > 24)
                self.assertGreater(moving, len(band) // 4, f"{name} appeared without an animation")
                self.vela.input("key", "Escape")
                self.vela.wait_for(lambda s: not self.mapped(s, namespace), timeout=5, what=f"{name} closed")
                time.sleep(1.5)

    def test_super_repeatedly_opens_and_closes_the_real_menu(self):
        # One virtual keyboard, as on the user's desktop. Creating a fresh
        # keyboard for each key would briefly change focus and close the menu.
        actions = []
        for _ in range(10):
            actions += ["key", "super", "sleep", "400", "key", "super", "sleep", "350"]
        self.vela.input(*actions)
        self.check_desktop()
        self.assertFalse(self.mapped(self.vela.state(), "vela-start-menu"))

    def use_checkout_themes(self):
        """This checkout's themes and styles in the session's own
        ~/.config/vela/themes/, which wins over the data directories: a build
        tree with no Vela installed has them only there."""
        target = os.path.join(self.vela.env["XDG_CONFIG_HOME"], "vela", "themes")
        os.makedirs(target, exist_ok=True)
        source = os.path.join(ROOT, "themes")
        for name in os.listdir(source):
            if (name.endswith(".conf") or name in ("taskbar", "startmenu", "notifications")) \
                    and not os.path.exists(os.path.join(target, name)):
                os.symlink(os.path.join(source, name), os.path.join(target, name))

    def start_menu_center(self, style):
        """Where Start opens with the taskbar aligned left and this taskbar
        style (none: ""): the horizontal center of its layer."""
        self.use_checkout_themes()
        shell_conf = os.path.join(self.vela.env["XDG_CONFIG_HOME"], "Vela", "vela-shell.conf")
        with open(shell_conf + ".new", "w") as file:
            file.write("[taskbar]\nalignment=left\n")
        os.replace(shell_conf + ".new", shell_conf)
        os.makedirs(os.path.dirname(self.vela.config_path()), exist_ok=True)
        with open(self.vela.config_path(), "w") as conf:
            conf.write(f"taskbar-style={style}\n" if style else "")
        self.vela.command("reload-config")
        time.sleep(1.5) # the shell sees both files
        with self.input_session() as send:
            send("key", "super")
            state = self.vela.wait_for(
                lambda s: self.layer(s, "vela-start-menu") and s["focusedLayer"] == "vela-start-menu",
                what="Start open and focused")
            layer = self.layer(state, "vela-start-menu")
            send("key", "Escape")
            self.vela.wait_for(lambda s: not self.mapped(s, "vela-start-menu"), timeout=5, what="Start closed")
        return layer["x"] + layer["w"] / 2

    def test_start_follows_the_alignment_unless_the_pill_places_the_apps(self):
        # Aligned left, Start opens at the left like the buttons; a fitted
        # pill (Window Glass) keeps its Start button centered, so Start opens
        # above it, in the middle.
        self.assertLess(self.start_menu_center(""), 960 / 2)
        self.assertAlmostEqual(self.start_menu_center("window-glass"), 960, delta=40)
        self.check_desktop()

    def taskbar_height(self, conf):
        """The taskbar's height (its layer's) with this vela.conf."""
        self.use_checkout_themes()
        os.makedirs(os.path.dirname(self.vela.config_path()), exist_ok=True)
        with open(self.vela.config_path(), "w") as file:
            file.write(conf)
        self.vela.command("reload-config")
        time.sleep(1.5) # the shell reads the file
        return self.layer(self.vela.state(), "vela-taskbar")["h"]

    def test_a_floating_pill_holds_its_buttons(self):
        # Vela Floating's pill floats 10 units off the edges: the bar grows
        # by them, so the pill is as tall as Vela's own bar (it was 28 units,
        # its icons and clock cut). Window Glass's 52 already holds its 36.
        self.assertEqual(self.taskbar_height(""), 48)
        self.assertEqual(self.taskbar_height("theme=vela-floating\n"), 48 + 2 * 10)
        self.assertEqual(self.taskbar_height("theme=window-glass\n"), 52)
        self.check_desktop()

    def test_a_floating_pill_keeps_its_highlights_inside(self):
        # Quick settings and the notification center open light the system
        # icons' and the clock's highlights: they stay inside the pill, so the
        # bar's margin under it doesn't change by a pixel. Before, they took
        # the bar's whole height and crossed the pill's edges.
        self.taskbar_height("theme=vela-floating\n")
        output = self.vela.state().output

        def margin():
            path = os.path.join(self.vela.directory, "margin.png")
            self.vela.screenshot(path, region=(0, output["h"] - 10, output["w"], 10))
            with open(path, "rb") as file:
                return file.read()

        rest = margin()
        for key, namespace in (("super+a", "vela-quick-settings"), ("super+n", "vela-notification-center")):
            self.vela.input("key", key)
            self.vela.wait_for(lambda s: self.layer(s, namespace), what=f"{namespace} open")
            time.sleep(1.0) # its entrance and the highlight's fade over
            self.assertTrue(margin() == rest, f"a highlight crossed the pill with {namespace} open")
            self.vela.input("key", "Escape")
            self.vela.wait_for(lambda s: not self.mapped(s, namespace), timeout=5, what=f"{namespace} closed")
        self.check_desktop()

    def test_one_input_session_keeps_the_menu_open_between_lines(self):
        """vela-input - (scripts/recording_core.py's InputSession): one
        keyboard answers OK or ERROR per line and leaves the menu open. A
        new vela-input per action closes Start in the recorder's isolated
        session, though not in this one."""
        session = subprocess.Popen([tool("vela-input"), "-"], env=self.vela.client_env,
                                   stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)

        def send(*actions):
            session.stdin.write("\t".join(actions) + "\n")
            session.stdin.flush()
            return session.stdout.readline().strip()

        try:
            self.assertEqual(send("key", "super"), "OK")
            self.vela.wait_for(lambda s: self.mapped(s, "vela-start-menu"), what="Start open")
            time.sleep(0.5)
            self.assertEqual(send("type", "Files"), "OK")
            self.assertEqual(send("nonsense"), "ERROR")
            time.sleep(0.5)
            self.assertTrue(self.mapped(self.vela.state(), "vela-start-menu"),
                            "a later line of the same session closed Start")
            self.assertEqual(send("key", "Escape"), "OK")
            self.vela.wait_for(lambda s: not self.mapped(s, "vela-start-menu"), timeout=5, what="Start closed")
        finally:
            session.stdin.close()
            status = session.wait(timeout=5)
            session.stdout.close()
        self.assertEqual(status, 1, "a refused line must fail the session")

    def test_reopening_during_close_animation_keeps_the_menu_open(self):
        self.vela.input("key", "super", "sleep", "450", "key", "super", "sleep", "40",
                        "key", "super", "sleep", "600")
        self.check_desktop()
        self.assertTrue(self.mapped(self.vela.state(), "vela-start-menu"),
                        "the previous close animation hid the reopened menu")

    def reopen_trace(self, log, namespace):
        """The layer role, surface and blur object of the panel opened in log."""
        creation = re.search(r'get_layer_surface\(new id zwlr_layer_surface_v1([@#]\d+), '
                             rf'wl_surface([@#]\d+).*?"{namespace}"', log)
        self.assertIsNotNone(creation, f"{namespace} layer surface missing from protocol trace")
        role, surface = map(re.escape, creation.groups())
        # A new role on every opening: configure and ACK precede its buffer.
        configure = re.search(rf'zwlr_layer_surface_v1{role}\.configure\(', log)
        ack = re.search(rf'zwlr_layer_surface_v1{role}\.ack_configure\(', log)
        attach = re.search(rf'wl_surface{surface}\.attach\(wl_buffer', log)
        self.assertIsNotNone(configure)
        self.assertIsNotNone(ack)
        self.assertIsNotNone(attach)
        self.assertLess(configure.start(), ack.start())
        self.assertLess(ack.start(), attach.start())
        # Hidden, it unmaps without its role (docs/shell-graphics-memory.md).
        self.assertRegex(log, rf'zwlr_layer_surface_v1{role}\.destroy\(\)')
        return creation[2]

    def test_reopened_menu_keeps_its_surface_and_blur(self):
        """Reopened within 10 s, Start maps its kept surface again, with a
        new layer role and the same blur."""
        surfaces = []
        for _ in range(3):
            offset = len(self.vela.log_text())
            self.vela.input("key", "super", "sleep", "450", "key", "super", "sleep", "350")
            self.check_desktop()
            log = self.vela.log_text()[offset:]
            surfaces.append(self.reopen_trace(log, "vela-start-menu"))
            surface = re.escape(surfaces[-1])
            self.assertNotRegex(log, rf'wl_surface{surface}\.destroy\(\)',
                                "hidden Start gave its surface back within 10 s")
            if len(surfaces) == 1:
                effect = re.search(r'get_background_effect\(new id ext_background_effect_surface_v1'
                                   rf'([@#]\d+), wl_surface{surface}\)', log)
                self.assertIsNotNone(effect, "the menu has no compositor blur")
            self.assertRegex(log, rf'ext_background_effect_surface_v1{re.escape(effect[1])}'
                                 r'\.set_blur_region\(wl_region', "reopened menu lost compositor blur")
        self.assertEqual(len(set(surfaces)), 1, "Start reopened on another surface within 10 s")

    def test_other_panels_reopen_on_their_kept_surface(self):
        for key, namespace in [("super+a", "vela-quick-settings"),
                               ("super+n", "vela-notification-center"), ("super+v", "vela-clipboard")]:
            with self.subTest(panel=namespace):
                surfaces = []
                for _ in range(3):
                    offset = len(self.vela.log_text())
                    self.vela.input("key", key, "sleep", "450", "key", "Escape", "sleep", "350")
                    self.check_desktop()
                    self.assertFalse(self.mapped(self.vela.state(), namespace))
                    surfaces.append(self.reopen_trace(self.vela.log_text()[offset:], namespace))
                self.assertEqual(len(set(surfaces)), 1, f"{namespace} reopened on another surface")

    # ------------------------------------------------------ Quick Settings --
    # docs/visual-coherence.md §6.9 and §6.10. Its window is the panel with
    # 46 units of room for the shadow, cut 12 units from the output's edge and
    # from the taskbar.

    QS = "vela-quick-settings"
    ROOM = 46

    def panel_box(self, layer):
        """Where the panel rests in its window, in output pixels (scale 1)."""
        return (layer["x"] + self.ROOM, layer["y"] + self.ROOM,
                layer["x"] + layer["w"] - 12, layer["y"] + layer["h"] - 12)

    def test_quick_settings_repeatedly_opens_and_closes(self):
        actions = []
        for _ in range(10):
            actions += ["key", "super+a", "sleep", "400", "key", "super+a", "sleep", "350"]
        self.vela.input(*actions)
        self.check_desktop()
        self.vela.wait_for(lambda s: not self.mapped(s, self.QS), what="Quick Settings closed")

    def test_reopening_quick_settings_during_its_exit_turns_back(self):
        """Reopened while leaving, it turns back: its window never goes away."""
        process = self.background_input("key", "super+a", "sleep", "600", "key", "super+a", "sleep", "60",
                                        "key", "super+a", "sleep", "800")
        self.vela.wait_for(lambda s: self.mapped(s, self.QS), what="Quick Settings open")
        while process.poll() is None:
            self.assertTrue(self.mapped(self.vela.state(), self.QS), "it closed before turning back")
        self.check_desktop()
        self.assertTrue(self.mapped(self.vela.state(), self.QS))

    def test_a_click_in_quick_settings_shadow_closes_it(self):
        """The room around the panel is its window's: a click there closes it
        like a click outside; on the panel's own background it doesn't."""
        self.vela.input("key", "super+a")
        layer = self.settled_layer(self.QS)
        self.vela.input("key", "Escape")
        self.vela.wait_for(lambda s: not self.mapped(s, self.QS), what="Quick Settings closed")
        left, top, right, bottom = self.panel_box(layer)
        # On the panel, in its margin left of the tiles.
        self.vela.input("key", "super+a", "sleep", "900", "move", left + 6, (top + bottom) // 2,
                        "click", "left", "sleep", "700")
        self.assertTrue(self.mapped(self.vela.state(), self.QS), "a click on the panel closed it")
        self.vela.input("key", "Escape")
        self.vela.wait_for(lambda s: not self.mapped(s, self.QS), what="Quick Settings closed")
        # In the shadow's room, left of the panel.
        self.vela.input("key", "super+a", "sleep", "900", "move", layer["x"] + 20, (top + bottom) // 2,
                        "click", "left", "sleep", "700")
        self.vela.wait_for(lambda s: not self.mapped(s, self.QS), timeout=3,
                           what="Quick Settings closed by a click in its shadow")
        self.check_desktop()

    # ---------------------------------------------------- the other panels --
    # docs/visual-coherence.md §6.9: Start, the Notification Center and the
    # clipboard on PanelMotion, like Quick Settings: (key, namespace, units
    # of shadow room left of the panel). Start is centered: room on both
    # sides; the others touch the output's right edge.

    EDGE_PANELS = (("super", "vela-start-menu"), ("super+n", "vela-notification-center"),
                   ("super+v", "vela-clipboard"))

    def test_edge_panels_repeatedly_open_and_close(self):
        for key, namespace in self.EDGE_PANELS[1:]: # Start: test_super_repeatedly_opens_and_closes_the_real_menu
            with self.subTest(panel=namespace):
                actions = []
                for _ in range(10):
                    actions += ["key", key, "sleep", "400", "key", key, "sleep", "350"]
                self.vela.input(*actions)
                self.check_desktop()
                self.vela.wait_for(lambda s: not self.mapped(s, namespace), what=f"{namespace} closed")

    def test_reopening_edge_panels_during_their_exit_turns_back(self):
        """Reopened while leaving, each turns back: its window never goes
        away."""
        for key, namespace in self.EDGE_PANELS:
            with self.subTest(panel=namespace):
                process = self.background_input("key", key, "sleep", "600", "key", key, "sleep", "60",
                                                "key", key, "sleep", "800")
                self.vela.wait_for(lambda s: self.mapped(s, namespace), what=f"{namespace} open")
                while process.poll() is None:
                    self.assertTrue(self.mapped(self.vela.state(), namespace), "it closed before turning back")
                self.check_desktop()
                self.assertTrue(self.mapped(self.vela.state(), namespace))
                self.vela.input("key", "Escape")
                self.vela.wait_for(lambda s: not self.mapped(s, namespace), what=f"{namespace} closed")

    def test_a_click_in_an_edge_panels_shadow_closes_it(self):
        """As for Quick Settings: a click in the room left of the panel
        closes it, one on the panel's own background doesn't."""
        for key, namespace in self.EDGE_PANELS:
            with self.subTest(panel=namespace):
                self.vela.input("key", key)
                layer = self.settled_layer(namespace)
                self.vela.input("key", "Escape")
                self.vela.wait_for(lambda s: not self.mapped(s, namespace), what=f"{namespace} closed")
                left, top, right, bottom = self.panel_box(layer)
                # Low in the panel: the Notification Center's calendar, below
                # the gap between its two panels.
                y = bottom - 40
                self.vela.input("key", key, "sleep", "900", "move", left + 6, y, "click", "left", "sleep", "700")
                self.assertTrue(self.mapped(self.vela.state(), namespace), "a click on the panel closed it")
                self.vela.input("key", "Escape")
                self.vela.wait_for(lambda s: not self.mapped(s, namespace), what=f"{namespace} closed")
                self.vela.input("key", key, "sleep", "900", "move", layer["x"] + 20, y, "click", "left",
                                "sleep", "700")
                self.vela.wait_for(lambda s: not self.mapped(s, namespace), timeout=3,
                                   what=f"{namespace} closed by a click in its shadow")
                self.check_desktop()

    def test_dialogs_leave_animated_menus_and_task_view_at_once(self):
        """docs/visual-coherence.md D16 and K5: dialogs and panels leave with
        an animation (`normal`, 600 ms at 300%), menus and Task View vanish
        at once."""
        self.slow_animations()
        # A panel opened from the keyboard first: a new virtual keyboard's
        # first key may be lost, and Properties is closed with one.
        cases = (("the clipboard", lambda: self.vela.input("key", "super+v"), "vela-clipboard", True),
                 ("Properties", lambda: self.shell_command(f'properties {json.dumps([self.vela.directory])}'),
                  "vela-properties", True),
                 ("the desktop menu", lambda: self.vela.input("move", 900, 500, "sleep", "300", "click", "right"),
                  "vela-context-menu", False),
                 ("Task View", lambda: self.vela.input("key", "super+Tab"), "vela-task-view", False))
        took = {}
        for name, show, namespace, _ in cases:
            show()
            self.vela.wait_for(lambda s: self.mapped(s, namespace), what=f"{name} open")
            time.sleep(1.5)
            # From the moment Escape was sent: vela-input's own startup
            # mustn't count as the panel's exit animation.
            self.vela.input("key", "Escape")
            start = time.monotonic()
            self.vela.wait_for(lambda s: not self.mapped(s, namespace), timeout=5, what=f"{name} closed")
            took[name] = time.monotonic() - start
            time.sleep(0.5)
        self.check_desktop()
        for name, _, _, animated in cases:
            with self.subTest(panel=name):
                if animated:
                    self.assertGreater(took[name], 0.45, f"{name} vanished at once: {took}")
                else:
                    self.assertLess(took[name], 0.3, f"{name} left with an animation: {took}")

    def settled_layer(self, namespace):
        """The layer once its geometry has stayed the same for a second (the
        volume's row appears when the audio service answers)."""
        last, since = None, time.monotonic()
        deadline = since + 10
        while time.monotonic() < deadline:
            layer = self.layer(self.vela.state(), namespace)
            box = layer and (layer["x"], layer["y"], layer["w"], layer["h"])
            if box != last:
                last, since = box, time.monotonic()
            elif layer and time.monotonic() - since >= 1.0:
                return layer
            time.sleep(0.05)
        self.fail(f"{namespace} doesn't settle: {last}")

    def panel_top(self, image, x0, y0, y1):
        """The panel's top edge in a capture: the first row of [y0, y1) whose
        color jumps from the row above (the shadow only darkens smoothly)."""
        for y in range(y0 + 1, y1):
            if max(abs(a - b) for a, b in zip(image.at(x0, y), image.at(x0, y - 1))) > 25:
                return y
        return None

    def test_quick_settings_height_between_pages(self):
        """Going to a page and back, the window changes height twice, before
        the panel grows and after it shrinks, never on a frame of the panel's
        animation, and ends as the panel plus its shadow's room."""
        self.vela.input("key", "super+a")
        main = self.settled_layer(self.QS)
        self.vela.input("key", "Escape")
        self.vela.wait_for(lambda s: not self.mapped(s, self.QS), what="Quick Settings closed")
        output = self.vela.state().output
        self.assertEqual(main["x"] + main["w"], output["w"], "not at the output's right edge")
        self.assertEqual(main["y"] + main["h"], output["h"] - 48, "not on the taskbar")
        x = main["x"] + self.ROOM + 10 # in the panel's left margin
        main_top = main["y"] + self.ROOM

        # Win+Ctrl+V: the sound page, which every machine has (it's taller).
        process = self.background_input("key", "super+a", "sleep", "900", "key", "super+ctrl+v", "sleep", "1200",
                                        "key", "Escape", "sleep", "1200")
        heights, tops = [], []
        while process.poll() is None:
            layer = self.layer(self.vela.state(), self.QS)
            if layer is None:
                continue
            if not heights or heights[-1] != (layer["y"], layer["h"]):
                heights.append((layer["y"], layer["h"]))
            if layer["h"] > main["h"] and len(tops) < 12:
                # The panel's top while it grows, in a thin strip.
                path = os.path.join(self.vela.directory, "strip.png")
                self.vela.screenshot(path, region=(x, 0, 1, layer["y"] + layer["h"]))
                tops.append(self.panel_top(Image.read(path), 0, layer["y"] + 1, layer["y"] + layer["h"]))
        self.check_desktop()
        self.assertEqual(len(heights), 3, f"the window resized on the panel's frames: {heights}")
        self.assertEqual(heights[0], (main["y"], main["h"]))
        self.assertEqual(heights[2], (main["y"], main["h"]))
        page_y, page_h = heights[1]
        self.assertGreater(page_h, main["h"])
        self.assertEqual(page_y + page_h, main["y"] + main["h"], "the window's bottom moved")
        page_top = page_y + self.ROOM
        # The panel grew inside the larger window: some frames in between.
        self.assertTrue(any(t is not None and page_top < t < main_top for t in tops),
                        f"the panel jumped to its height: tops {tops}, from {main_top} to {page_top}")
        # Back on the main page, still open: the panel fills its window but
        # the room.
        layer = self.settled_layer(self.QS)
        self.assertEqual((layer["y"], layer["h"]), (main["y"], main["h"]))
        image = self.vela.pixels()
        self.assertEqual(self.panel_top(image, x, layer["y"] + 1, layer["y"] + layer["h"]), main_top)

    def test_panels_opened_from_the_keyboard_follow_the_focused_display(self):
        """The volume indicator, Start and quick settings belong on the display
        the user is working on: with a fullscreen video on the
        second monitor they would otherwise open on the first one, where nobody
        is looking (the volume keys seem to do nothing)."""
        self.vela.command("test-output add 1920x1080")
        state = self.vela.wait_for(lambda s: len(s["outputs"]) == 2, what="two displays")
        second = next(o for o in state["outputs"] if o["name"] == "HEADLESS-2")
        self.vela.input("move", second["x"] + second["w"] // 2, second["y"] + second["h"] // 2)
        window = self.vela.open_window(1920, 1080, command=[tool("vela-pattern"), "--fullscreen-parent", "1920", "1080"])
        state = self.vela.wait_for(lambda s: s["focused"] == window and s.window(window)["fullscreen"],
                                   what="a fullscreen window on the second display")
        self.assertEqual(state.window(window)["output"], "HEADLESS-2")
        def open_and_close(key, namespace):
            # One virtual keyboard per scene: a new one sends its keymap first
            # and can lose the Escape, or take the keyboard from the panel.
            with self.input_session() as send:
                send("key", key)
                state = self.vela.wait_for(lambda s: self.layer(s, namespace) and s["focusedLayer"] == namespace,
                                           what=f"{namespace} open and focused")
                send("key", "Escape")
                self.vela.wait_for(lambda s: not self.mapped(s, namespace), timeout=5, what=f"{namespace} closed")
            return self.layer(state, namespace)["output"]

        for key, namespace in (("super", "vela-start-menu"), ("super+a", "vela-quick-settings"),
                               ("super+x", "vela-context-menu")):
            with self.subTest(panel=namespace):
                self.assertEqual(open_and_close(key, namespace), "HEADLESS-2")
        # Restart the real receiver with the same focused fullscreen client.
        self.shell.kill()
        self.shell.wait(timeout=5 * TIME_SCALE)
        self.vela.wait_for(lambda s: not self.mapped(s, "vela-taskbar"), what="old shell gone")
        self.start_shell()
        self.vela.wait_for(
            lambda s: s["focused"] == window and any(layer["namespace"] == "vela-wallpaper"
                and layer["mapped"] and layer["output"] == "HEADLESS-2" for layer in s["layers"]),
            what="fullscreen still focused and replacement shell mapped on secondary output")
        self.assertEqual(open_and_close("super", "vela-start-menu"), "HEADLESS-2")
        self.vela.command("test-output remove HEADLESS-2")
        self.vela.wait_for(lambda s: len(s["outputs"]) == 1, what="secondary display removed")
        self.vela.input("key", "super+a")
        state = self.vela.wait_for(lambda s: self.layer(s, "vela-quick-settings"),
                                   what="quick settings after hotplug")
        self.assertEqual(self.layer(state, "vela-quick-settings")["output"], "HEADLESS-1")
        self.check_desktop()

    def test_a_kept_panel_reopens_on_the_display_in_use(self):
        """Closed less than 10 s ago, a panel still has its surface
        (docs/shell-graphics-memory.md). Opened from the keyboard on the same
        display, it maps that surface again; on another display it goes there
        all the same, on a new surface, and gives the old one back."""
        self.vela.command("test-output add 1920x1080")
        state = self.vela.wait_for(lambda s: len(s["outputs"]) == 2, what="two displays")
        outputs = {o["name"]: o for o in state["outputs"]}
        for namespace, key in (("vela-start-menu", "super"), ("vela-quick-settings", "super+a")):
            with self.subTest(panel=namespace):
                previous = None
                for name in ("HEADLESS-1", "HEADLESS-1", "HEADLESS-2", "HEADLESS-2", "HEADLESS-1"):
                    output = outputs[name]
                    offset = len(self.vela.log_text())
                    with self.input_session() as send:
                        # With no window, the display in use is the pointer's.
                        send("move", output["x"] + output["w"] // 2, output["y"] + output["h"] // 2,
                             "sleep", 200, "key", key)
                        state = self.vela.wait_for(
                            lambda s: self.layer(s, namespace) and s["focusedLayer"] == namespace,
                            what=f"{namespace} open on {name}")
                        layer = self.layer(state, namespace)
                        self.assertEqual(layer["output"], name)
                        self.assertGreaterEqual(layer["x"], output["x"])
                        self.assertLessEqual(layer["x"] + layer["w"], output["x"] + output["w"])
                        send("key", "Escape")
                        self.vela.wait_for(lambda s: not self.mapped(s, namespace), timeout=5,
                                           what=f"{namespace} closed")
                    log = self.vela.log_text()[offset:]
                    surface = self.reopen_trace(log, namespace)
                    if previous and previous[0] == name:
                        self.assertEqual(surface, previous[1], f"{namespace} gave its surface back within 10 s")
                    elif previous:
                        self.assertNotEqual(surface, previous[1], f"{namespace} kept its surface on {name}")
                        self.assertRegex(log, rf'wl_surface{re.escape(previous[1])}\.destroy\(\)',
                                         f"{namespace} kept its surface for {previous[0]}")
                    previous = (name, surface)
        self.check_desktop()


class KeyboardPanelsWithoutAudio(RealShell):
    """Panels opened from the keyboard with no audio service: the wheel on
    the volume icon shows no indicator. PipeWire points nowhere, so nothing
    here can change this machine's volume."""

    shell_env = {"PIPEWIRE_RUNTIME_DIR": "/nonexistent/vela-test-pipewire",
                 "PIPEWIRE_REMOTE": "vela-test-no-pipewire"}

    def test_alt_tab_and_the_taskbar_wheel_leave_the_display_in_use(self):
        """Alt+Tab opens on the focused window's display too. The wheel on
        the main taskbar's volume icon, with no indicator to show, must not
        leave that taskbar's display to the next panel opened from the
        keyboard."""
        self.vela.command("test-output add 1920x1080")
        state = self.vela.wait_for(lambda s: len(s["outputs"]) == 2, what="two displays")
        second = next(o for o in state["outputs"] if o["name"] == "HEADLESS-2")
        self.vela.input("move", second["x"] + 300, second["y"] + 300)
        first = self.vela.open_window(400, 300)
        other = self.vela.open_window(400, 300)
        self.vela.wait_for(lambda s: s["focused"] == other and s.window(first)["output"] == "HEADLESS-2"
                           and s.window(other)["output"] == "HEADLESS-2", what="two windows on the second display")
        def main_bar(s):
            return next((layer for layer in s["layers"] if layer["namespace"] == "vela-taskbar"
                         and layer["mapped"] and layer["output"] == "HEADLESS-1"), None)
        bar = main_bar(self.vela.wait_for(main_bar, what="the main taskbar"))
        with self.input_session() as send:
            send("keydown", "alt", "key", "Tab")
            state = self.vela.wait_for(lambda s: self.layer(s, "vela-switcher"), what="Alt+Tab shown")
            self.assertEqual(self.layer(state, "vela-switcher")["output"], "HEADLESS-2")
            send("keyup", "alt")
            self.vela.wait_for(lambda s: not self.mapped(s, "vela-switcher"), timeout=5, what="Alt+Tab closed")
            focused = self.vela.state()["focused"]
            self.assertIn(focused, (first, other))
            # A taskbar menu dismissed with nothing chosen leaves no output
            # behind either (CodeRabbit on #320).
            send("move", bar["x"] + 300, bar["y"] + bar["h"] // 2, "sleep", 300, "click", "right")
            state = self.vela.wait_for(lambda s: self.layer(s, "vela-context-menu"), what="the taskbar menu")
            self.assertEqual(self.layer(state, "vela-context-menu")["output"], "HEADLESS-1")
            send("key", "Escape")
            self.vela.wait_for(lambda s: not self.mapped(s, "vela-context-menu"), timeout=5, what="menu closed")
            self.vela.wait_for(lambda s: s["focused"] == focused, what="focus unchanged after the menu")
            send("key", "super")
            state = self.vela.wait_for(
                lambda s: self.layer(s, "vela-start-menu") and s["focusedLayer"] == "vela-start-menu",
                what="Start open after the menu")
            self.assertEqual(self.layer(state, "vela-start-menu")["output"], "HEADLESS-2")
            send("key", "Escape")
            self.vela.wait_for(lambda s: not self.mapped(s, "vela-start-menu"), timeout=5, what="Start closed")
            # The volume icon, just left of the clock on the main taskbar.
            x, y = bar["x"] + bar["w"] - 110, bar["y"] + bar["h"] // 2
            send("move", x, y, "sleep", 300, "move", x + 1, y, "sleep", 300, "scroll", 1, "sleep", 300)
            self.assertFalse(self.mapped(self.vela.state(), "vela-volume-osd"), "an audio service answered")
            # Back on the second display's window, the keyboard opens Start.
            send("move", second["x"] + 300, second["y"] + 300, "sleep", 200)
            self.vela.wait_for(lambda s: s["focused"] == focused, what="focus unchanged")
            send("key", "super")
            state = self.vela.wait_for(
                lambda s: self.layer(s, "vela-start-menu") and s["focusedLayer"] == "vela-start-menu",
                what="Start open and focused")
            self.assertEqual(self.layer(state, "vela-start-menu")["output"], "HEADLESS-2")
            send("key", "Escape")
            self.vela.wait_for(lambda s: not self.mapped(s, "vela-start-menu"), timeout=5, what="Start closed")
        self.check_desktop()


class VolumeDisplay(RealShell):
    """The real volume OSD with a private PipeWire graph."""

    def setUp(self):
        sys.path.insert(0, os.path.join(ROOT, "tests", "audio"))
        try:
            from fixture import AudioFixture, missing_tools
        finally:
            sys.path.pop(0)
        if missing := missing_tools():
            self.skipTest("Missing audio fixture tools: " + ", ".join(missing))
        self.audio = AudioFixture()
        self.audio.start()
        self.addCleanup(self.audio.stop)
        self.shell_env = {"PIPEWIRE_RUNTIME_DIR": self.audio.env["XDG_RUNTIME_DIR"],
                          "PIPEWIRE_REMOTE": "pipewire-0",
                          "DBUS_SYSTEM_BUS_ADDRESS": self.audio.env["DBUS_SYSTEM_BUS_ADDRESS"]}
        super().setUp()

    def test_volume_osd_follows_fullscreen_and_focus_changes(self):
        self.vela.command("test-output add 1920x1080")
        state = self.vela.wait_for(lambda s: len(s["outputs"]) == 2, what="two displays")
        main, second = (next(o for o in state["outputs"] if o["name"] == name)
                        for name in ("HEADLESS-1", "HEADLESS-2"))
        self.vela.wait_for(
            lambda s: any(layer["namespace"] == "vela-taskbar" and layer["mapped"]
                          and layer["output"] == "HEADLESS-2" for layer in s["layers"]),
            what="secondary Qt taskbar mapped")
        self.vela.input("move", main["x"] + 200, main["y"] + 200)
        first = self.vela.open_window(300, 200)
        self.vela.wait_for(lambda s: s["focused"] == first and s.window(first)["output"] == "HEADLESS-1")
        self.vela.input("move", second["x"] + 200, second["y"] + 200)
        window = self.vela.open_window(1920, 1080, command=[tool("vela-pattern"), "--fullscreen-parent", "1920", "1080"])
        self.vela.wait_for(lambda s: s["focused"] == window and s.window(window)["fullscreen"]
                           and s.window(window)["output"] == "HEADLESS-2")

        namespace = "vela-volume-osd"

        def request_volume(s):
            if self.layer(s, namespace):
                return True
            # The asynchronous audio client may not yet have received defaults.
            self.vela.keys("XF86AudioRaiseVolume")
            return False

        state = self.vela.wait_for(request_volume, timeout=10, interval=0.25, what="volume OSD on fullscreen")
        self.assertEqual(self.layer(state, namespace)["output"], "HEADLESS-2")
        self.vela.input("move", *self._window_center(first), "click", "left")
        self.vela.wait_for(lambda s: s["focused"] == first, what="first display focused")
        self.vela.keys("XF86AudioLowerVolume")
        state = self.vela.wait_for(lambda s: (layer := self.layer(s, namespace))
                                   and layer["output"] == "HEADLESS-1", what="volume OSD on first display")
        self.assertEqual(self.layer(state, namespace)["output"], "HEADLESS-1")
        self.check_desktop()

    def _window_center(self, identifier):
        window = self.vela.state().window(identifier)
        return window["x"] + window["w"] // 2, window["y"] + window["h"] // 2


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
class PanelGraphics(RealShell):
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
        self.assertNotEqual(self.surface(reopened), surface, "reopened after the release on the old surface")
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


class PanelBlur(RealShell):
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


class HostIsolation(RealShell):
    """The real shell gets nothing of the machine running the tests, or of
    the session they were started from (harness.hermetic_environment,
    docs/testing.md): with the host's system bus, a low mouse battery's
    notification covered the panels other tests look at."""

    HOST_ONLY = ("QT_QPA_PLATFORMTHEME", "XDG_CURRENT_DESKTOP", "XDG_SESSION_TYPE", "KDE_SESSION_VERSION",
                 "PIPEWIRE_REMOTE", "PULSE_SERVER", "AT_SPI_BUS_ADDRESS", "XKB_DEFAULT_LAYOUT", "XCURSOR_THEME",
                 "VELA_SECRET_BACKEND", "LC_ALL", "LC_TIME", "LANGUAGE")

    @staticmethod
    def process_environment(pid):
        with open(f"/proc/{pid}/environ", "rb") as file:
            pairs = file.read().split(b"\0")
        return dict(pair.decode(errors="replace").split("=", 1) for pair in pairs if b"=" in pair)

    def test_the_shell_gets_nothing_of_the_host(self):
        isolated = harness._ISOLATED_DIRECTORY
        self.assertIsNotNone(isolated, "run the functional tests with run.py (ctest), which isolates them")
        env = self.process_environment(self.shell.pid)
        inside = lambda path: os.path.commonpath([isolated, path]) == isolated # noqa: E731
        self.assertTrue(inside(env["XDG_RUNTIME_DIR"]), env["XDG_RUNTIME_DIR"])
        self.assertTrue(inside(env["XDG_CONFIG_DIRS"]), env["XDG_CONFIG_DIRS"])
        for view in env["XDG_DATA_DIRS"].split(":"):
            self.assertTrue(inside(view), view)
            self.assertFalse(os.path.exists(os.path.join(view, "applications")), view)
            self.assertFalse(os.path.exists(os.path.join(view, "vela")), view)
        system_bus = env["DBUS_SYSTEM_BUS_ADDRESS"].removeprefix("unix:path=")
        for missing in (system_bus, env["VELA_LOCALED_KEYBOARD"], env["VELA_OS_RELEASE"]):
            self.assertTrue(inside(missing), missing)
            self.assertFalse(os.path.exists(missing), missing)
        self.assertEqual(os.listdir(env["VELA_POWER_SUPPLY"]), [])
        self.assertNotEqual(env["DBUS_SESSION_BUS_ADDRESS"], os.environ.get("DBUS_SESSION_BUS_ADDRESS"))
        self.assertEqual((env["LANG"], env["TZ"]), ("C.UTF-8", "UTC"))
        for key in self.HOST_ONLY:
            self.assertNotIn(key, env)

    def test_a_new_session_shows_no_notification(self):
        # The battery notices read UPower as the shell starts: a few seconds
        # cover their first readings (a low battery showed within two).
        deadline = time.monotonic() + 4 * TIME_SCALE
        while time.monotonic() < deadline:
            self.assertFalse(self.mapped(self.vela.state(), "vela-notifications"),
                             "a notification appeared in a fresh session: something of the host reached it")
            time.sleep(0.1)


class HostIsolationControl(RealShell):
    """The other side of HostIsolation.test_a_new_session_shows_no_notification,
    on any machine: given a system bus whose UPower has a mouse at 10%
    (fake_upower.py), the same shell does show a notification, so finding
    none in an isolated session means the host's bus didn't reach it."""

    @classmethod
    def setUpClass(cls):
        super().setUpClass()
        if not shutil.which("dbus-daemon"):
            raise unittest.SkipTest("needs dbus-daemon")
        # Check the imports in the same interpreter that runs fake_upower.py.
        imports = "import dbus.mainloop.glib; import dbus.service; from gi.repository import GLib"
        if subprocess.run([sys.executable, "-c", imports], capture_output=True).returncode:
            raise unittest.SkipTest("needs dbus-python and PyGObject with GLib")

    def prepare_shell(self):
        bus = PrivateBus()
        address = bus.start()
        self.addCleanup(bus.stop)
        fake = subprocess.Popen([sys.executable, os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                                              "fake_upower.py"), address],
                                stdout=subprocess.PIPE, start_new_session=True)
        self.addCleanup(fake.stdout.close)
        self.addCleanup(harness.stop_process_group, fake)
        self.assertEqual(fake.stdout.readline().strip(), b"ready")
        self.shell_env = {"DBUS_SYSTEM_BUS_ADDRESS": address}

    def test_a_low_battery_on_the_system_bus_shows_a_notification(self):
        self.vela.wait_for(lambda s: self.mapped(s, "vela-notifications"), timeout=8,
                           what="the fake mouse's low battery notification")


class ExpressiveShell(RealShell):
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

    def open_panel(self, send, key, namespace):
        send("key", key, "sleep", 900)
        state = self.vela.wait_for(lambda s: self.layer(s, namespace), timeout=8, what=f"{namespace} open")
        return self.layer(state, namespace)

    def close_panel(self, send, namespace):
        send("key", "Escape")
        self.vela.wait_for(lambda s: not self.mapped(s, namespace), timeout=5, what=f"{namespace} closed")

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

    send_notification = QtShell.send_notification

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

    use_checkout_themes = QtShell.use_checkout_themes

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

class StartLetters(RealShell):
    """A letter of Start's All apps keeps only its apps (docs/start-menu.md
    §5.3), here from the keyboard's way: End then reaches the letter's last
    app, not the list's; the first Esc lets go and Start stays open, the
    next closes it."""

    shell_settings = "[start]\nletterFilter=keyboard, escape\n"
    open_panel = ExpressiveShell.open_panel

    def test_a_letter_keeps_only_its_apps(self):
        applications = os.path.join(self.vela.env["XDG_DATA_HOME"], "applications")
        os.makedirs(applications, exist_ok=True)
        marker = os.path.join(self.vela.directory, "launched-letter-probe")
        # Last among the Q's; Zulu, after it among all apps, must not be
        # what End reaches.
        with open(os.path.join(applications, "vela-letter-probe.desktop"), "w") as file:
            file.write(f"[Desktop Entry]\nType=Application\nName=Qzzzz Letter Probe\nExec=/usr/bin/touch {marker}\n")
        with open(os.path.join(applications, "vela-letter-after.desktop"), "w") as file:
            file.write("[Desktop Entry]\nType=Application\nName=Zzzzz Letter Probe\nExec=/usr/bin/true\n")
        with self.input_session() as send:
            self.open_panel(send, "super", "vela-start-menu")
            send("key", "alt+q", "sleep", 400, "key", "Escape", "sleep", 400)
            self.assertTrue(self.mapped(self.vela.state(), "vela-start-menu"), "the first Esc closed Start")
            send("key", "Escape")
            self.vela.wait_for(lambda s: not self.mapped(s, "vela-start-menu"), timeout=5, what="Start closed")
            self.open_panel(send, "super", "vela-start-menu")
            send("key", "alt+q", "sleep", 400, "key", "End", "sleep", 300, "key", "Return")
            self.vela.wait_for(lambda _: os.path.exists(marker), timeout=8, read_state=False,
                               what="the letter's last app launched")
            self.vela.wait_for(lambda s: not self.mapped(s, "vela-start-menu"), timeout=5, what="Start closed")

if __name__ == "__main__":
    unittest.main()
