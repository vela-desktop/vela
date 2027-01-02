# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""The actual Qt shell: its panels (Start, Quick Settings, the edge panels),
the clipboard, keyboard displays and shortcuts, isolation from the host.

Fake shell sockets and vela-panel cannot exercise Qt's layer-surface lifecycle.
Run the real shell on a private session bus and isolated configuration.
RealShell sets it up for this module and for test_shell_notifications.py,
test_shell_outputs.py, test_shell_taskbar.py, test_shell_look.py and
test_shell_open_with.py, split so that each stays well within its CTest timeout.
"""

import json
import os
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
from harness import BUILD, ROOT, TIME_SCALE, Image, PrivateBus, Session, SurfaceChanges, tool

SHELL = os.path.join(BUILD, "shell", "vela-shell")


GRADIENT = ('<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 100 100">'
            '<linearGradient id="g" x2="1" y2="1">'
            '<stop stop-color="#15324a"/><stop offset="1" stop-color="#da805a"/>'
            '</linearGradient><path fill="url(#g)" d="M0 0H100V100H0Z"/></svg>')


def preview_counts(log):
    """Count terminal events, including reuse of Wayland object IDs."""
    events = re.findall(r"ext_image_copy_capture_frame_v1[#@]\d+\.(ready|failed)\(", log)
    return events.count("ready"), events.count("failed")


@unittest.skipUnless(os.path.exists(SHELL), "vela-shell not built (VELA_BUILD_SHELL=OFF)")
class RealShell(unittest.TestCase):
    """The real Qt desktop on a headless output: its setup, no tests."""

    wallpaper = GRADIENT
    compositor_env = {} # more for the compositor (fake monitors, test_brightness.py)
    shell_env = {} # more for the shell (a stopped clock, test_personalization.py)
    shell_settings = ""
    change_surfaces = False

    def prepare_shell(self):
        pass

    def setUp(self):
        # Nothing it would activate may reach the session these tests run in.
        self.bus = PrivateBus()
        address = self.bus.start()
        self.addCleanup(self.bus.stop)
        session = Session
        if self.change_surfaces:
            self.surfaces = SurfaceChanges(self)
            session = self.surfaces.session
        self.vela = session(size="1920x1080@100", env={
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
        """Run the sequence on one virtual keyboard while the test watches."""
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

    def open_panel(self, send, key, namespace):
        send("key", key, "sleep", 900)
        state = self.vela.wait_for(lambda s: self.layer(s, namespace), timeout=8, what=f"{namespace} open")
        return self.layer(state, namespace)

    def close_panel(self, send, namespace):
        send("key", "Escape")
        self.vela.wait_for(lambda s: not self.mapped(s, namespace), timeout=5, what=f"{namespace} closed")


class DesktopMenus(RealShell):
    def desktops(self):
        return self.vela.query("workspace new\nworkspace new\nworkspace rename 1 Same\n"
                               "workspace rename 2 Same\nworkspaces")["ids"]

    def task_view_menu(self, send):
        send("key", "super+Tab")
        layer = self.layer(self.vela.wait_for(lambda s: self.mapped(s, "vela-task-view"),
                                             what="Task View"), "vela-task-view")
        # Three desktops and New desktop, 208 wide with a gap of 16.
        send("sleep", "450", "move", layer["x"] + layer["w"] // 2 - 112,
             layer["y"] + layer["h"] - 110, "sleep", "250", "click", "right")
        self.vela.wait_for(lambda s: s["focusedLayer"] == "vela-context-menu", what="the desktop menu")

    def test_task_view_close_after_reorder(self):
        first, _, last = self.desktops()
        with self.input_session() as send:
            self.task_view_menu(send)
            self.vela.command("workspace move 1 2")
            send("sleep", "300", "key", "End", "key", "Return")
            self.vela.wait_for(lambda s: s["workspaces"] == 2, what="the selected desktop closed")
        self.assertEqual(self.vela.query("workspaces")["ids"], [first, last])
        self.check_desktop()

    def test_task_view_reorder_while_editing(self):
        first, selected, last = self.desktops()
        with self.input_session() as send:
            self.task_view_menu(send)
            send("key", "Home", "key", "Return")
            self.vela.wait_for(lambda s: s["focusedLayer"] == "vela-task-view", what="renaming")
            send("sleep", "300", "key", "b", "sleep", "150")
            self.vela.command("workspace move 1 2")
            send("sleep", "300", "key", "Return")
            self.vela.wait_for(lambda _: self.vela.query("workspaces")["names"][2] == "b", what="name applied to B")
        data = self.vela.query("workspaces")
        self.assertEqual(data["ids"], [first, last, selected])
        self.assertEqual(data["names"][1], "Same")
        self.check_desktop()

    def test_window_menu_move_after_reorder(self):
        _, selected, _ = self.desktops()
        window = self.vela.open_window()
        with self.input_session() as send:
            send("key", "alt+space", "sleep", "500", "key", "End", "key", "Up", "key", "Up", "key", "Right")
            self.vela.wait_for(lambda s: self.mapped(s, "vela-context-menu"), what="the window menu")
            self.vela.command("workspace move 1 2")
            send("sleep", "300", "key", "Return")
            self.vela.wait_for(lambda s: s.window(window)["workspace"] != 0, what="window moved")
        data = self.vela.query("workspaces")
        self.assertEqual(data["ids"][data["windows"][window]], selected)
        self.check_desktop()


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
            file.write('#!/bin/sh\nprintf "%s" "$QSG_RHI_BACKEND/$QT_QUICK_BACKEND/'
                       f'${{QSG_NO_DEPTH_BUFFER-unset}}" > {self.marks}/backend\n'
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
        self.wait_for_text("backend", "opengl/software/unset", "the launched process kept its Qt settings")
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
    def test_task_view_completes_more_previews_than_readback_slots(self):
        # A burst of unbounded capture requests lost most of these frames.
        count = 12
        for n in range(count):
            self.vela.open_focused(320, 200, title=f"Preview {n}")
        self.vela.wait_for(lambda s: len(s.windows) == count, what="all preview clients")
        mark = len(self.vela.log_text())
        self.vela.input("key", "super+Tab")
        self.vela.wait_for(lambda s: self.mapped(s, "vela-task-view"), what="Task View")
        self.vela.wait_for(lambda _: sum(preview_counts(self.vela.log_text()[mark:])) >= count,
                           timeout=10, read_state=False, what="all thumbnail replies")
        self.assertEqual(preview_counts(self.vela.log_text()[mark:]), (count, 0))
        self.vela.input("key", "Escape")
        self.check_desktop()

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
        self.check_desktop()

    def test_panels_outlive_the_only_keyboard(self):
        """A panel stays open when the only keyboard is unplugged, and the
        first key of the next one reaches it."""
        self.vela.open_window()
        for shortcut, panel in (("super+Tab", "vela-task-view"), ("super+a", "vela-quick-settings")):
            with self.subTest(panel=panel):
                with self.vela.input_session() as send:
                    send("key", shortcut)
                    self.vela.wait_for(lambda s, panel=panel: self.mapped(s, panel), what=panel)
                    time.sleep(0.5 * TIME_SCALE) # opened, and with the keyboard
                time.sleep(0.5 * TIME_SCALE)
                self.assertTrue(self.mapped(self.vela.state(), panel), "closed with the keyboard")
                # Changing another seat capability must not revoke the
                # keyboard the panel keeps while no device is connected.
                self.vela.touch("add", "screen")
                self.vela.touch("screen", "remove")
                time.sleep(0.2 * TIME_SCALE)
                self.assertTrue(self.mapped(self.vela.state(), panel), "closed on touchscreen hotplug")
                self.vela.input("key", "Escape")
                self.vela.wait_for(lambda s, panel=panel: not self.mapped(s, panel), what=f"{panel} closed")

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

    def test_settings_glass_uses_its_own_toplevel(self):
        self.use_checkout_themes()
        with open(self.vela.config_path(), "w") as conf:
            conf.write("theme=window-glass\n")
        env = dict(self.vela.client_env, WAYLAND_DEBUG="client")
        env.pop("QT_WAYLAND_RECONNECT", None)
        path = os.path.join(self.vela.directory, "settings.log")
        with open(path, "w") as log:
            settings = subprocess.Popen([os.path.join(BUILD, "settings", "vela-settings")], env=env,
                                        stdout=subprocess.DEVNULL, stderr=log)
        self.vela.clients.append(settings)
        self.vela.wait_for(lambda s: any(w["app"] == "vela-settings" for w in s.windows), timeout=15,
                           what="Settings with Window Glass")
        with open(path) as log:
            trace = log.read()
        role = re.search(r'get_xdg_surface\(new id xdg_surface[@#]\d+, wl_surface([@#]\d+)\)', trace)
        self.assertIsNotNone(role)
        surface = re.escape(role[1])
        self.assertIn(".watch_toplevel(", trace)
        effect = re.search(r'get_background_effect\(new id ext_background_effect_surface_v1'
                           rf'([@#]\d+), wl_surface{surface}\)', trace)
        self.assertIsNotNone(effect)
        blur = re.search(rf'ext_background_effect_surface_v1{re.escape(effect[1])}\.set_blur_region\(wl_region', trace)
        attach = re.search(rf'wl_surface{surface}\.attach\(wl_buffer', trace)
        self.assertIsNotNone(blur)
        self.assertIsNotNone(attach)
        self.assertLess(blur.start(), attach.start())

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
        # Use the same keyboard for every press, as on the user's desktop.
        actions = []
        for _ in range(10):
            actions += ["key", "super", "sleep", "400", "key", "super", "sleep", "350"]
        self.vela.input(*actions)
        self.check_desktop()
        self.assertFalse(self.mapped(self.vela.state(), "vela-start-menu"))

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
        log = log[creation.end():]
        # Check the object lifetime too. libwayland may reuse numeric IDs.
        self.assertNotRegex(log, rf'wl_surface{surface}\.destroy\(\)')
        discovered = re.search(rf'vela_surface_watch_v1[@#]\d+\.surface\(wl_surface{surface}\)', log)
        self.assertIsNotNone(discovered)
        effects = list(re.finditer(r'get_background_effect\(new id ext_background_effect_surface_v1'
                                   rf'([@#]\d+), wl_surface{surface}\)', log))
        self.assertEqual(len(effects), 1)
        effect = rf'ext_background_effect_surface_v1{re.escape(effects[0][1])}'
        blur = re.search(rf'{effect}\.set_blur_region\(wl_region', log)
        self.assertIsNotNone(blur)
        self.assertRegex(log[blur.end():], rf'{effect}\.destroy\(\)')
        # A new role on every opening: configure and ACK precede its buffer.
        configure = re.search(rf'zwlr_layer_surface_v1{role}\.configure\(', log)
        ack = re.search(rf'zwlr_layer_surface_v1{role}\.ack_configure\(', log)
        attach = re.search(rf'wl_surface{surface}\.attach\(wl_buffer', log)
        self.assertIsNotNone(configure)
        self.assertIsNotNone(ack)
        self.assertIsNotNone(attach)
        self.assertLess(discovered.start(), configure.start())
        self.assertLess(blur.start(), attach.start())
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
        an animation (`normal`, 450 ms at 300%), menus and Task View vanish
        at once."""
        self.slow_animations()
        # Move off the desktop menu's first row before its hover opens
        # View. Escape in a submenu would close just that submenu.
        cases = (("the clipboard", lambda: self.vela.input("key", "super+v"), "vela-clipboard", True),
                 ("Properties", lambda: self.shell_command(f'properties {json.dumps([self.vela.directory])}'),
                  "vela-properties", True),
                 ("the desktop menu", lambda: self.vela.input("move", 900, 500, "sleep", 300, "click", "right",
                                                              "move", 700, 450),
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
                    self.assertGreater(took[name], 0.35, f"{name} vanished at once: {took}")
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
            # Keep one virtual keyboard for the opening shortcut and Escape.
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
        for namespace, key in (("vela-start-menu", "super"), ("vela-quick-settings", "super+a"),
                               ("vela-task-view", "super+Tab")):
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
                        self.assertRegex(log, rf'create_surface\(new id wl_surface{re.escape(surface)}\)')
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


class FakePower(RealShell):
    """The real shell with a system bus of its own, and fake_upower.py on it."""

    fake_arguments = ()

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
        script = os.path.join(os.path.dirname(os.path.abspath(__file__)), "fake_upower.py")
        self.fake = subprocess.Popen([sys.executable, script, address, *self.fake_arguments],
                                     stdout=subprocess.PIPE, start_new_session=True)
        self.addCleanup(self.fake.stdout.close)
        self.addCleanup(harness.stop_process_group, self.fake)
        self.assertEqual(self.fake.stdout.readline().strip(), b"ready")
        self.shell_env = {"DBUS_SYSTEM_BUS_ADDRESS": address}


class HostIsolationControl(FakePower):
    """The other side of HostIsolation.test_a_new_session_shows_no_notification,
    on any machine: given a system bus whose UPower has a mouse at 10%
    (fake_upower.py), the same shell does show a notification, so finding
    none in an isolated session means the host's bus didn't reach it."""

    def test_a_low_battery_on_the_system_bus_shows_a_notification(self):
        self.vela.wait_for(lambda s: self.mapped(s, "vela-notifications"), timeout=8,
                           what="the fake mouse's low battery notification")


class BatteryMenu(FakePower):
    """The battery on the taskbar is a button of its own, between the system
    icons and the clock: its menu picks the power mode (docs/taskbar.md §3)."""

    fake_arguments = ("laptop",)
    PANELS = ("vela-context-menu", "vela-quick-settings", "vela-notification-center")

    def opened(self):
        state = self.vela.state()
        return next((name for name in self.PANELS if self.mapped(state, name)), None)

    def test_a_click_picks_the_power_mode(self):
        output = self.vela.state()["outputs"][0]
        y = output["y"] + output["h"] - 24
        with self.vela.input_session() as send:
            seen, battery = [], None
            for x in range(output["x"] + output["w"] - 40, output["x"] + output["w"] - 280, -16):
                send("move", x, y, "click")
                try:
                    self.vela.wait_for(lambda _: self.opened(), timeout=1.5, what="a panel")
                except harness.TimeoutError:
                    continue # the gap beside the clock
                seen.append(self.opened())
                if seen[-1] == "vela-context-menu":
                    battery = x
                    break
                send("key", "Escape")
                self.vela.wait_for(lambda _: not self.opened(), what="the panel closed")
            self.assertIsNotNone(battery, f"no battery button: {seen}")
            self.assertNotIn("vela-quick-settings", seen, "the battery is right of the system icons")
            send("key", "e")
            self.assertEqual(self.fake.stdout.readline().strip(), b"profile power-saver")
            self.vela.wait_for(lambda _: not self.opened(), what="the menu closed")
            # The other click opens the same menu.
            send("click", "right")
            self.vela.wait_for(lambda _: self.opened() == "vela-context-menu", what="the menu from a right click")
            send("key", "p")
            self.assertEqual(self.fake.stdout.readline().strip(), b"profile performance")
        self.check_desktop()


class StartLetters(RealShell):
    """A letter of Start's All apps keeps only its apps (docs/start-menu.md
    §5.3), here from the keyboard's way: End then reaches the letter's last
    app, not the list's; the first Esc lets go and Start stays open, the
    next closes it."""

    shell_settings = "[start]\nletterFilter=keyboard, escape\n"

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
