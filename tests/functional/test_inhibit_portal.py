# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""A controlled frontend and a real compositor. The distribution frontend
and sandbox also run in portal_integration.py when installed."""

from pathlib import Path
import sys
import unittest

from harness import ROOT, Session

sys.path.insert(0, str(Path(ROOT) / "shell/portal"))
from test_portal import BACKEND, BINARY, DESKTOP, FRONTEND, IMPL, activate, dbus, invoke, portal  # noqa: E402


@unittest.skipUnless(dbus and BINARY.is_file(), "needs python-dbus and the Vela portal")
class InhibitPortal(unittest.TestCase):
    def test_idle_and_suspend_are_independent(self):
        with portal() as (private, frontend), Session(env={"DBUS_SESSION_BUS_ADDRESS": private.address}) as vela:
            frontend.request_name(FRONTEND)
            activate(frontend, {"XDG_RUNTIME_DIR": vela.env["XDG_RUNTIME_DIR"], "WAYLAND_DISPLAY": vela.display})
            client = dbus.bus.BusConnection(private.address)
            self.addCleanup(client.close)
            prefix = DESKTOP + "/request/" + client.get_unique_name()[1:].replace(".", "_") + "/"

            def expect(idle, suspend):
                vela.wait_for(lambda _: (s := vela.query("watch power"))["portal"]
                              and s["portalIdle"] == idle and s["portalSuspend"] == suspend,
                              read_state=False, what=f"{idle} idle and {suspend} suspend")

            for key, flags in (("idle", 8), ("other", 8), ("sleep", 4)):
                invoke(frontend, BACKEND, DESKTOP, IMPL + "Inhibit", "Inhibit", "ossua{sv}",
                       prefix + key, "app", "", flags, {})
            expect(1, 1)
            invoke(frontend, BACKEND, prefix + "idle", IMPL + "Request", "Close")
            expect(1, 1)
            invoke(frontend, BACKEND, prefix + "other", IMPL + "Request", "Close")
            expect(0, 1)
            client.close()
            expect(0, 0)
            frontend.release_name(FRONTEND)
            vela.wait_for(lambda _: not vela.query("watch power")["portal"],
                          read_state=False, what="frontend loss disarms automatic sleep")
