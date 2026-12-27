# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Inhibit through the distribution's public portal on a private session bus."""

from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import sys
import unittest

from harness import ROOT, Session, gpu_available, isolate_from_host

sys.path.insert(0, str(Path(ROOT) / "shell/portal"))
from test_portal import (BACKEND, BINARY, DESKTOP, FRONTEND, IMPL, PUBLIC,  # noqa: E402
                         activate, dbus, installed, invoke, portal)


@unittest.skipUnless(dbus, "python-dbus unavailable")
@unittest.skipUnless(BINARY.is_file(), "Vela portal not built")
class InhibitPortal(unittest.TestCase):
    def test_public_frontend(self):
        with portal(public=True) as (private, client), Session(env={"DBUS_SESSION_BUS_ADDRESS": private.address}) as vela:
            activate(client, {"XDG_RUNTIME_DIR": vela.env["XDG_RUNTIME_DIR"], "WAYLAND_DISPLAY": vela.display})

            def state():
                return vela.query("watch power")

            for flags in (8, 4, 12):
                path = invoke(client, FRONTEND, DESKTOP, PUBLIC + "Inhibit", "Inhibit", "sua{sv}",
                              "", flags, {"handle_token": "fixture" + str(flags)})
                vela.wait_for(lambda _: (s := state())["portalIdle"] == int(bool(flags & 8))
                              and s["portalSuspend"] == int(bool(flags & 4)), read_state=False, what="portal hold")
                invoke(client, FRONTEND, path, PUBLIC + "Request", "Close")
                vela.wait_for(lambda _: (s := state())["portal"] and not s["portalIdle"] and not s["portalSuspend"],
                              read_state=False, what="portal released")

    def test_generic_delegates_match_installed_backends(self):
        for name in ("gtk", "kde"):
            executable = installed("xdg-desktop-portal-" + name)
            if executable:
                with self.subTest(name=name):
                    self.compare_delegate(executable, IMPL + "desktop." + name)

    def compare_delegate(self, executable, delegate):
        with portal() as (private, client), Session(env={"DBUS_SESSION_BUS_ADDRESS": private.address}) as vela:
            client.request_name(FRONTEND)
            activate(client, {"XDG_RUNTIME_DIR": vela.env["XDG_RUNTIME_DIR"], "WAYLAND_DISPLAY": vela.display})
            env = dict(vela.client_env, QT_QPA_PLATFORM="wayland", GDK_BACKEND="wayland",
                       XDG_CURRENT_DESKTOP="Vela", QT_NO_XDG_DESKTOP_PORTAL="1")
            program = subprocess.Popen([executable], env=env, stderr=vela.log, stdout=vela.log)
            try:
                vela.wait_for(lambda _: client.name_has_owner(delegate), read_state=False, what=delegate)
                sender = client.get_unique_name()[1:].replace(".", "_")

                def exercise(destination):
                    result = []
                    for flags in (1, 2, 3, 0):
                        token = "test" + str(flags) + destination.split(".")[-1]
                        path = DESKTOP + "/request/" + sender + "/" + token
                        monitor = DESKTOP + "/session/" + sender + "/" + token
                        try:
                            if flags:
                                invoke(client, destination, DESKTOP, IMPL + "Inhibit", "Inhibit", "ossua{sv}",
                                       path, "app", "", flags, {})
                                invoke(client, destination, path, IMPL + "Request", "Close")
                                result.append("ok")
                            else:
                                code = invoke(client, destination, DESKTOP, IMPL + "Inhibit", "CreateMonitor",
                                              "ooss", path, monitor, "app", "")
                                result.append(code)
                                if not code:
                                    try:
                                        invoke(client, destination, DESKTOP, IMPL + "Inhibit", "QueryEndResponse",
                                               "o", monitor)
                                    finally:
                                        invoke(client, destination, monitor, IMPL + "Session", "Close")
                        except dbus.DBusException as error:
                            result.append(error.get_dbus_name())
                    return result

                self.assertEqual(exercise(delegate), exercise(BACKEND))
            finally:
                program.terminate()
                program.wait(timeout=5)

    @unittest.skipUnless(shutil.which("bwrap") and shutil.which("xdg-dbus-proxy"), "requires a sandbox and bus proxy")
    def test_sandboxed_client_exit(self):
        # Only the public portal is exposed to the child. No compositor
        # socket, private D-Bus address, display, home or service directory.
        with portal(public=True) as (private, client), Session(env={"DBUS_SESSION_BUS_ADDRESS": private.address}) as vela:
            activate(client, {"XDG_RUNTIME_DIR": vela.env["XDG_RUNTIME_DIR"], "WAYLAND_DISPLAY": vela.display})
            with tempfile.TemporaryDirectory() as root:
                path = root + "/bus"
                proxy = subprocess.Popen(["xdg-dbus-proxy", private.address, path, "--filter", "--talk=" + FRONTEND])
                try:
                    vela.wait_for(lambda _: os.path.exists(path), read_state=False, what="filtered bus")
                    script = """
import dbus, sys
bus = dbus.bus.BusConnection('unix:path=/bus')
bus.call_blocking('org.freedesktop.portal.Desktop', '/org/freedesktop/portal/desktop',
                  'org.freedesktop.portal.Inhibit', 'Inhibit', 'sua{sv}', ('', 12, {}), timeout=5)
sys.stdin.readline()
"""
                    command = ["bwrap", "--unshare-all", "--die-with-parent", "--clearenv", "--ro-bind", "/usr", "/usr",
                               "--symlink", "usr/lib", "/lib", "--symlink", "usr/lib", "/lib64", "--proc", "/proc",
                               "--dev", "/dev", "--ro-bind", path, "/bus", sys.executable, "-c", script]
                    with subprocess.Popen(command, stdin=subprocess.PIPE, stderr=subprocess.PIPE) as child:
                        try:
                            def held(_):
                                if child.poll() is not None:
                                    error = child.stderr.read().decode()
                                    if "bwrap:" in error and ("namespace" in error or "Operation not permitted" in error):
                                        self.skipTest("bubblewrap user namespaces unavailable")
                                    self.fail(error)
                                state = vela.query("watch power")
                                return state["portalIdle"] and state["portalSuspend"]
                            vela.wait_for(held, read_state=False, what="sandbox hold")
                        finally:
                            child.stdin.close()
                    self.assertEqual(child.returncode, 0)
                    vela.wait_for(lambda _: (s := vela.query("watch power"))["portal"]
                                  and not s["portalIdle"] and not s["portalSuspend"], read_state=False,
                                  what="client exit releases both flags")
                finally:
                    proxy.terminate()
                    proxy.wait(timeout=5)


if __name__ == "__main__":
    isolate_from_host()
    if not gpu_available() or not dbus:
        sys.exit(77)
    result = unittest.main(verbosity=2, exit=False).result
    if not result.wasSuccessful():
        sys.exit(1)
    if result.skipped:
        sys.exit(77)
