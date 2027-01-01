# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Settings and Files on a live Wayland session."""

import os
from pathlib import Path
import re
import shutil
import signal
import subprocess
import tempfile
import time
import unittest

from harness import BUILD, TIME_SCALE, PrivateBus, Session, SurfaceChanges, tool
from test_decorations import resize_right
from test_session import child_compositor
from test_touch import TouchSession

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


@unittest.skipUnless(os.path.exists(SETTINGS) and os.path.exists(FILES), "Desktop apps not built")
class Vulkan(unittest.TestCase):
    def test_apps_use_vulkan_even_with_a_different_qt_default(self):
        with PrivateBus() as bus, Session(env={"DBUS_SESSION_BUS_ADDRESS": bus.address}) as vela:
            env = dict(vela.client_env, QT_QPA_PLATFORM="wayland", QT_FORCE_STDERR_LOGGING="1",
                       QSG_RHI_BACKEND="opengl", QT_QUICK_BACKEND="software", PIPEWIRE_REMOTE="vela-nonexistent")
            subprocess.run([tool("vela-rendering-probe"), "gpu"], env=env, check=True, timeout=10 * TIME_SCALE)
            for command in ([FILES, env["HOME"]], [SETTINGS, "--page", "personalization"]):
                with self.subTest(program=os.path.basename(command[0])):
                    path = vela.next_client_log()
                    vela.open_window(command=command, env=env, timeout=15)
                    with open(path, encoding="utf-8", errors="replace") as log:
                        self.assertIn(f"{os.path.basename(command[0])}: Qt Quick renders with Vulkan", log.read())


@unittest.skipUnless(os.path.exists(SETTINGS) and os.path.exists(FILES), "Desktop apps not built")
class DarkScreens(unittest.TestCase):
    """With every screen off no surface gets a frame callback. A FIFO present
    would wait for one, and the whole app with it (docs/development.md, "Debugging rendering")."""

    def test_files_keeps_working_while_the_screens_are_off(self):
        with PrivateBus() as bus, Session(env={"DBUS_SESSION_BUS_ADDRESS": bus.address}) as vela:
            directory = os.path.join(vela.directory, "Changing")
            os.makedirs(directory)
            env = dict(vela.client_env, QT_QPA_PLATFORM="wayland")
            window = vela.open_window(command=[FILES, directory], env=env, timeout=15)
            client = vela.clients[-1]
            vela.wait_still(window)
            vela.command(f"window {window} maximize")
            vela.wait_still(window)
            vela.command("test-power off")
            # The listing changes and asks for frames nobody will show.
            for i in range(20):
                with open(os.path.join(directory, f"{i}.txt"), "w", encoding="utf-8"):
                    pass
                time.sleep(0.05)
            vela.command(f"window {window} close")
            self.assertEqual(client.wait(timeout=5 * TIME_SCALE), 0)


