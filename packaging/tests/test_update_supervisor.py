#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Vela contributors
# SPDX-License-Identifier: GPL-3.0-or-later

"""Exercise real updater scripts against disposable scopes and fake installers."""

import fcntl
import hashlib
import select
import signal
import socket
import subprocess
import time
import unittest

import test_beta_update
import test_fedora_update
import test_ubuntu_update
import test_update


BUSCTL = r'''#!/usr/bin/env python3
import os, pathlib, sys
root = pathlib.Path(os.environ["XDG_RUNTIME_DIR"])
args = sys.argv[1:]
assert args[:2] == ["--user", "--timeout=2s"]
name = args[args.index("StartTransientUnit") + 2]
assert name.endswith(".scope")
index = args.index("PIDs")
worker, script = args[index+3:index+5]
assert os.getppid() not in (int(worker), int(script))
(root / "script").write_text(script)
if os.environ.get("TEST_NO_SCOPE"):
    sys.exit(1)
for pid in (worker, script):
    (root / pid).write_text("0::/" + name)
(root / name).mkdir()
(root / name / "cgroup.events").write_text("populated 0\n")
'''


def worker_live(path):
    with path.open("r+") as handle:
        try:
            fcntl.lockf(handle, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            return True
        return False


def transaction(case, root, script, args, *, terminal=True, orphan=False, cancel=False, lingering=False, no_scope=False):
    runtime = root / "runtime"
    runtime.mkdir(mode=0o700)
    env = case.env.copy()
    env.update(XDG_RUNTIME_DIR=str(runtime), WAYLAND_DISPLAY="wayland-update-test",
               XDG_CURRENT_DESKTOP="Vela:KDE", DBUS_SESSION_BUS_ADDRESS="unix:path=/nonexistent")
    tools = root / "bin"
    busctl = tools / "busctl"
    busctl.write_text(BUSCTL)
    busctl.chmod(0o755)
    helper = (test_update.ROOT / "packaging/vela-update-supervisor").read_text()
    helper = helper.replace('f"/proc/{pid}/cgroup"', f'f"{runtime}/{{pid}}"')
    helper = helper.replace('"/sys/fs/cgroup"', repr(str(runtime)))
    script.with_name("vela-update-supervisor").write_text(helper)

    # Real sudo must never be reached. Check the descriptor boundary before
    # forwarding to the test's own Arch, Fedora or Ubuntu installer stub.
    # The stubs dispatch on argv[0], so keep the original file name.
    (tools / "sudo").rename(runtime / "sudo")
    (tools / "sudo").write_text('''#!/bin/sh
set -eu
[ ! -e /proc/$$/fd/7 ]
for descriptor in /proc/$$/fd/*; do
    case "$(readlink "$descriptor")" in "$XDG_RUNTIME_DIR"/vela-update-*.lock) exit 1 ;; esac
done
[ -f "$XDG_RUNTIME_DIR/granted" ]
touch "$XDG_RUNTIME_DIR/installing"
if [ -n "${TEST_NO_SCOPE:-}" ]; then
    for attempt in $(seq 100); do
        if [ -f "$XDG_RUNTIME_DIR/finish" ]; then
            touch "$XDG_RUNTIME_DIR/cleaned"
            exit 0
        fi
        sleep .05
    done
    exit 1
fi
if [ -n "${TEST_ORPHAN:-}" ]; then
    (sleep 1; touch "$XDG_RUNTIME_DIR/cleaned") &
    kill -KILL "$(cat "$XDG_RUNTIME_DIR/script")"
    exit 0
fi
exec "$XDG_RUNTIME_DIR/sudo" "$@"
''')
    (tools / "sudo").chmod(0o755)
    if orphan:
        env["TEST_ORPHAN"] = "1"
    if no_scope:
        env["TEST_NO_SCOPE"] = "1"

    command = ["sh", str(script), *args]
    if not terminal:
        # Settings hands the invocation to a terminal via sh -c.
        command = ["sh", "-c", '"$@"; s=$?; exit "$s"', "sh", *command]
    with socket.socket(socket.AF_UNIX) as server:
        server.settimeout(8)
        server.bind(str(runtime / "vela-wayland-update-test.sock"))
        server.listen()
        check = subprocess.run([*command, "--check"], env=env, stdin=subprocess.DEVNULL,
                               capture_output=True, timeout=15)
        case.assertIn(check.returncode, (0, 1))
        case.assertFalse((runtime / "script").exists())
        case.assertFalse(list(runtime.glob("vela-update-*.lock")))
        case.assertFalse(select.select([server], [], [], 0)[0])
        with subprocess.Popen(command, env=env, stdin=subprocess.DEVNULL,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True) as proc:
            try:
                peer, _ = server.accept()
            except TimeoutError:
                case.fail(str(proc.communicate(timeout=5)))
            with peer:
                peer.settimeout(5)
                case.assertEqual(peer.recv(64), b"power-job 1\n")
                key = hashlib.sha256(env["WAYLAND_DISPLAY"].encode()).hexdigest()[:32]
                case.assertEqual(len(list(runtime.glob(f"vela-update-{key}-*.scope"))), 0 if no_scope else 1)
                lock = runtime / f"vela-update-{key}.lock"
                case.assertTrue(worker_live(lock))
                case.assertFalse((runtime / "installing").exists())
                peer.sendall(b"busy\n")
                case.assertEqual(peer.recv(64), b"power-job 1\n")
                case.assertFalse((runtime / "installing").exists())
                if cancel:
                    proc.terminate()
                    out, err = proc.communicate(timeout=5)
                    case.assertEqual(proc.returncode, 143, out + err)
                    case.assertFalse((runtime / "installing").exists())
                    case.assertFalse(worker_live(lock))
                    return
                if lingering:
                    events = next(runtime.glob("*.scope/cgroup.events"))
                    events.write_text("populated 1\n")
                (runtime / "granted").touch()
                peer.sendall(b"ok\n")
                if no_scope:
                    deadline = time.monotonic() + 8
                    while not (runtime / "installing").exists() and time.monotonic() < deadline:
                        time.sleep(0.01)
                    case.assertTrue((runtime / "installing").exists())
                    proc.kill()
                    case.assertEqual(peer.recv(64), b"")
                    case.assertTrue(worker_live(lock))
                    (runtime / "finish").touch()
                    out, err = proc.communicate(timeout=10)
                    case.assertEqual(proc.returncode, -signal.SIGKILL, out + err)
                    case.assertIn("could not verify", err)
                    case.assertTrue((runtime / "cleaned").exists())
                    case.assertFalse(worker_live(lock))
                    return
                if orphan:
                    deadline = time.monotonic() + 8
                    while not (runtime / "installing").exists() and proc.poll() is None and time.monotonic() < deadline:
                        time.sleep(0.01)
                    case.assertTrue((runtime / "installing").exists())
                    case.assertFalse(select.select([peer], [], [], 0.1)[0])
                    peer.close()
                    # A reconnect must not restart the interrupted script.
                    with server.accept()[0] as replacement:
                        replacement.settimeout(5)
                        case.assertEqual(replacement.recv(64), b"power-job 1\n")
                        replacement.sendall(b"ok\n")
                        case.assertEqual(replacement.recv(64), b"")
                        case.assertTrue((runtime / "cleaned").exists())
                else:
                    if lingering:
                        try:
                            deadline = time.monotonic() + 8
                            while not (runtime / "installing").exists() and time.monotonic() < deadline:
                                time.sleep(0.01)
                            case.assertTrue((runtime / "installing").exists())
                            case.assertFalse(select.select([peer], [], [], 1.0)[0])
                            case.assertIsNone(proc.poll())
                        finally:
                            events.write_text("populated 0\n")
                    case.assertEqual(peer.recv(64), b"")
                out, err = proc.communicate(timeout=10)
                case.assertEqual(proc.returncode, 128 + signal.SIGKILL if orphan else 0, out + err)
                case.assertTrue((runtime / "installing").exists())
                case.assertFalse(worker_live(lock))
                case.assertNotIn("could not verify", err)


class Arch(test_update.UpdateFixture):
    def test_worker_outlives_observer_without_scope(self):
        transaction(self, self.directory, self.update_script, ["--source", str(self.source), "--build"], no_scope=True)

    def test_cancel_before_authorization(self):
        transaction(self, self.directory, self.update_script, ["--source", str(self.source), "--build"], cancel=True)

    def test_scope_outlives_worker(self):
        transaction(self, self.directory, self.update_script, ["--source", str(self.source), "--build"], lingering=True)

    def test_descendant_outlives_script(self):
        transaction(self, self.directory, self.update_script, ["--source", str(self.source), "--build"], orphan=True)

    def test_settings_build(self):
        transaction(self, self.directory, self.update_script, ["--source", str(self.source), "--build"], terminal=False)


class Fedora(test_fedora_update.FedoraFixture):
    def test_elevation(self):
        transaction(self, self.directory, self.update_script, ["--source", str(self.source), "--build"])


class Ubuntu(test_ubuntu_update.UbuntuFixture):
    def test_elevation(self):
        transaction(self, self.directory, self.update_script, ["--source", str(self.source), "--build"])


class Beta(unittest.TestCase):
    def exercise(self, terminal):
        fixture = test_beta_update.BetaUpdateTests()
        self.addCleanup(fixture.doCleanups)
        fixture.setUp()
        fixture.env["TEST_SIGNED_MANIFEST"] = "1"
        transaction(fixture, fixture.root, fixture.script, ["--channel", "beta"], terminal=terminal)

    def test_terminal(self):
        self.exercise(True)

    def test_settings(self):
        self.exercise(False)
