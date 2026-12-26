#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Exercise the private implementation and public Inhibit routes on an isolated bus."""

from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
import json
import os
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import unittest

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tests" / "functional"))
import harness  # noqa: E402

try:
    import dbus
except ImportError:
    dbus = None

FRONTEND = "org.freedesktop.portal.Desktop"
BACKEND = "org.freedesktop.impl.portal.desktop.vela"
DESKTOP = "/org/freedesktop/portal/desktop"
PUBLIC = "org.freedesktop.portal."
IMPL = "org.freedesktop.impl.portal."
BINARY = Path(harness.BUILD) / "shell" / "portal" / "xdg-desktop-portal-vela"


def invoke(bus, destination, path, interface, method, signature="", *args):
    return bus.call_blocking(destination, path, interface, method, signature, args, timeout=8)


def activate(bus, env):
    invoke(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
           "UpdateActivationEnvironment", "a{ss}", env)


def installed(name):
    for directory in ("/usr/lib", "/usr/libexec", "/usr/lib/xdg-desktop-portal"):
        executable = Path(directory) / name
        if executable.is_file():
            return executable
    return None


@contextmanager
def portal(public=False):
    with tempfile.TemporaryDirectory() as root:
        path = Path(root)
        service = (ROOT / "shell/portal/vela.service.in").read_text()
        (path / f"{BACKEND}.service").write_text(service.replace("@CMAKE_INSTALL_FULL_LIBEXECDIR@", str(BINARY.parent)))
        if public:
            for name, program in ((FRONTEND, "xdg-desktop-portal"), (IMPL + "PermissionStore", "xdg-permission-store")):
                exe = installed(program)
                if not exe:
                    raise unittest.SkipTest(f"{program} not installed")
                (path / f"{name}.service").write_text(f"[D-BUS Service]\nName={name}\nExec={exe}\n")
        config = path / "xdg-desktop-portal"
        config.mkdir()
        shutil.copy(ROOT / "session/vela-portals.conf", config)
        shutil.copy(ROOT / "shell/portal/vela.portal", path)
        with harness.PrivateBus(services=root) as private:
            client = dbus.bus.BusConnection(private.address)
            activate(client, {"WAYLAND_DISPLAY": "wayland-portal", "XDG_CURRENT_DESKTOP": "Vela",
                              "XDG_DESKTOP_PORTAL_DIR": root, "XDG_CONFIG_HOME": root,
                              "XDG_DATA_DIRS": os.environ["XDG_DATA_DIRS"]})
            try:
                yield private, client
            finally:
                client.close()


class Probe(unittest.TestCase):
    def test_backend_restart_preserves_public_request_until_close(self):
        with portal(public=True) as (private, client), socket.socket(socket.AF_UNIX) as server:
            server.settimeout(4)
            server.bind(private.env["XDG_RUNTIME_DIR"] + "/vela-wayland-portal.sock")
            server.listen()
            env = dict(private.env, DBUS_SESSION_BUS_ADDRESS=private.address, WAYLAND_DISPLAY="wayland-portal",
                       XDG_CURRENT_DESKTOP="Vela")
            process = subprocess.Popen([BINARY], env=env)
            try:
                deadline = time.monotonic() + 4
                while not client.name_has_owner(BACKEND):
                    self.assertIsNone(process.poll())
                    self.assertLess(time.monotonic(), deadline)
                    time.sleep(0.01)
                with ThreadPoolExecutor(max_workers=1) as pool:
                    request = pool.submit(invoke, client, FRONTEND, DESKTOP, PUBLIC + "Inhibit", "Inhibit",
                                          "sua{sv}", "", 12, {"handle_token": "presentation"})
                    peer = self.enterContext(server.accept()[0])
                    peer.settimeout(4)
                    self.assertEqual(peer.recv(100), b"power-portal 12\n")
                    peer.sendall(b"ok\n")
                    path = request.result(timeout=4)
                    # The next round trip proves the first acknowledgement
                    # has been processed. Leave this second request pending.
                    client.call_async(FRONTEND, DESKTOP, PUBLIC + "Inhibit", "Inhibit", "sua{sv}",
                                      ("", 4, {"handle_token": "pending"}), None, None)
                    self.assertEqual(peer.recv(100), b"power-portal 12\n")
            finally:
                process.kill()
                process.wait(timeout=5)

            # Reactivate only the backend. The existing public handle must
            # remain closable, and the unconfirmed request must not survive.
            client.start_service_by_name(BACKEND)
            with server.accept()[0] as peer:
                peer.settimeout(4)
                self.assertEqual(peer.recv(100), b"power-portal 12\n")
                peer.sendall(b"ok\n")
                invoke(client, FRONTEND, path, PUBLIC + "Request", "Close")
                self.assertEqual(peer.recv(100), b"power-portal 0\n")
                peer.sendall(b"ok\n")

    def test_route_probe_releases_while_the_shell_is_alive(self):
        with portal(public=True) as (private, client), socket.socket(socket.AF_UNIX) as server:
            server.settimeout(4)
            server.bind(private.env["XDG_RUNTIME_DIR"] + "/vela-wayland-portal.sock")
            server.listen()
            env = dict(private.env, DBUS_SESSION_BUS_ADDRESS=private.address)
            process = subprocess.Popen([BINARY.parent / "vela-portal-probe-fixture"], env=env)
            try:
                with server.accept()[0] as peer:
                    peer.settimeout(4)
                    command = peer.recv(100)
                    if command == b"power-portal 4\n":
                        peer.sendall(b"ok\n")
                        command = peer.recv(100)
                    self.assertEqual(command, b"power-portal 0\n")
                    peer.sendall(b"ok\n")
                    self.assertIsNone(process.poll())
                    peer.settimeout(0.35)
                    with self.assertRaises(TimeoutError):
                        peer.recv(100)
            finally:
                process.terminate()
                process.wait(timeout=5)


