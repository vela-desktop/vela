# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""The system portal frontend, a private Vela backend and real Files windows."""

import contextlib
import os
from pathlib import Path
import re
import shlex
import shutil
import signal
import subprocess
import tempfile
import time
import unittest
from urllib.parse import unquote_to_bytes, urlsplit

from harness import BUILD, ROOT, TIME_SCALE, PrivateBus, Session, stop_process_group
from test_foreign import Window, drag, has_parent

try:
    from gi.repository import Gio, GLib
except ImportError:
    Gio = None

FRONT = "org.freedesktop.portal.Desktop"
BACK = "org.freedesktop.impl.portal.desktop.vela.apps"
POWER = "org.freedesktop.impl.portal.desktop.vela"
INHIBIT = "org.freedesktop.portal.Inhibit"
DESKTOP = "/org/freedesktop/portal/desktop"
SETTINGS = "org.freedesktop.portal.Settings"
CHOOSER = "org.freedesktop.portal.FileChooser"
REQUEST = "org.freedesktop.portal.Request"
APPEARANCE = "org.freedesktop.appearance"
FILES = Path(BUILD, "explorer", "vela-files")
SERVICE = Path(BUILD, "portals", "vela-portal-test")
POWER_SERVICE = Path(BUILD, "shell", "portal", "xdg-desktop-portal-vela")


def system_program(name):
    for directory in ("/usr/libexec", "/usr/lib", "/usr/lib/xdg-desktop-portal"):
        path = Path(directory, name)
        if path.is_file() and os.access(path, os.X_OK):
            return path
    return None


XDP = system_program("xdg-desktop-portal")
STORE = system_program("xdg-permission-store")


def call(bus, name, path, interface, method, signature, *args):
    return bus.call_sync(name, path, interface, method, GLib.Variant(signature, args), None,
                         Gio.DBusCallFlags.NO_AUTO_START, int(5000 * TIME_SCALE), None).unpack()


def spin(until, what, seconds=6):
    loop = GLib.MainContext.default()
    end = time.monotonic() + seconds * TIME_SCALE
    while time.monotonic() < end:
        while loop.pending():
            loop.iteration(False)
        if until():
            return
        time.sleep(0.01)
    raise AssertionError(f"Timed out waiting for {what}")


