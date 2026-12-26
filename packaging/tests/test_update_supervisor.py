#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Vela contributors
# SPDX-License-Identifier: GPL-3.0-or-later

"""Exercise real updater scripts against disposable scopes and fake installers."""

import fcntl
import hashlib
import os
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
(root / "worker").write_text(worker)
if os.environ.get("TEST_NO_SCOPE"):
    sys.exit(1)
if os.environ.get("TEST_SCOPE_GROUP"):
    (root.parent / "proc-cgroup").write_text("0::/" + os.environ["TEST_SCOPE_GROUP"] + "\n")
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


def transaction(case, root, script, args, *, terminal=True, orphan=False, cancel=False, lingering=False,
                no_scope=False, lose_worker=False):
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
                    if lose_worker:
                        # The installer must also outlive both of its parents.
                        for name in ("worker", "script"):
                            with os.fdopen(os.pidfd_open(int((runtime / name).read_text())), "rb", buffering=0) as pid:
                                signal.pidfd_send_signal(pid.fileno(), signal.SIGKILL)
                                case.assertTrue(select.select([pid], [], [], 2)[0])
                            case.assertFalse(select.select([peer], [], [], 0.4)[0])
                            case.assertIsNone(proc.poll())
                    else:
                        proc.kill()
                        case.assertEqual(peer.recv(64), b"")
                    case.assertTrue(worker_live(lock))
                    (runtime / "finish").touch()
                    out, err = proc.communicate(timeout=10)
                    case.assertEqual(proc.returncode, 128 + signal.SIGKILL if lose_worker else -signal.SIGKILL, out + err)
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
    def test_worker_loss_without_scope_keeps_orphaned_installation_protected(self):
        transaction(self, self.directory, self.update_script, ["--source", str(self.source), "--build"],
                    no_scope=True, lose_worker=True)

    def test_detached_preflight_helper_does_not_extend_installation(self):
        self.detached_preflight_helper(cancel=False)

    def test_detached_preflight_helper_cannot_delay_cancellation(self):
        self.detached_preflight_helper(cancel=True)

    def detached_preflight_helper(self, *, cancel):
        git = self.directory / "bin/git"
        # Model a persistent Git transport that detached before the preview
        # ended. It can inherit the startup socket but never uses it.
        git.write_text(git.read_text().replace("url = None", r'''
if command[:1] == ["show"] and command[-1].endswith(":packaging/arch/PKGBUILD"):
    root = pathlib.Path(os.environ["XDG_RUNTIME_DIR"])
    if not (root / "preflight").exists():
        os.fstat(7)
        subprocess.Popen(["sh", "-c", """
            for attempt in $(seq 200); do
                [ -f release ] && break
                sleep .05
            done
            touch helper_done
        """], cwd=root, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL, start_new_session=True, pass_fds=(7,))
        (root / "preflight").touch()
url = None'''))
        runtime = self.directory / "runtime"
        try:
            transaction(self, self.directory, self.update_script, ["--source", str(self.source), "--build"],
                        cancel=cancel)
            self.assertTrue((runtime / "preflight").exists())
            self.assertFalse((runtime / "helper_done").exists())
        finally:
            (runtime / "release").touch()
            if (runtime / "preflight").exists():
                deadline = time.monotonic() + 2
                while not (runtime / "helper_done").exists() and time.monotonic() < deadline:
                    time.sleep(0.01)
                self.assertTrue((runtime / "helper_done").exists())

    def test_scope_keeps_launching_memory_limit(self):
        self.proc_cgroup.write_text("0::/launcher\n")
        group = self.cgroup_root / "launcher"
        group.mkdir()
        (group / "memory.max").write_text(f"{4 * 1024**3}\n")
        (group / "memory.current").write_text("0\n")
        self.env["TEST_SCOPE_GROUP"] = "unlimited"
        transaction(self, self.directory, self.update_script, ["--source", str(self.source), "--build"])
        self.assertEqual(self.calls("makepkg")[0]["cmake_jobs"], "2")

    def test_scope_can_lower_job_limit(self):
        self.env["TEST_SCOPE_GROUP"] = "small"
        group = self.cgroup_root / "small"
        group.mkdir()
        (group / "memory.max").write_text(f"{3 * 1024**3}\n")
        (group / "memory.current").write_text("0\n")
        transaction(self, self.directory, self.update_script, ["--source", str(self.source), "--build"])
        self.assertEqual(self.calls("makepkg")[0]["cmake_jobs"], "1")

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