@unittest.skipUnless(os.path.exists(SETTINGS) and os.path.exists(FILES), "Desktop apps not built")
class Recovery(unittest.TestCase):
    def exercise(self, command, count=1, unplug=False, maximize=False, dialog=False, client_mode=None):
        with PrivateBus() as bus, Session(size="1920x1080@120", supervise=True,
                                         env={"DBUS_SESSION_BUS_ADDRESS": bus.address}) as vela:
            env = dict(vela.client_env, QT_QPA_PLATFORM="wayland", QT_WAYLAND_RECONNECT="1",
                       WAYLAND_DEBUG="client", QT_FORCE_STDERR_LOGGING="1",
                       QT_LOGGING_RULES="qt.rhi.general=true", PIPEWIRE_REMOTE="vela-nonexistent")
            if dialog:
                # The in-process Qt Quick fallback owns a second Vulkan window.
                env["QT_NO_XDG_DESKTOP_PORTAL"] = "1"
            path = vela.next_client_log()
            if command[0] == FILES:
                directory = os.path.join(vela.directory, "Before the restart")
                os.makedirs(directory)
                command = [FILES, directory]
            first = vela.open_window(command=command, env=env, timeout=15)
            client = vela.clients[-1]

            def trace():
                with open(path, encoding="utf-8", errors="replace") as log:
                    return log.read()

            def mapped(state):
                self.assertIsNone(client.poll(), trace()[-1800:])
                return len(state.windows) == count and state["focused"]

            def client_requests(window, entering, normal):
                # Resizing and toggling share one device. Removing a virtual
                # keyboard between them can deactivate the shortcut's window.
                mark = len(trace())
                with vela.input_session() as send:
                    vela.wait_for(lambda _: re.search(r"wl_keyboard[#@]\d+\.enter\(", trace()[mark:]),
                                  read_state=False, what="a keyboard for the window shortcut")
                    if entering:
                        resize_right(vela, window, 80, send=send)
                        normal = vela.wait_still(window)
                    for enabled in ((True, False, True) if entering else (False,)):
                        send("key", "F11" if client_mode == "fullscreen" else "F10")
                        vela.wait_for(lambda s: s.window(window)[client_mode] == enabled,
                                      what=f"{client_mode} changed by the client")
                        size = vela.wait_still(window)[2:]
                        if not enabled:
                            self.assertEqual(size, normal[2:])
                    if not entering:
                        resize_right(vela, window, 40, send=send)
                        self.assertEqual(vela.wait_still(window)[2:], (normal[2] + 40, normal[3]))
                    return normal

            vela.wait_for(mapped, what="all initial windows")
            normal = vela.wait_still(first)
            if count > 1:
                # Mark the active journal with a distinct window state.
                vela.command(f"window {first} activate")
                vela.wait_for(lambda s: s["focused"] == first, what="the original journal active")
            if client_mode:
                # The ordinary client-driven round trip keeps the user's
                # size too. The compositor still has its saved frame here.
                normal = client_requests(first, True, normal)
            if maximize or count > 1:
                vela.command(f"window {first} maximize")
                vela.wait_for(lambda s: s.window(first)["maximized"], what="the maximized app")
                vela.wait_still(first)
            if command[0] == FILES:
                with vela.input_session() as send:
                    vela.wait_for(lambda _: re.search(r"wl_keyboard[#@]\d+\.enter\(", trace()), read_state=False,
                                  what="the keyboard in Files")
                    send("key", "ctrl+t")
                    vela.wait_for(lambda s: "Before the restart" not in s.window(first)["title"],
                                  what="the second tab")
            # Losing an output on a healthy display must not replace the
            # window. Reconnect with either two real Qt screens or just
            # QtWayland's placeholder screen (no wl_output).
            vela.command("test-output add 1920x1080")
            vela.wait_for(lambda s: len(s["outputs"]) == 2, what="a second output")
            vela.command("test-output remove HEADLESS-2")
            vela.wait_for(lambda s: len(s["outputs"]) == 1, what="the extra output gone")
            self.assertTrue(vela.state().has(first))
            if unplug:
                mark = len(trace())
                vela.command("test-output remove HEADLESS-1")
                vela.wait_for(lambda s: not s["outputs"], what="no remaining outputs")
                vela.wait_for(lambda _: ".global_remove(" in trace()[mark:], read_state=False,
                              what="the last output removed in the app")
            else:
                vela.command("test-output add 1920x1080")
                vela.wait_for(lambda s: len(s["outputs"]) == 2, what="two outputs again")

            def browse(send, geometry):
                # Background > Choose a photo > Browse photos in a fresh profile.
                x, y, width, _ = geometry
                send("move", x + width - 104, y + 548, "sleep", 80, "click", "left")
                current = vela.wait_for(lambda s: len(s.windows) == 2 and s["focused"],
                                        what="the Qt file dialog")
                vela.wait_still(current["focused"])

            if dialog:
                with vela.input_session() as send:
                    browse(send, normal)
                self.assertIn(".set_parent(xdg_toplevel", trace())

            before = len(trace())
            child = child_compositor(vela.process.pid)
            self.assertIsNotNone(child)
            self.assertGreater(child, 1)
            os.kill(child, signal.SIGKILL)  # only this disposable supervisor's child
            vela.wait_for_log("vela-supervise: restarting it")
            state = vela.wait_for(mapped, timeout=15, reconnect=True, what="the same app after recovery")
            self.assertNotIn(child_compositor(vela.process.pid), (None, child))
            for window in state.windows:
                vela.wait_still(window["id"])

            # Count only the new toplevels. Cursor and popup buffers also
            # produce attach requests, even if a window has stopped drawing.
            def after_restart():
                return trace()[before:].rsplit("Attempting wayland reconnect", 1)[-1]

            def window_buffers():
                events = after_restart()
                surfaces = dict(re.findall(
                    r"\.get_xdg_surface\(new id (xdg_surface[#@]\d+), (wl_surface[#@]\d+)\)", events))
                roles = re.findall(r"(xdg_surface[#@]\d+)\.get_toplevel\(", events)
                return {surfaces[role]: events.count(surfaces[role] + ".attach(wl_buffer")
                        for role in roles if role in surfaces}

            def fresh_buffers(_):
                return sum(n > 0 for n in window_buffers().values()) >= count

            vela.wait_for(fresh_buffers, read_state=False, what="new window buffers after reconnect")
            swaps = re.findall(r"Creating (\w+) swapchain of", after_restart())
            if swaps:
                self.assertEqual(swaps[0], "new")
                self.assertGreaterEqual(swaps.count("new"), count, swaps)
            if count > 1:
                self.assertEqual(sum(w["maximized"] for w in state.windows), 1)
                current = vela.state()
                self.assertTrue(current.window(current["focused"])["maximized"])
            else:
                self.assertEqual(state.windows[0]["maximized"], maximize or client_mode == "maximized")
            if client_mode:
                recovered = state.windows[0]["id"]
                self.assertTrue(state.window(recovered)[client_mode])
                client_requests(recovered, False, normal)
            elif maximize:
                recovered = state.windows[0]["id"]
                vela.command(f"window {recovered} restore")
                vela.wait_for(lambda s: not s.window(recovered)["maximized"], what="restored")
                self.assertEqual(vela.wait_still(recovered)[2:], normal[2:])
            if count == 1:
                vela.wait_for(lambda _: ".get_background_effect(" in trace()[before:], read_state=False,
                              what="a fresh effect on the new display")
            if count == 1 and not client_mode:
                # Files has Home selected in its second tab. Hover the next
                # two rows, which also cover distinct entries in Settings.
                x, y, _, _ = vela.wait_still(state.windows[0]["id"])
                [(surface, drawn)] = window_buffers().items()
                # The seat keeps keyboard focus across device changes. Use
                # one device for hover and Ctrl+W. A second device need not
                # cause another enter on the already focused surface.
                with vela.input_session() as send:
                    if command[0] == FILES:
                        vela.wait_for(lambda _: re.search(r"wl_keyboard[#@]\d+\.enter\(", after_restart()),
                                      read_state=False, what="keyboard focus in the restored Files window")
                    send("move", x + 85, y + 238, "sleep", 200, "move", x + 85, y + 270, "sleep", 200)
                    vela.wait_for(lambda _: window_buffers().get(surface, 0) > drawn, read_state=False,
                                  what="a new frame on the restored window after input")
                    if command[0] == FILES:
                        send("key", "ctrl+w")
                        vela.wait_for(lambda s: len(s.windows) == 1 and "Before the restart" in s.windows[0]["title"],
                                      what="the original tab retained across recovery")
            if command[0] == SETTINGS:
                vela.wait_for(lambda _: re.search(r'\.bind\(\d+, "zwlr_output_manager_v1"', trace()[before:]),
                              read_state=False, what="output management on the new display")
                if dialog:
                    with vela.input_session() as send:
                        geometry = vela.wait_still(state.windows[0]["id"])
                        browse(send, geometry)
                        send("key", "Escape")
                        vela.wait_for(lambda s: len(s.windows) == 1, what="reopened dialog dismissed")
            elif command[0] == JOURNAL:
                with vela.input_session() as send:
                    vela.wait_for(lambda _: re.search(r"wl_keyboard[#@]\d+\.enter\(", after_restart()),
                                  read_state=False, what="the journal keyboard")
                    send("key", "ctrl+n")
                    vela.wait_for(lambda s: len(s.windows) == count + 1, what="another working journal window")
            for window in vela.state().windows:
                vela.close_window(window["id"])
            self.assertEqual(client.wait(timeout=10 * TIME_SCALE), 0)
            self.assertIn("Qt Quick renders with Vulkan", trace())
            self.assertNotRegex(trace(), r"queue .* destroyed while proxies still attached|TypeError|ReferenceError")

    def test_files_tabs(self):
        self.exercise([FILES])

    @unittest.skipUnless(os.path.exists(WINDOWS), "Toolkit window tests not built")
    def test_client_restore(self):
        for mode in ("fullscreen", "maximized"):
            with self.subTest(mode=mode):
                self.exercise([WINDOWS, "clientRestore"], client_mode=mode)

    def test_settings_displays(self):
        self.exercise([SETTINGS, "--page", "display"], maximize=True)

    def test_settings_file_dialog(self):
        self.exercise([SETTINGS, "--page", "background"], dialog=True)

    def test_without_screens(self):
        self.exercise([FILES], unplug=True)

    @unittest.skipUnless(os.path.exists(JOURNAL), "Reference app not built")
    def test_two_windows(self):
        self.exercise([JOURNAL, "--two"], 2)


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
                file.write("language=en\n")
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
                        self.assertEqual(file.read(), "language=en\n")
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
    def test_late_discovery_and_changing_blur_capability(self):
        changes = SurfaceChanges(self)
        with PrivateBus() as bus, changes.session(env={"DBUS_SESSION_BUS_ADDRESS": bus.address}) as vela:
            env = dict(vela.client_env, QT_QPA_PLATFORM="wayland", WAYLAND_DEBUG="client",
                       VELA_TEST_SURFACE_COMMANDS=str(changes.writer))
            result = subprocess.run([WINDOWS, "capabilities"], env=env, timeout=45 * TIME_SCALE,
                                    pass_fds=(changes.writer,), capture_output=True, encoding="utf-8", errors="replace")
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr[-3500:])
            self.assertIn(".capabilities(0)", result.stderr)
            self.assertEqual(result.stderr.count(".watch_toplevel("), 2)
            self.assertEqual(result.stderr.count(".get_background_effect("), 4)

    def test_transient_window_reopens_with_vulkan(self):
        with PrivateBus() as bus, Session(env={"DBUS_SESSION_BUS_ADDRESS": bus.address}) as vela:
            env = dict(vela.client_env, QT_QPA_PLATFORM="wayland")
            result = subprocess.run([WINDOWS, "transientSurface"], env=env, timeout=40 * TIME_SCALE,
                                    capture_output=True, encoding="utf-8", errors="replace")
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr[-3500:])
            self.assertNotRegex(result.stderr, r"queue .* destroyed while proxies still attached")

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
    def test_preferences_load_with_live_qml_bindings(self):
        with PrivateBus() as bus, Session(env={"DBUS_SESSION_BUS_ADDRESS": bus.address}) as vela:
            env = dict(vela.client_env, QT_QPA_PLATFORM="wayland", QT_FORCE_STDERR_LOGGING="1",
                       PIPEWIRE_REMOTE="vela-nonexistent")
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