class Desktop:
    """All processes, including the host distribution's frontend, use the test bus."""

    def __init__(self, stack, scale="1", activate=False):
        self.stack = stack
        self.root = Path(stack.enter_context(tempfile.TemporaryDirectory(prefix="vela-portals-")))
        self.log = self.root / "services.log"
        self.output = stack.enter_context(self.log.open("wb"))
        services = self.root / "services"
        services.mkdir()
        if activate:
            # Exercise the installed service template but launch the build
            # tree's Files, even if a different Vela is installed.
            service = Path(BUILD, "portals", BACK + ".service")
            exec_line = "Exec=" + shlex.join([str(SERVICE), "--serve", str(FILES)])
            lines = [exec_line if line.startswith("Exec=") else line
                     for line in service.read_text().splitlines()]
            (services / service.name).write_text("\n".join(lines) + "\n")
        self.address = stack.enter_context(PrivateBus(str(services))).address
        self.bus = self.connection()
        self.vela = stack.enter_context(Session(size="1920x1080@60", scale=scale,
                                               env={"DBUS_SESSION_BUS_ADDRESS": self.address}))
        self.env = self.vela.client_env.copy()
        assert self.env["WAYLAND_DISPLAY"] == self.vela.display
        assert self.env["WAYLAND_DISPLAY"] != os.environ.get("WAYLAND_DISPLAY")
        assert self.env["DBUS_SESSION_BUS_ADDRESS"] == self.address
        # XDG_DESKTOP_PORTAL_DIR overrides both the descriptors and the
        # search path for portals.conf. Expose both Vela backends together.
        portals = self.root / "portals"
        portals.mkdir()
        shutil.copy(Path(ROOT, "portals/data/vela-apps.portal"), portals)
        shutil.copy(Path(ROOT, "shell/portal/vela.portal"), portals)
        shutil.copy(Path(ROOT, "session/vela-portals.conf"), portals)
        self.env.update(XDG_DESKTOP_PORTAL_DIR=str(portals), XDG_CURRENT_DESKTOP="Vela:KDE",
                        QT_FORCE_STDERR_LOGGING="1", GSETTINGS_BACKEND="memory", PIPEWIRE_REMOTE="vela-nonexistent")
        self.env.pop("QT_NO_XDG_DESKTOP_PORTAL", None)
        self.config = Path(self.env["XDG_CONFIG_HOME"])
        self.folder = self.root / "Documents"
        self.folder.mkdir()
        (self.folder / "Projects").mkdir()
        for filename in ("A #ü.txt", "Zeta.txt", "Image.jpg"):
            (self.folder / filename).write_text("original")
        self.start("org.freedesktop.impl.portal.PermissionStore", [STORE])
        # Only the absolute path to the build-tree Files differs from the
        # installed service. The test binary uses the production event loop.
        self.backend = None
        if activate:
            names = ("XDG_", "DBUS_SYSTEM_BUS_", "WAYLAND_DISPLAY", "VK_", "HOME", "PATH",
                     "QT_", "LANG", "LC_", "GSETTINGS_", "PIPEWIRE_")
            activation = {key: value for key, value in self.env.items() if key.startswith(names)}
            call(self.bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
                 "UpdateActivationEnvironment", "(a{ss})", activation)
        else:
            self.backend = self.start(BACK, [SERVICE, "--serve", FILES], WAYLAND_DEBUG="client")
        # The compositor checks the identity of this executable.
        self.power = self.start(POWER, [POWER_SERVICE])
        self.front = self.start(FRONT, [XDP, "-v"])
        # Bring the seat up once, before the chooser gets focus. Replacing
        # its keyboard on each key sequence can deliver a leave first.
        self.send = self.stack.enter_context(self.vela.input_session())
        self.send("move", 120, 80)
        self.responses = {}
        self.serial = 0
        self.subscribe(REQUEST, "Response", None,
                       lambda *args: self.responses.setdefault(args[2], []).append(args[5].unpack()))

    def trace(self):
        return self.log.read_text(errors="replace")

    def connection(self):
        flags = Gio.DBusConnectionFlags.AUTHENTICATION_CLIENT | Gio.DBusConnectionFlags.MESSAGE_BUS_CONNECTION
        bus = Gio.DBusConnection.new_for_address_sync(self.address, flags, None, None)
        self.stack.callback(lambda: None if bus.is_closed() else bus.close_sync(None))
        return bus

    def subscribe(self, interface, member, path, callback):
        tag = self.bus.signal_subscribe(FRONT, interface, member, path, None, Gio.DBusSignalFlags.NONE, callback)
        self.stack.callback(self.bus.signal_unsubscribe, tag)

    def start(self, name, command, **extra):
        process = subprocess.Popen(command, env=dict(self.env, **extra), stdout=self.output, stderr=self.output,
                                   start_new_session=True)
        self.stack.callback(stop_process_group, process)

        def ready():
            if process.poll() is not None:
                raise AssertionError(f"{name} exited with {process.returncode}\n{self.trace()[-1600:]}")
            return call(self.bus, "org.freedesktop.DBus", "/org/freedesktop/DBus",
                        "org.freedesktop.DBus", "NameHasOwner", "(s)", name)[0]
        spin(ready, name, 12)
        return process

    def setting(self, method, signature, *args):
        return call(self.bus, FRONT, DESKTOP, SETTINGS, method, signature, *args)[0]

    def request(self, method="OpenFile", parent="", title="Choose", bus=None, **options):
        # Clients using the default token reuse the same request object
        # path. Give each operation a distinct signal subscription key.
        self.serial += 1
        inputs = {"current_folder": GLib.Variant("ay", os.fsencode(self.folder) + b"\0"),
                  "handle_token": GLib.Variant("s", f"vela{self.serial}")}
        inputs.update(options)
        return call(bus or self.bus, FRONT, DESKTOP, CHOOSER, method, "(ssa{sv})", parent, title, inputs)[0]

    def close(self, handle):
        call(self.bus, FRONT, handle, REQUEST, "Close", "()")

    def answer(self, handle, expected=0):
        spin(lambda: handle in self.responses, "the portal response")
        results = self.responses[handle]
        assert len(results) == 1, results
        response, values = results[0]
        assert response == expected, results
        return values

    def windows(self, count):
        def files(state):
            return [w for w in state.windows if w["app"] == "vela-files"]
        state = self.vela.wait_for(lambda state: len(files(state)) == count, what=f"{count} Files windows")
        return files(state)

    def opened(self):
        window = self.windows(1)[0]
        return self.vela.wait_still(window["id"])

    def keys(self, *keys):
        for key in keys:
            self.send("key", key, "sleep", 90)


