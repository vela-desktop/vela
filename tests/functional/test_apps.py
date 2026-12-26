# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Settings and Files on a live Wayland session."""

import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from harness import BUILD, TIME_SCALE, PrivateBus, Session
from test_touch import TouchSession

FILES = os.path.join(BUILD, "explorer", "vela-files")
SETTINGS = os.path.join(BUILD, "settings", "vela-settings")
RECORDER = os.path.join(BUILD, "settings", "vela-customshortcuts-test")


@unittest.skipUnless(os.path.exists(SETTINGS) and os.path.exists(FILES), "Desktop apps not built")
class Logout(unittest.TestCase):
    def test_reconnecting_clients_exit_without_a_signal(self):
        # Like the session hook in #397. Start outside the supervisor's
        # process tree so its SIGTERM cannot mask a crash in QtWayland.
        with PrivateBus() as bus, Session(supervise=True, env={"DBUS_SESSION_BUS_ADDRESS": bus.address}) as vela:
            env = dict(vela.client_env, QT_QPA_PLATFORM="wayland", QT_WAYLAND_RECONNECT="1",
                       PIPEWIRE_REMOTE="vela-nonexistent")
            for command in ([SETTINGS, "--page", "credential-setup"], [FILES, env["HOME"]]):
                vela.open_window(command=command, env=env, timeout=15)
            for client in vela.clients:
                self.assertIsNone(client.poll(), f"{client.args} exited before logout")
            vela.command("logout")
            for client in vela.clients:
                # Qt may report a failed connection with a nonzero exit code.
                self.assertGreaterEqual(client.wait(timeout=10 * TIME_SCALE), 0, client.args)
            self.assertEqual(vela.process.wait(timeout=15 * TIME_SCALE), 0)


@unittest.skipUnless(os.path.exists(RECORDER), "Settings tests not built (VELA_BUILD_SHELL=OFF)")
class ShortcutRecording(unittest.TestCase):
    def test_inhibition_ends_on_keyboard_leave(self):
        with PrivateBus() as bus, Session(env={"DBUS_SESSION_BUS_ADDRESS": bus.address}) as vela, vela.input_session():
            env = dict(vela.client_env, QT_QPA_PLATFORM="wayland")
            subprocess.run([RECORDER, "--wayland"], env=env, check=True, timeout=30 * TIME_SCALE)


@unittest.skipUnless(os.path.exists(FILES), "vela-files not built (VELA_BUILD_SHELL=OFF)")
class DesktopStyle(unittest.TestCase):
    def test_files_never_loads_the_desktops_controls_style(self):
        # KDE's platform theme selects its own Qt Quick Controls style, and
        # that style's Kirigami plugin switches the whole process to native
        # text (docs/renderer.md, 3.7). A stand-in style, which says when one
        # of its controls is created, shows the same path without KDE.
        with tempfile.TemporaryDirectory(prefix="vela-style-") as root:
            style = os.path.join(root, "VelaProbeStyle")
            os.mkdir(style)
            with open(os.path.join(style, "qmldir"), "w", encoding="utf-8") as qmldir:
                qmldir.write("module VelaProbeStyle\nScrollBar 1.0 ScrollBar.qml\n")
            with open(os.path.join(style, "ScrollBar.qml"), "w", encoding="utf-8") as control:
                control.write("import QtQuick\nimport QtQuick.Templates as T\n"
                              "T.ScrollBar { Component.onCompleted: console.warn(\"desktop style loaded\") }\n")
            with PrivateBus() as bus, Session(env={"DBUS_SESSION_BUS_ADDRESS": bus.address}) as vela:
                env = dict(vela.client_env, QT_QPA_PLATFORM="wayland", QT_FORCE_STDERR_LOGGING="1",
                           QT_QUICK_CONTROLS_STYLE="VelaProbeStyle", QML_IMPORT_PATH=root)
                log_path = vela.next_client_log()
                # The main window holds its dialogs from the start.
                vela.open_window(command=[FILES, root], env=env, timeout=15)
                with open(log_path, encoding="utf-8", errors="replace") as log:
                    self.assertNotIn("desktop style loaded", log.read())


