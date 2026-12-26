#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""CLI integration with a fake Vela socket and a fresh private D-Bus daemon."""
import json
import os
from pathlib import Path
import select
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import unittest


def caffeine(enabled, seconds=None):
    remaining = seconds if seconds is not None else -1 if enabled else 0
    return {"caffeine": enabled, "caffeineSecs": remaining, "caffeineDurationSecs": max(0, remaining)}


class IdleInhibit(unittest.TestCase):
    def setUp(self):
        root = self.enterContext(tempfile.TemporaryDirectory(prefix="vela-idle-", dir="/tmp"))
        self.env = {"HOME": root, "PATH": "/usr/bin:/bin", "XDG_RUNTIME_DIR": root,
                    "DBUS_SYSTEM_BUS_ADDRESS": f"unix:path={root}/no-system-bus",
                    "DBUS_SESSION_BUS_ADDRESS": f"unix:path={root}/no-user-bus", "WAYLAND_DISPLAY": "fake"}
        self.context = None

    def start(self, target):
        self.process = self.enterContext(subprocess.Popen(
            [ADAPTER, "--idle-inhibit", target], env=self.env, bufsize=0,
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE))
        self.addCleanup(self.process.kill)
        self.receipt = {"uid": os.getuid(), "pid": self.process.pid, "target": target,
                        "backend": "vela-caffeine" if target == "vela" else "freedesktop-screensaver"}

    def line(self):
        deadline = time.monotonic() + 6
        while time.monotonic() < deadline:
            if self.context:
                while self.context.pending():
                    self.context.iteration(False)
            if select.select([self.process.stdout], [], [], .01)[0]:
                return self.process.stdout.readline()
        self.fail("idle inhibitor timed out")

    def expect(self, status):
        line = self.line()
        if not line:
            code = self.process.wait(timeout=3)
            error = self.process.stderr.read().decode(errors="replace").strip()
            self.fail(f"unexpected EOF before {status}, adapter exited {code}: {error}")
        self.assertEqual(json.loads(line), dict(self.receipt, status=status))

    def release(self, request=b"release\n"):
        self.expect("held")
        if request is None:
            self.process.stdin.close()
        else:
            self.process.stdin.write(request)

    def finish(self, code, *, released=True):
        if released:
            self.expect("released")
        self.assertEqual(self.line(), b"")
        self.assertEqual(self.process.wait(timeout=3), code, self.process.stderr.read())

    def vela_socket(self):
        listener = self.enterContext(socket.socket(socket.AF_UNIX))
        listener.bind(str(Path(self.env["XDG_RUNTIME_DIR"]) / "vela-fake.sock"))
        listener.listen()
        listener.settimeout(4)
        self.start("vela")

        def respond(expected, state):
            connection, _ = listener.accept()
            with connection:
                connection.settimeout(3)
                self.assertEqual(connection.recv(256), expected.encode() + b"\n")
                if state is not None:
                    connection.sendall(json.dumps(state).encode() + b"\n")
        return respond

    def check_vela(self, request):
        respond = self.vela_socket()
        respond("accessibility", caffeine(False))
        respond("caffeine-set on", {"ok": True, "state": caffeine(True)})
        self.release(request)
        respond("accessibility", caffeine(True))
        respond("caffeine-set off", {"ok": True, "state": caffeine(False)})
        respond("accessibility", caffeine(False))
        self.finish(0 if request == b"release\n" else 1)

    def test_vela_release(self):
        self.check_vela(b"release\n")

    def test_vela_eof_releases_without_passing(self):
        self.check_vela(None)

    def test_vela_bad_request_releases_without_passing(self):
        self.check_vela(b"release!\n")

    def test_vela_existing_inhibitor_is_untouched(self):
        respond = self.vela_socket()
        respond("accessibility", caffeine(True))
        self.finish(1, released=False)

    def test_vela_lost_acknowledgement_unwinds_without_a_success_record(self):
        respond = self.vela_socket()
        respond("accessibility", caffeine(False))
        respond("caffeine-set on", None)
        respond("accessibility", caffeine(True))
        respond("caffeine-set off", {"ok": True, "state": caffeine(False)})
        respond("accessibility", caffeine(False))
        self.finish(1, released=False)

    def test_vela_replacement_timer_is_untouched(self):
        respond = self.vela_socket()
        respond("accessibility", caffeine(False))
        respond("caffeine-set on", {"ok": True, "state": caffeine(True)})
        self.release()
        respond("accessibility", caffeine(True, 30))
        self.finish(1, released=False)

    def plasma(self, *, cookie=42, drop_owner=False, request=b"release\n"):
        try:
            from gi.repository import Gio, GLib
        except ImportError:
            self.skipTest("Gio Python bindings unavailable")
        if not shutil.which("dbus-daemon"):
            self.skipTest("dbus-daemon unavailable")
        daemon = Gio.TestDBus.new(Gio.TestDBusFlags.NONE)
        daemon.up()
        self.addCleanup(daemon.down)
        address = daemon.get_bus_address()
        self.assertTrue(address)
        self.env["DBUS_SESSION_BUS_ADDRESS"] = address
        flags = Gio.DBusConnectionFlags.AUTHENTICATION_CLIENT | Gio.DBusConnectionFlags.MESSAGE_BUS_CONNECTION
        bus = Gio.DBusConnection.new_for_address_sync(address, flags, None, None)
        self.addCleanup(bus.close_sync, None)
        self.context = GLib.MainContext.default()
        name = "org.freedesktop.ScreenSaver"
        interface = Gio.DBusNodeInfo.new_for_xml(f"""<node><interface name="{name}">
          <method name="Inhibit"><arg type="s"/><arg type="s"/><arg type="u" direction="out"/></method>
          <method name="UnInhibit"><arg type="u"/></method>
        </interface></node>""")
        calls = []

        def method(connection, sender, path, interface, member, parameters, invocation):
            calls.append((sender, member, parameters.unpack()))
            invocation.return_value(GLib.Variant("(u)", (cookie,)) if member == "Inhibit" else None)

        def ownership(operation, args):
            status = bus.call_sync("org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
                                   operation, args, None, Gio.DBusCallFlags.NONE, 3000, None)
            self.assertEqual(status.unpack(), (1,))

        bus.register_object("/org/freedesktop/ScreenSaver", interface.interfaces[0], method, None, None)
        ownership("RequestName", GLib.Variant("(su)", (name, 4)))
        self.start("plasma")
        if not cookie:
            self.finish(1, released=False)
            self.assertEqual([call[1] for call in calls], ["Inhibit"])
            return
        self.expect("held")
        if drop_owner:
            ownership("ReleaseName", GLib.Variant("(s)", (name,)))
        if request is None:
            self.process.stdin.close()
        else:
            self.process.stdin.write(request)
        self.finish(1 if drop_owner or request is None else 0, released=not drop_owner)
        self.assertEqual([call[1] for call in calls], ["Inhibit", "UnInhibit"])
        self.assertEqual(calls[0][0], calls[1][0])
        self.assertEqual(calls[1][2], (cookie,))

    def test_plasma_release(self):
        self.plasma()

    def test_plasma_eof_releases_without_passing(self):
        self.plasma(request=None)

    def test_plasma_lost_service_owner_invalidates_receipt(self):
        self.plasma(drop_owner=True)

    def test_plasma_rejects_empty_cookie(self):
        self.plasma(cookie=0)


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: idle_inhibit.py BUILD/tools/vela-bench-desktop")
    if os.getuid() == 0:
        sys.exit(77)
    ADAPTER = Path(sys.argv.pop()).resolve(strict=True)
    unittest.main(verbosity=2)
