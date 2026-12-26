# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Settings and Files on a live Wayland session."""

import os
import re
import subprocess
import tempfile
import unittest

from harness import BUILD, TIME_SCALE, PrivateBus, Session

FILES = os.path.join(BUILD, "explorer", "vela-files")
SETTINGS = os.path.join(BUILD, "settings", "vela-settings")
RECORDER = os.path.join(BUILD, "settings", "vela-customshortcuts-test")
GALLERY = os.path.join(BUILD, "toolkit", "gallery", "vela-gallery")
JOURNAL = os.path.join(BUILD, "toolkit", "example", "vela-notebook")
WINDOWS = os.path.join(BUILD, "common", "vela-windows-test")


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


@unittest.skipUnless(os.path.exists(GALLERY), "Gallery not built")
class Gallery(unittest.TestCase):
    def test_isolated_cases(self):
        cases = ("text", "controls", "navigation", "sheets", "menus", "dialog", "service", "feedback")
        with PrivateBus() as bus, Session(scale=1.25, env={"DBUS_SESSION_BUS_ADDRESS": bus.address}) as vela, \
                vela.input_session() as send:
            env = dict(vela.client_env, QT_QPA_PLATFORM="wayland", QT_FORCE_STDERR_LOGGING="1", VELA_TEST_LANGUAGE="en")
            config = os.path.join(env["XDG_CONFIG_HOME"], "vela")
            os.makedirs(config, exist_ok=True)
            sentinel = os.path.join(config, "vela.conf")
            with open(sentinel, "w", encoding="utf-8") as file:
                file.write("language=en\\n")
            for number, name in enumerate(cases):
                with self.subTest(case=name):
                    path = vela.next_client_log()
                    options = ["--shell", "--compact"] if number % 2 else []
                    window = vela.open_window(command=[GALLERY, "--case", name] + options, env=env, timeout=15)
                    self.assertEqual(vela.state().window(window)["title"], "Vela control gallery")
                    send("key", "F7", "key", "F8")
                    vela.wait_for(lambda s: s.window(window)["title"] == "Galleria dei controlli di Vela",
                                  what="the gallery's private Italian catalog")
                    vela.close_window(window)
                    self.assertEqual(vela.clients[-1].wait(timeout=10 * TIME_SCALE), 0)
                    with open(path, encoding="utf-8", errors="replace") as log:
                        output = log.read()
                    self.assertIn("vela-gallery: Qt Quick renders with Vulkan", output)
                    self.assertNotRegex(output, r"TypeError|ReferenceError|Binding loop|Required property|is not a type")
                    with open(sentinel, encoding="utf-8") as file:
                        self.assertEqual(file.read(), "language=en\\n")
                    self.assertFalse(os.path.exists(os.path.join(config, "themes", "gallery.conf")))


@unittest.skipUnless(os.path.exists(JOURNAL), "Reference app not built")
class Journal(unittest.TestCase):
    def test_independent_windows_and_translated_title(self):
        for scale, code, title in ((1.0, "en", "Travel journal"), (1.25, "it", "Diario di viaggio"),
                                   (1.5, "en", "Travel journal")):
            with self.subTest(scale=scale), PrivateBus() as bus, Session(
                scale=scale, env={"DBUS_SESSION_BUS_ADDRESS": bus.address}
            ) as vela, vela.input_session() as send:
                env = dict(vela.client_env, QT_QPA_PLATFORM="wayland", QT_FORCE_STDERR_LOGGING="1")
                config = os.path.join(env["XDG_CONFIG_HOME"], "vela")
                os.makedirs(config, exist_ok=True)
                with open(os.path.join(config, "vela.conf"), "w", encoding="utf-8") as file:
                    file.write(f"language={code}\n")
                path = vela.next_client_log()
                first = vela.open_window(command=[JOURNAL, "--two"], env=env, timeout=15)
                vela.wait_for(lambda s: len(s.windows) == 2, what="both journal windows")
                vela.close_window(first)
                vela.wait_for(lambda s: s["focused"] == s.windows[0]["id"], what="the surviving journal")
                send("key", "ctrl+n")
                state = vela.wait_for(lambda s: len(s.windows) == 2, what="a fresh journal window")
                for window in state.windows:
                    self.assertEqual(window["title"], title)
                    vela.close_window(window["id"])
                self.assertEqual(vela.clients[-1].wait(timeout=10 * TIME_SCALE), 0)
                with open(path, encoding="utf-8", errors="replace") as log:
                    output = log.read()
                self.assertIn("vela-notebook: Qt Quick renders with Vulkan", output)
                self.assertNotRegex(output, r"TypeError|ReferenceError|Binding loop|Required property|is not a type")