class Backend(unittest.TestCase):
    def setUp(self):
        self.private, self.frontend = self.enterContext(portal())
        self.frontend.request_name(FRONTEND)
        self.client = dbus.bus.BusConnection(self.private.address)
        self.addCleanup(self.client.close)
        self.path = DESKTOP + "/request/" + self.client.get_unique_name()[1:].replace(".", "_") + "/"
        self.server = socket.socket(socket.AF_UNIX)
        self.addCleanup(self.server.close)
        self.server.settimeout(4)
        self.server.bind(self.private.env["XDG_RUNTIME_DIR"] + "/vela-wayland-portal.sock")
        self.server.listen()

    def connect(self):
        peer = self.server.accept()[0]
        self.addCleanup(peer.close)
        peer.settimeout(3)
        return peer

    def send(self, key, flags):
        self.frontend.call_async(BACKEND, DESKTOP, IMPL + "Inhibit", "Inhibit", "ossua{sv}",
                                 (self.path + key, "app", "", flags, {}), None, None)

    def test_same_flags_close_requires_durable_release(self):
        self.send("first", 4)
        peer = self.connect()
        self.assertEqual(peer.recv(100), b"power-portal 4\n")
        peer.sendall(b"ok\n")
        self.send("second", 4)
        self.assertEqual(peer.recv(100), b"power-portal 4\n")
        peer.sendall(b"ok\n")
        state = Path(self.private.env["XDG_RUNTIME_DIR"]) / "vela-wayland-portal.sock.inhibit"
        deadline = time.monotonic() + 3
        while not state.exists() or len(json.loads(state.read_bytes())["requests"]) != 2:
            self.assertLess(time.monotonic(), deadline)
            time.sleep(0.01)
        backup = state.with_suffix(".backup")
        state.rename(backup)
        state.mkdir()
        with self.assertRaisesRegex(dbus.DBusException, "Could not record release"):
            invoke(self.frontend, BACKEND, self.path + "first", IMPL + "Request", "Close")
        state.rmdir()
        backup.rename(state)
        invoke(self.frontend, BACKEND, self.path + "first", IMPL + "Request", "Close")
        self.assertEqual(json.loads(state.read_bytes())["requests"], {self.path + "second": 4})
        invoke(self.frontend, BACKEND, self.path + "second", IMPL + "Request", "Close")
        self.assertEqual(peer.recv(100), b"power-portal 0\n")
        peer.sendall(b"ok\n")
        self.assertFalse(state.exists())

    def test_busy_rejects_a_pending_acquisition_without_leaking_a_hold(self):
        self.send("attempt", 4)
        peer = self.connect()
        self.assertEqual(peer.recv(100), b"power-portal 4\n")
        peer.sendall(b"busy\n")
        self.assertEqual(peer.recv(100), b"power-portal 0\n")
        peer.sendall(b"ok\n")
        with self.assertRaisesRegex(dbus.DBusException, "Unknown handle"):
            invoke(self.frontend, BACKEND, self.path + "attempt", IMPL + "Request", "Close")

    def test_owner_close_cancel_and_reconnect(self):
        with self.assertRaisesRegex(dbus.DBusException, "AccessDenied"):
            invoke(self.client, BACKEND, DESKTOP, IMPL + "Inhibit", "Inhibit", "ossua{sv}",
                   self.path + "untrusted", "app", "", 4, {})
        with self.assertRaisesRegex(dbus.DBusException, "Unsupported combination"):
            invoke(self.frontend, BACKEND, DESKTOP, IMPL + "Inhibit", "Inhibit", "ossua{sv}",
                   self.path + "mixed", "app", "", 5, {})
        self.send("idle", 8)
        peer = self.connect()
        self.assertEqual(peer.recv(100), b"power-portal 8\n")
        with self.assertRaisesRegex(dbus.DBusException, "AccessDenied"):
            invoke(self.client, BACKEND, self.path + "idle", IMPL + "Request", "Close")
        invoke(self.frontend, BACKEND, self.path + "idle", IMPL + "Request", "Close")
        peer.sendall(b"ok\n")
        self.assertEqual(peer.recv(100), b"power-portal 0\n")
        peer.sendall(b"ok\n")
        self.send("sleep", 4)
        self.assertEqual(peer.recv(100), b"power-portal 4\n")
        peer.sendall(b"ok\n")
        self.send("both", 12)
        self.assertEqual(peer.recv(100), b"power-portal 12\n")
        peer.sendall(b"ok\n")
        invoke(self.frontend, BACKEND, self.path + "both", IMPL + "Request", "Close")
        self.assertEqual(peer.recv(100), b"power-portal 4\n")
        peer.sendall(b"ok\n")
        peer.close()
        peer = self.connect()
        self.assertEqual(peer.recv(100), b"power-portal 4\n")
        peer.sendall(b"ok\n")
        self.client.close()
        self.assertEqual(peer.recv(100), b"power-portal 0\n")
        peer.sendall(b"ok\n")
        self.frontend.release_name(FRONTEND)
        self.assertEqual(peer.recv(100), b"")


if __name__ == "__main__":
    if dbus is None:
        print("python-dbus unavailable")
        sys.exit(77)
    if len(sys.argv) > 1 and Path(sys.argv[1]) == BINARY:
        sys.argv.pop(1)
    harness.isolate_from_host()
    unittest.main(verbosity=2)