def paths(result):
    items = []
    for uri in result["uris"]:
        parsed = urlsplit(uri)
        assert (parsed.scheme, parsed.netloc, parsed.query, parsed.fragment) == ("file", "", "", "")
        items.append(unquote_to_bytes(parsed.path))
    return items


@unittest.skipUnless(SERVICE.exists() and FILES.exists(), "Desktop apps not built")
@unittest.skipUnless(XDP and STORE and Gio, "Install xdg-desktop-portal and the Gio Python bindings")
class Portals(unittest.TestCase):
    def desktop(self, scale="1", activate=False):
        stack = contextlib.ExitStack()
        self.addCleanup(stack.close)
        return Desktop(stack, scale, activate)

    def test_bus_activation(self):
        desk = self.desktop(activate=True)
        self.assertEqual(desk.setting("ReadOne", "(ss)", APPEARANCE, "color-scheme"), 1)
        handle = desk.request()
        desk.opened()
        desk.keys("End", "Return")
        self.assertEqual(paths(desk.answer(handle)), [os.fsencode(desk.folder / "Zeta.txt")])
        desk.windows(0)

    def test_address_bar_and_keyboard_save(self):
        desk = self.desktop()
        sub = desk.folder / "Projects"
        chosen = sub / "report.txt"
        chosen.write_text("unchanged")
        handle = desk.request("SaveFile", current_name=GLib.Variant("s", "draft.txt"))
        desk.opened()
        desk.keys("Ctrl+l")
        desk.send("type", "Projects/report.txt", "sleep", 110)
        desk.keys("Return")
        time.sleep(0.45 * TIME_SCALE)
        desk.keys("Ctrl+Return")
        time.sleep(0.35 * TIME_SCALE)
        desk.keys("Tab", "Return")
        self.assertEqual(paths(desk.answer(handle)), [os.fsencode(chosen)])
        self.assertEqual(chosen.read_text(), "unchanged")
        self.assertFalse((desk.folder / "report.txt").exists())

    def test_settings_follow_apps_and_report_changes(self):
        desk = self.desktop()
        self.assertEqual(desk.setting("ReadOne", "(ss)", APPEARANCE, "color-scheme"), 1)
        with self.assertRaises(GLib.Error):
            desk.setting("ReadOne", "(ss)", APPEARANCE, "missing")
        changes = []
        desk.subscribe(SETTINGS, "SettingChanged", DESKTOP, lambda *args: changes.append(args[5].unpack()))
        for folder, name, data in (
            ("Vela", "vela-shell.conf", "[appearance]\nshellTheme=dark\nappTheme=light\naccent=#123456\n"),
            ("vela", "vela.conf", "animation-effects=no\n"),
        ):
            target = desk.config / folder / name
            target.parent.mkdir(exist_ok=True, parents=True)
            tmp = target.with_suffix(".tmp")
            tmp.write_text(data)
            tmp.replace(target)
        spin(lambda: len(changes) >= 3, "the three appearance changes")
        self.assertCountEqual([c[:2] for c in changes], [
            (APPEARANCE, k) for k in ("color-scheme", "accent-color", "reduced-motion")])
        values = desk.setting("ReadAll", "(as)", ["org.freedesktop.*"])[APPEARANCE]
        self.assertEqual(values["color-scheme"], 2)
        self.assertEqual(values["button-placement"], ([], ["minimize", "maximize", "close"]))
        self.assertEqual(values["reduced-motion"], 1)
        for actual, expected in zip(values["accent-color"], (0x12, 0x34, 0x56), strict=True):
            self.assertAlmostEqual(actual, expected / 255, places=6)

    def test_keyboard_filters_choices_and_folders(self):
        desk = self.desktop()
        text = ("Text", [(1, "text/*")])
        glob = ("Pictures", [(0, "*.jpg")])
        options = {"filters": GLib.Variant("a(sa(us))", [glob, text]),
                   "current_filter": GLib.Variant("(sa(us))", text),
                   "choices": GLib.Variant("a(ssa(ss)s)", [
                       ("format", "Format", [("text", "Text"), ("ini", "INI")], "ini"),
                       ("read", "Read only", [], "true")])}
        handle = desk.request(multiple=GLib.Variant("b", True), **options)
        desk.opened()
        desk.keys("Ctrl+a", "Return")
        response = desk.answer(handle)
        self.assertEqual(paths(response), [os.fsencode(desk.folder / name) for name in ("A #ü.txt", "Zeta.txt")])
        self.assertEqual(response["current_filter"], text)
        self.assertEqual(response["choices"], [("format", "ini"), ("read", "true")])
        desk.windows(0)
        handle = desk.request(directory=GLib.Variant("b", True))
        desk.opened()
        desk.keys("Home", "Ctrl+Return")
        self.assertEqual(paths(desk.answer(handle)), [os.fsencode(desk.folder / "Projects")])

    def test_enter_uses_selection_not_cursor(self):
        desk = self.desktop()
        for icons in (False, True):
            with self.subTest(icons=icons):
                handle = desk.request(multiple=GLib.Variant("b", True),
                                      filters=GLib.Variant("a(sa(us))", [("Text", [(1, "text/*")])]))
                desk.opened()
                if icons:
                    desk.keys("Ctrl+Shift+3")
                desk.keys("Ctrl+a", "space", "Return")
                self.assertEqual(paths(desk.answer(handle)), [os.fsencode(desk.folder / "A #ü.txt")])
                desk.windows(0)

    def test_enter_cannot_resurrect_a_deselected_file(self):
        desk = self.desktop()
        handle = desk.request(multiple=GLib.Variant("b", True))
        desk.opened()
        desk.keys("x", "x", "End", "space", "Return")
        time.sleep(0.35 * TIME_SCALE)
        desk.windows(1)
        desk.keys("End", "Return")
        self.assertEqual(paths(desk.answer(handle)), [os.fsencode(desk.folder / "Zeta.txt")])

    def test_address_retires_pending_same_folder_search(self):
        desk = self.desktop()
        handle = desk.request()
        desk.opened()
        desk.send("key", "Ctrl+f", "sleep", 70, "key", "x", "key", "Ctrl+l",
                  "sleep", 50, "type", "Zeta.txt", "key", "Return")
        time.sleep(0.7 * TIME_SCALE)
        desk.keys("Return")
        self.assertEqual(paths(desk.answer(handle)), [os.fsencode(desk.folder / "Zeta.txt")])

    def test_address_retires_old_save_cursor(self):
        desk = self.desktop()
        handle = desk.request("SaveFile", current_name=GLib.Variant("s", "draft.txt"))
        desk.opened()
        desk.keys("Ctrl+l")
        desk.send("type", "Zeta.txt", "sleep", 110)
        desk.keys("Return")
        time.sleep(0.35 * TIME_SCALE)
        desk.keys("Ctrl+l")
        desk.send("type", "new.txt", "sleep", 110)
        desk.keys("Return")
        time.sleep(0.35 * TIME_SCALE)
        desk.keys("Return")
        self.assertEqual(paths(desk.answer(handle)), [os.fsencode(desk.folder / "new.txt")])
        self.assertFalse((desk.folder / "new.txt").exists())

    def test_range_anchor_survives_new_file(self):
        desk = self.desktop()
        handle = desk.request(multiple=GLib.Variant("b", True))
        desk.opened()
        desk.keys("Home", "Down")
        (desk.folder / "000.txt").write_text("new")
        time.sleep(0.7 * TIME_SCALE)
        desk.keys("Shift+Down", "Return")
        self.assertEqual(paths(desk.answer(handle)), [os.fsencode(desk.folder / name) for name in ("A #ü.txt", "Image.jpg")])

    def test_change_options_and_filter(self):
        desk = self.desktop()
        text = ("Text", [(1, "text/*")])
        image = ("Image", [(0, "*.jpg")])
        handle = desk.request(filters=GLib.Variant("a(sa(us))", [text, image]),
                              choices=GLib.Variant("a(ssa(ss)s)", [
                                  ("format", "Format", [("text", "Text"), ("ini", "INI")], "ini"),
                                  ("read", "Read only", [], "true")]))
        x, y, w, h = desk.opened()
        desk.send("move", x + 60, y + h - 28, "sleep", 90, "click", "left", "sleep", 320)
        desk.keys("Tab", "Up", "Tab", "space", "Tab", "Return")
        time.sleep(0.35 * TIME_SCALE)
        desk.send("move", x + w - 80, y + h - 69, "sleep", 90, "click", "left", "sleep", 280)
        desk.keys("End", "Return")
        time.sleep(0.35 * TIME_SCALE)
        desk.send("move", x + 300, y + 203, "sleep", 90, "click", "left", "sleep", 70, "click", "left")
        response = desk.answer(handle)
        self.assertEqual(paths(response), [os.fsencode(desk.folder / "Image.jpg")])
        self.assertEqual(response["choices"], [("format", "text"), ("read", "false")])
        self.assertEqual(response["current_filter"], image)

    def test_escape_in_location_and_search(self):
        desk = self.desktop()
        handle = desk.request()
        desk.opened()
        desk.keys("Ctrl+l", "r", "Escape")
        desk.windows(1)
        desk.keys("Ctrl+f", "z", "e", "t", "a", "Return", "Escape")
        time.sleep(0.55 * TIME_SCALE)
        desk.windows(1)
        desk.keys("End", "Return")
        self.assertEqual(paths(desk.answer(handle)), [os.fsencode(desk.folder / "Zeta.txt")])

    def test_removed_history_entry_can_be_retried(self):
        desk = self.desktop()
        handle = desk.request(directory=GLib.Variant("b", True))
        desk.opened()
        desk.keys("Home", "Return")
        time.sleep(0.3 * TIME_SCALE)
        desk.keys("Alt+Up")
        time.sleep(0.3 * TIME_SCALE)
        projects = desk.folder / "Projects"
        projects.rmdir()
        desk.keys("Alt+Left")
        time.sleep(0.3 * TIME_SCALE)
        projects.mkdir()
        desk.keys("Alt+Left")
        time.sleep(0.3 * TIME_SCALE)
        desk.keys("Ctrl+Return")
        self.assertEqual(paths(desk.answer(handle)), [os.fsencode(projects)])

    def test_double_click_returns_the_file_without_launching_it(self):
        desk = self.desktop()
        handle = desk.request(filters=GLib.Variant("a(sa(us))", [("Pictures", [(0, "*.jpg")])]))
        x, y, _, _ = desk.opened()
        # The second row after Projects. Release after activation must
        # not invalidate a selection already being checked on the worker.
        desk.send("move", x + 308, y + 203, "sleep", 100, "click", "left", "sleep", 65, "click", "left")
        self.assertEqual(paths(desk.answer(handle)), [os.fsencode(desk.folder / "Image.jpg")])
        self.assertEqual(desk.windows(0), [])

    def test_save_and_overwrite_never_write_files(self):
        desk = self.desktop()
        handle = desk.request("SaveFile", current_name=GLib.Variant("s", "draft.txt"))
        desk.opened()
        desk.keys("Return")
        self.assertEqual(paths(desk.answer(handle)), [os.fsencode(desk.folder / "draft.txt")])
        self.assertFalse((desk.folder / "draft.txt").exists())
        desk.windows(0)
        handle = desk.request("SaveFile", current_name=GLib.Variant("s", "Zeta.txt"))
        desk.opened()
        desk.keys("Return")
        time.sleep(0.35 * TIME_SCALE)
        desk.windows(1)
        # Repeated Enter must not approve replacement. Focus Replace
        # deliberately before accepting the second confirmation.
        desk.keys("Return")
        time.sleep(0.35 * TIME_SCALE)
        desk.windows(1)
        desk.keys("Ctrl+Return")
        time.sleep(0.35 * TIME_SCALE)
        desk.keys("Tab", "Return")
        self.assertEqual(paths(desk.answer(handle)), [os.fsencode(desk.folder / "Zeta.txt")])
        self.assertEqual((desk.folder / "Zeta.txt").read_text(), "original")
        desk.windows(0)
        handle = desk.request("SaveFiles", files=GLib.Variant("aay", [b"Zeta.txt\0", b"Zeta.txt\0", b"\xff\xe9.bin\0"]))
        desk.opened()
        desk.keys("Ctrl+Return")
        self.assertEqual(paths(desk.answer(handle)),
                         [os.fsencode(desk.folder) + b"/" + name
                          for name in (b"Zeta (1).txt", b"Zeta (2).txt", b"\xff\xe9.bin")])
        self.assertEqual(len(list(desk.folder.iterdir())), 4)

    def test_cancel_close_and_concurrent_callers(self):
        desk = self.desktop()
        early = desk.request()
        desk.close(early)
        lost = desk.connection()
        desk.request(title="First", bus=lost)
        other = desk.request(title="Second")
        desk.windows(2)
        lost.close_sync(None)
        self.assertTrue(desk.windows(1)[0]["title"].startswith("Second"))
        desk.close(other)
        desk.windows(0)
        handle = desk.request()
        desk.opened()
        desk.keys("Escape")
        desk.answer(handle, 1)
        # Request.Close does not produce a public Response signal.
        self.assertEqual(set(desk.responses), {handle})

    def test_picker_and_settings_survive_inhibit_backend_loss(self):
        desk = self.desktop()
        handle = desk.request()
        desk.opened()
        desk.power.kill()
        desk.power.wait(timeout=5)
        self.assertEqual(desk.setting("ReadOne", "(ss)", APPEARANCE, "color-scheme"), 1)
        desk.keys("End", "Return")
        self.assertEqual(paths(desk.answer(handle)), [os.fsencode(desk.folder / "Zeta.txt")])
        desk.windows(0)

    def test_inhibit_survives_picker_cancellation_and_backend_loss(self):
        desk = self.desktop()

        def held(count):
            desk.vela.wait_for(lambda _: (s := desk.vela.query("watch power"))["portal"]
                               and s["portalIdle"] == s["portalSuspend"] == count,
                               read_state=False, what=f"{count} portal holds")

        hold = call(desk.bus, FRONT, DESKTOP, INHIBIT, "Inhibit", "(sua{sv})", "", 12,
                    {"handle_token": GLib.Variant("s", "power")})[0]
        held(1)
        first = desk.request()
        desk.opened()
        self.assertEqual(desk.setting("ReadOne", "(ss)", APPEARANCE, "color-scheme"), 1)
        desk.close(first)
        desk.windows(0)
        held(1)
        desk.request()
        desk.opened()
        desk.backend.kill()
        desk.backend.wait(timeout=5)
        desk.windows(0)
        self.assertIsNone(desk.power.poll())
        held(1)
        desk.close(hold)
        held(0)

    def test_lost_picker_and_lost_backend(self):
        desk = self.desktop()
        handle = desk.request()
        desk.opened()
        # Only the child of this test's backend. Pin it before signalling.
        pid = desk.backend.pid
        children = Path(f"/proc/{pid}/task/{pid}/children")
        child, = map(int, children.read_text().split())
        fd = os.pidfd_open(child)
        try:
            self.assertTrue(Path(f"/proc/{child}/exe").samefile(FILES))
            self.assertIn(str(child), children.read_text().split())
            signal.pidfd_send_signal(fd, signal.SIGKILL)
        finally:
            os.close(fd)
        desk.answer(handle, 2)
        desk.windows(0)
        # A fresh request works after the failure. Losing the service
        # closes the private pipe, even with no events from the caller.
        desk.request()
        desk.opened()
        desk.backend.kill()
        desk.backend.wait(timeout=5)
        desk.windows(0)

    def placement(self, version, scale, modal, rate=60):
        desk = self.desktop(f"HEADLESS-1=1,HEADLESS-2={scale}")
        vela = desk.vela
        vela.command(f"test-output add 1920x1080@{rate}")
        state = vela.wait_for(lambda s: len(s["outputs"]) == 2, what="a second output")
        second = next(o for o in state["outputs"] if o["name"] == "HEADLESS-2")
        parent = Window(vela, "org.vela.parent", size=(600, 380))
        px, py, pw, ph = drag(vela, parent.id, second["x"] + 348, 238)
        desk.send("move", 120, 80)
        handle = desk.request(parent="wayland:" + parent.export(version), modal=GLib.Variant("b", modal))
        x, y, w, h = desk.opened()
        self.assertTrue(has_parent(vela, "vela-files"))
        self.assertEqual(desk.windows(1)[0]["output"], "HEADLESS-2")
        self.assertEqual((x, y), (px + (pw - w) // 2, py + (ph - h) // 2))
        trace = desk.trace()
        self.assertIn("Qt Quick renders with Vulkan", trace)
        link = re.search(r"zxdg_imported_v2[#@]\d+\.set_parent_of\((wl_surface[#@]\d+)\)", trace)
        self.assertIsNotNone(link)
        self.assertIn(".import_toplevel(", trace[:link.start()])
        self.assertGreater(trace.index(link[1] + ".attach(wl_buffer"), link.end())
        if ".get_xdg_dialog(" in trace:
            self.assertEqual(".set_modal()" in trace, modal)
        parent.command("revoke")
        spin(lambda: not has_parent(vela, "vela-files"), "the export to retire")
        self.assertEqual(desk.opened(), (x, y, w, h))
        self.assertEqual(desk.vela.state()["focused"], desk.windows(1)[0]["id"])
        desk.keys("Escape")
        desk.answer(handle, 1)

    def test_parent_v1(self):
        self.placement(1, 1, True)

    def test_parent_fast_output(self):
        self.placement(2, 1, False, 360)

    def test_parent_fractional(self):
        self.placement(2, 1.25, False, 120)

    def test_parent_fractional_modal(self):
        self.placement(2, 1.5, True, 180)
