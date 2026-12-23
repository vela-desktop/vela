#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check inhibitor acquisition, accounting and release on a private desktop."""
import argparse
from contextlib import contextmanager
import json
import os
from pathlib import Path
import subprocess
import sys
import time
from types import SimpleNamespace
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tests/functional"))
sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from harness import BUILD, PrivateBus, Session, hermetic_environment, stop_process_group
from private_manager import CLIENT_VARIABLES, PrivateManager
from private_runtime import private_directory
from vela_bench import idle
from vela_bench.archive import read_json


@contextmanager
def compositor(target, env, root):
    runtime = Path(env["XDG_RUNTIME_DIR"])
    if target == "vela":
        with Session(env=env) as session:
            def check(active):
                observed = session.query("accessibility", timeout=4)
                if observed["caffeine"] is not active or observed["caffeineSecs"] != (-1 if active else 0):
                    raise RuntimeError("Unexpected Vela inhibition state")
            yield session.client_env, check
        return
    socket = "wayland-inhibit-private"
    with (root / "kwin.log").open("wb") as log:
        process = subprocess.Popen(["kwin_wayland", "--virtual", "--width", "1920", "--height", "1080",
                                    "--socket", socket, "--no-kactivities"],
                                   stdout=log, stderr=subprocess.STDOUT, env=env, start_new_session=True)
        try:
            def owner():
                if process.poll() is not None:
                    raise RuntimeError("Virtual KWin stopped")
                return subprocess.run(["busctl", "--address=" + env["DBUS_SESSION_BUS_ADDRESS"], "call",
                                       "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
                                       "GetNameOwner", "s", "org.freedesktop.ScreenSaver"],
                                      env=env, capture_output=True, text=True, timeout=4).stdout.strip()

            deadline = time.monotonic() + 15
            while time.monotonic() < deadline:
                name = owner()
                if (runtime / socket).is_socket() and name.startswith('s ":'):
                    break
                time.sleep(.15)
            else:
                raise RuntimeError("No ScreenSaver service in isolated KWin")

            def check(_active):
                # The native helper verifies Inhibit's cookie and the reply
                # from UnInhibit. Check the same owner spans the test.
                if owner() != name:
                    raise RuntimeError("ScreenSaver owner changed")

            yield dict(env, WAYLAND_DISPLAY=socket), check
        finally:
            stop_process_group(process, timeout=6)


class GuardManager(PrivateManager):
    """Run both real systemd-run clients in the test's disposable slice."""

    def mapped(self, command):
        if not self.slice:
            raise RuntimeError("The idle test requires the private supervisor")
        if command[-2:] != ["--idle-inhibit", self.target] or command.count("--user") != 2:
            raise RuntimeError("Expected nested idle inhibitor")
        self.units.update(idle.UNITS.values())
        args = []
        for arg in command[:-3]:
            args.append(arg)
            if arg == "--user":
                args.append("--slice=" + self.slice)
        settings = [k + "=" + self.environment[k] for k in CLIENT_VARIABLES if k in self.environment]
        return [*args, "--expand-environment=no", "/usr/bin/env", "-i", *settings, *command[-3:]]


def exercise(root, target, env, check):
    runtime = Path(env["XDG_RUNTIME_DIR"])
    socket = runtime / env["WAYLAND_DISPLAY"]
    if runtime != root / "runtime" or socket.parent != runtime or not socket.is_socket():
        raise RuntimeError("Expected the private test compositor")
    uid = os.geteuid()
    layout = SimpleNamespace(helper=Path(BUILD, "tools", "launcher.py").resolve(), path=lambda name: Path("/") / name)
    with GuardManager(env, layout) as manager:
        manager.target = target
        units = {"transport": manager.prefix + "idle.scope", "inhibitor": manager.prefix + "idle.service"}
        # Replace the reserved UID envelope and fixed unit names. The guard,
        # native helper, service lifetime and protocol remain real.
        with patch.object(idle, "user_prefix", return_value=[]), patch.dict(idle.UNITS, units):
            guard = idle.IdleGuard(manager, layout, {"uid": uid}, root, target)
            try:
                check(False)
                guard.acquire()
                start = time.monotonic_ns()
                guard.check()
                check(True)
                time.sleep(.15)
                guard.check()
                end = time.monotonic_ns()
                guard.release()
                check(False)
                processes = idle.audit(read_json(guard.path), target, uid, start, end)
                if any("/" + manager.slice + "/" not in p["cgroup"] for p in processes.values()):
                    raise RuntimeError("Inhibitor outside the private slice")
                return {"target": target, "backend": idle.BACKENDS[target], "accounted": sorted(processes),
                        "acquired": True, "released": True, "private": True, "physical_acceptance": False}
            except Exception:
                err = guard.path.with_suffix(".stderr")
                if err.exists():
                    print(err.read_text(errors="replace")[-600:], file=sys.stderr)
                raise
            finally:
                guard.close()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("target", choices=tuple(idle.BACKENDS))
    args = parser.parse_args()
    if os.geteuid() == 0 or not __debug__ or os.environ.get("VELA_SELFTEST_PRIVATE_BUS") != "1":
        parser.error("Use an unprivileged private selftest")
    with private_directory(prefix="vela-inhibit-", controller=True) as location, PrivateBus() as bus:
        root = Path(location)
        env = hermetic_environment({"PATH": "/usr/bin:/bin"}, str(root))
        env.update(DBUS_SESSION_BUS_ADDRESS=bus.address, QT_QPA_PLATFORM="wayland")
        with compositor(args.target, env, root) as (display, check):
            result = exercise(root, args.target, display, check)
    print(json.dumps(result, sort_keys=True))


if __name__ == "__main__":
    main()