@unittest.skipUnless(os.path.exists(WINDOWS), "Toolkit window tests not built")
class WindowEffects(unittest.TestCase):
    def test_multiple_toplevels_revoke_and_restore_blur(self):
        with PrivateBus() as bus, Session(env={"DBUS_SESSION_BUS_ADDRESS": bus.address}) as vela:
            env = dict(vela.client_env, QT_QPA_PLATFORM="wayland", WAYLAND_DEBUG="client")
            result = subprocess.run([WINDOWS, "discovery"], env=env, timeout=40 * TIME_SCALE,
                                    capture_output=True, encoding="utf-8", errors="replace")
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr[-3500:])
            # Each association belongs to the same native role until
            # destroyed. Numeric proxy IDs can be reused after deletion.
            active = {}
            bound = 0
            cleared = False
            for line in result.stderr.splitlines():
                create = re.search(r'get_background_effect\(new id ext_background_effect_surface_v1'
                                   r'([@#]\d+), wl_surface([@#]\d+)\)', line)
                if create:
                    self.assertNotIn(create[2], active.values(), line)
                    active[create[1]] = create[2]
                    bound += 1
                request = re.search(r'ext_background_effect_surface_v1([@#]\d+)\.(\w+)\((.*)\)', line)
                if request:
                    self.assertIn(request[1], active, line)
                    if request[2] == "destroy":
                        del active[request[1]]
                    if request[2] == "set_blur_region" and "nil" in request[3]:
                        cleared = True
            self.assertGreaterEqual(bound, 4)
            self.assertTrue(cleared)
            self.assertFalse(active)


@unittest.skipUnless(os.path.exists(RECORDER), "Settings tests not built (VELA_BUILD_SHELL=OFF)")
class ShortcutRecording(unittest.TestCase):
    def test_inhibition_ends_on_keyboard_leave(self):
        with PrivateBus() as bus, Session(env={"DBUS_SESSION_BUS_ADDRESS": bus.address}) as vela, vela.input_session():
            env = dict(vela.client_env, QT_QPA_PLATFORM="wayland")
            subprocess.run([RECORDER, "--wayland"], env=env, check=True, timeout=30 * TIME_SCALE)


@unittest.skipUnless(os.path.exists(FILES) and os.path.exists(SETTINGS), "Desktop apps not built")
class DesktopStyle(unittest.TestCase):
    def test_apps_use_vulkan_even_with_a_different_qt_default(self):
        with PrivateBus() as bus, Session(env={"DBUS_SESSION_BUS_ADDRESS": bus.address}) as vela:
            env = dict(vela.client_env, QT_QPA_PLATFORM="wayland", QT_FORCE_STDERR_LOGGING="1",
                       QSG_RHI_BACKEND="opengl", QT_QUICK_BACKEND="software")
            for command in ([FILES, env["HOME"]], [SETTINGS, "--page", "personalization"]):
                with self.subTest(program=command[0]):
                    log_path = vela.next_client_log()
                    vela.open_window(command=command, env=env, timeout=15)
                    with open(log_path, encoding="utf-8", errors="replace") as log:
                        self.assertIn(f"{os.path.basename(command[0])}: Qt Quick renders with Vulkan", log.read())

    def test_preferences_load_with_live_qml_bindings(self):
        with PrivateBus() as bus, Session(env={"DBUS_SESSION_BUS_ADDRESS": bus.address}) as vela:
            env = dict(vela.client_env, QT_QPA_PLATFORM="wayland", QT_FORCE_STDERR_LOGGING="1")
            for page in ("accessibility", "bluetooth", "network", "taskbar", "mouse", "touchpad", "power"):
                with self.subTest(page=page):
                    path = vela.next_client_log()
                    window = vela.open_window(command=[SETTINGS, "--page", page], env=env, timeout=15)
                    vela.close_window(window)
                    self.assertEqual(vela.clients[-1].wait(timeout=10 * TIME_SCALE), 0)
                    with open(path, encoding="utf-8", errors="replace") as log:
                        output = log.read()
                    self.assertIn("Qt Quick renders with Vulkan", output)
                    self.assertNotRegex(output, r"(?:TypeError|ReferenceError|Binding loop|Required property|is not a type)")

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