@unittest.skipUnless(os.path.exists(FILES), "vela-files not built (VELA_BUILD_SHELL=OFF)")
@unittest.skipUnless(shutil.which("wl-paste"), "wl-paste needed to read the selected files")
class TouchSelection(TouchSession):
    def setUp(self):
        bus = self.enterContext(PrivateBus())
        self.vela = Session(size="1920x1080@120", env={"DBUS_SESSION_BUS_ADDRESS": bus.address})
        self.vela.start()

    def check_selection(self, points, *, icons=False):
        self.vela.touch("add", "screen")
        folder = Path(self.vela.client_env["HOME"]) / "TestFiles"
        folder.mkdir()
        for i in range(5):
            (folder / f"item-{i}.txt").touch()
        log_path = self.vela.next_client_log()
        env = dict(self.vela.client_env, QT_QPA_PLATFORM="wayland", WAYLAND_DEBUG="client", LC_ALL="C.UTF-8")
        window = self.vela.open_focused(command=[FILES, str(folder)], env=env, timeout=15)
        left, top, _, _ = self.frame(window)
        self.wait_log(log_path, lambda text: ".get_touch(" in text, "Qt's touch device")
        self.vela.wait_still(window)

        # A real keyboard stays connected to Files between taps. Copy the
        # selection on the private display to check exactly which rows won.
        with self.vela.input_session() as send:
            send("move", 20, 20, "sleep", 300)
            if icons:
                send("key", "ctrl+shift+3", "sleep", 350)
            for (x, y), key, expected in zip(points, ("", "ctrl", "shift"), ([0], [0, 1], [1, 2, 3])):
                if key:
                    send("keydown", key)
                self.tap("screen", left + x, top + y)
                if key:
                    send("keyup", key)
                before = self.log(log_path).count(".set_selection(")
                send("key", "ctrl+c")
                self.wait_log(log_path, lambda text: text.count(".set_selection(") > before, "the copied files")
                result = subprocess.run(["wl-paste", "--type", "text/uri-list"], check=True, env=self.vela.client_env,
                                        capture_output=True, text=True, timeout=5 * TIME_SCALE)
                self.assertEqual(sorted(Path(line).name for line in result.stdout.splitlines() if line),
                                 [f"item-{i}.txt" for i in expected], key)

    def test_details(self):
        self.check_selection([(295, 216), (295, 248), (295, 312)])

    def test_icons(self):
        self.check_selection([(300, 212), (400, 212), (600, 212)], icons=True)


@unittest.skipUnless(os.path.exists(FILES), "vela-files not built (VELA_BUILD_SHELL=OFF)")
class SideButtons(unittest.TestCase):
    def setUp(self):
        self.folders = tempfile.TemporaryDirectory(prefix="vela-sidebuttons-")
        self.first = os.path.join(self.folders.name, "first")
        self.second = os.path.join(self.first, "second")
        os.makedirs(self.second)
        # English titles whatever the system language.
        self.vela = Session(env={"LANGUAGE": "en", "LANG": "C.UTF-8", "LC_ALL": "C.UTF-8"})
        self.vela.start()

    def tearDown(self):
        self.vela.stop()
        self.folders.cleanup()

    def title_starts(self, window, name):
        self.vela.wait_for(lambda s: s.window(window)["title"].startswith(name), timeout=5,
                           what=f"the title starts with {name}")

    def open_files(self):
        window = self.vela.open_window(command=[FILES, self.second], timeout=15)
        self.title_starts(window, "second")
        state = self.vela.state().window(window)
        return window, state["x"] + 60, state["y"] + state["h"] // 2

    # Each vela-input run is a new virtual keyboard, and its arrival takes
    # the keyboard away from the window for a moment: every test's input goes
    # in one run, like a real keyboard and mouse.

    def test_back_and_forward_whatever_has_the_focus(self):
        window, x, y = self.open_files()
        # Up to "first" (Alt+Up), back to "second" with the side button, then
        # forward again with the focus in the address bar (Ctrl+L).
        self.vela.input("move", x, y, "sleep", "300", "key", "alt+Up", "sleep", "800", "click", "back",
                        "sleep", "800", "key", "ctrl+l", "sleep", "300", "click", "forward")
        self.title_starts(window, "first")
        self.assertEqual(self.vela.state()["focused"], window)

    def test_side_button_on_a_window_without_focus(self):
        window, x, y = self.open_files()
        self.vela.input("move", x, y, "sleep", "300", "key", "alt+Up")
        self.title_starts(window, "first")
        # Another window takes the focus; the side button on File Explorer
        # activates it and goes back, like on Windows.
        other = self.vela.open_window(200, 150)
        self.vela.wait_for(lambda s: s["focused"] == other, what="the other window focused")
        self.vela.input("move", x, y, "sleep", "300", "click", "back")
        self.title_starts(window, "second")
        self.assertEqual(self.vela.state()["focused"], window)


if __name__ == "__main__":
    unittest.main()
