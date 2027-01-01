# SPDX-FileCopyrightText: 2026 Vela contributors
# SPDX-License-Identifier: GPL-3.0-or-later

"""Opt-in VM test with real oo7, libsecret and secret-tool on a throwaway bus.

Only systemd's GetUnit/MainPID pair is simulated. The guest login test in
docs/secrets.md covers the real unit, the graphical prompt and logout.
"""

import argparse
import fcntl
import json
import os
import subprocess
import tempfile
import threading
import time
import unittest
from pathlib import Path

import dbus.mainloop.glib
import dbus.service
from gi.repository import GLib

SERVICE = "org.freedesktop.secrets"
ROOT = "/org/freedesktop/secrets"
LOGIN = ROOT + "/collection/login"
MANAGER = "org.freedesktop.systemd1"

BUS_CONFIG = """<busconfig>
  <type>session</type><listen>unix:path={}/bus</listen><auth>EXTERNAL</auth>
  <policy context="default">
    <allow send_destination="*"/><allow receive_sender="*"/>
    <allow own="org.freedesktop.secrets"/><allow own="org.freedesktop.systemd1"/>
  </policy>
</busconfig>"""

# The second item deliberately has no application identity. It must not
# shadow the first one just because both carry the generic schema.
SOURCE = """[keyring]
display-name=Test store

[1]
display-name=CLI sample
secret=example-plain-value

[1:attribute0]
name=service
type=string
value=example.invalid

[1:attribute1]
name=username
type=string
value=demo

[2]
display-name=Anonymous
secret=example-note

[3]
display-name=Missing value
secret=

[3:attribute0]
name=service
type=string
value=empty.invalid
"""


class Unit(dbus.service.Object):
    pid = 0
    checks_left = None

    @dbus.service.method(MANAGER + ".Manager", in_signature="s", out_signature="o")
    def GetUnit(self, name):
        if name != "vela-secrets.service":
            raise dbus.DBusException("Unexpected unit")
        return "/org/freedesktop/systemd1"

    @dbus.service.method("org.freedesktop.DBus.Properties", in_signature="ss", out_signature="v")
    def Get(self, interface, name):
        if interface != MANAGER + ".Service" or name != "MainPID":
            raise dbus.DBusException("Unexpected property")
        if self.checks_left is not None:
            if self.checks_left == 0:
                return dbus.UInt32(0)
            self.checks_left -= 1
        return dbus.UInt32(self.pid)


def stop(process):
    if process.poll() is None:
        process.terminate()
        try:
            process.wait(timeout=3)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()


class Smoke(unittest.TestCase):
    def setUp(self):
        # Pass an allowlist to every child and connect explicitly. There
        # are no activation directories or inherited desktop sockets here.
        temp = self.enterContext(tempfile.TemporaryDirectory(dir="/dev/shm", prefix="vela-test-"))
        self.home = Path(temp)
        self.env = {
            "PATH": "/usr/bin:/bin", "LANG": "C.UTF-8", "HOME": temp, "XDG_RUNTIME_DIR": temp,
            "XDG_DATA_HOME": temp + "/data", "XDG_CONFIG_HOME": temp + "/config",
            "XDG_STATE_HOME": temp + "/state", "XDG_CACHE_HOME": temp + "/cache",
            "DBUS_SYSTEM_BUS_ADDRESS": "unix:path=/nonexistent",
            "DBUS_SESSION_BUS_ADDRESS": "unix:path=" + temp + "/bus",
            "OO7_PAM_SOCKET": temp + "/pam", "VELA_SECRET_BACKEND": "oo7",
        }
        cfg = self.home / "dbus.conf"
        cfg.write_text(BUS_CONFIG.format(temp))
        self.start(["dbus-daemon", "--nofork", "--config-file=" + str(cfg)])
        self.until(lambda: (self.home / "bus").exists())
        self.bus = dbus.bus.BusConnection(self.env["DBUS_SESSION_BUS_ADDRESS"])
        self.addCleanup(self.bus.close)
        self.bus.request_name(MANAGER)
        self.addCleanup(self.bus.release_name, MANAGER)
        self.unit = Unit(self.bus, "/org/freedesktop/systemd1")
        self.addCleanup(self.unit.remove_from_connection)
        loop = GLib.MainLoop()
        thread = threading.Thread(target=loop.run, daemon=True)
        thread.start()
        self.addCleanup(thread.join, 2)
        self.addCleanup(loop.quit)
        self.launch()

    def start(self, command, **environment):
        process = self.enterContext(subprocess.Popen(
            command, env=self.env | environment, cwd=self.home, stdin=subprocess.PIPE,
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        ))
        self.addCleanup(stop, process)
        return process

    def until(self, condition):
        end = time.monotonic() + 6
        while not condition():
            if time.monotonic() >= end:
                self.fail("Fixture timed out")
            time.sleep(0.025)

    def launch(self):
        self.daemon = self.start([args.daemon, "--login"], XDG_DATA_HOME=str(self.home / "store"))
        self.daemon.stdin.write(b"vm-fixture-only")
        self.daemon.stdin.close()
        self.unit.pid = self.daemon.pid
        self.until(lambda: self.bus.name_has_owner(SERVICE))
        self.owner = str(self.bus.get_name_owner(SERVICE))

    def worker(self, action="list", password=b"", owner=None, cancel_after_write=False, **fields):
        env = self.env | {"SECRET_SERVICE_BUS_NAME": owner or self.owner}
        header = json.dumps(dict(action=action, size=len(password), **fields)).encode()
        # A long list can fill a pipe before the worker exits. The test's
        # private tmpfs lets us wait with stdin open and read the full reply.
        with tempfile.TemporaryFile(dir=self.home) as output, subprocess.Popen(
            [args.manager, "--worker"], env=env, cwd=self.home,
            stdin=subprocess.PIPE, stdout=output, stderr=subprocess.DEVNULL,
        ) as child:
            try:
                # The worker treats EOF as cancellation. Keep stdin open.
                child.stdin.write(header + b"\n" + password)
                child.stdin.flush()
                if cancel_after_write:
                    collection = self.bus.get_object(self.owner, LOGIN, introspect=False)
                    props = dbus.Interface(collection, dbus.PROPERTIES_IFACE)
                    self.until(lambda: props.Get("org.freedesktop.Secret.Collection", "Items"))
                    child.stdin.close()
                self.assertEqual(child.wait(timeout=60 if action == "import" else 10), 0)
                output.seek(0)
                data = output.read()
                if password and password in data:
                    self.fail("Password in worker output")
                return json.loads(data)
            finally:
                stop(child)

    def cli(self, *command, value=None):
        return subprocess.run(["secret-tool", *command], input=value, capture_output=True,
                              env=self.env, cwd=self.home, check=True, timeout=5).stdout

    def test_writer_contention(self):
        lock = self.home / "vela-secrets.lock"
        with lock.open("w") as other:
            fcntl.flock(other, fcntl.LOCK_EX | fcntl.LOCK_NB)
            self.assertEqual(self.worker("add", b"fixture", label="Contended"), {})
            # Long imports take the writer lock but must not block a list.
            self.assertEqual(self.worker()["entries"], [])
            fcntl.lockf(other, fcntl.LOCK_EX | fcntl.LOCK_NB)
            self.assertEqual(self.worker(), {"result": "busy"})
        self.assertEqual(self.worker("add", b"fixture", label="Retry")["result"], "ok")

    def test_snapshot_generation(self):
        other = self.worker("add", b"first-sample", label="Other")["entries"][0]
        # Fit the creation and a write into oo7's same timestamp tick.
        time.sleep(1 - time.time() % 1)
        original = self.worker("add", b"initial-value", label="Example")["entries"][0]
        first = self.worker("update", b"first-change", id=original["id"])
        self.assertEqual(first["result"], "ok")
        current = first["entries"][0]
        self.assertNotEqual(current["id"], original["id"])
        self.assertEqual(current["path"], original["path"])
        proxy = self.bus.get_object(self.owner, current["path"], introspect=False)
        props = dbus.Interface(proxy, dbus.PROPERTIES_IFACE)
        info = props.GetAll("org.freedesktop.Secret.Item")
        self.assertEqual(info["Created"], info["Modified"])
        self.assertEqual(first["entries"][1], other)
        self.assertEqual(self.worker("update", b"obsolete-value", id=original["id"])["result"], "stale")
        self.assertEqual(self.worker("remove", id=original["id"])["result"], "stale")
        self.assertEqual(self.cli("lookup", "service", "Example"), b"first-change")
        self.assertEqual(self.worker("update", b"next-change", id=current["id"])["result"], "ok")
        self.assertEqual(self.worker("remove", id=other["id"])["result"], "ok")
        revisions = self.home / "vela-secrets.revisions"
        self.assertEqual(revisions.stat().st_mode & 0o777, 0o600)
        self.assertNotIn(b"next-change", revisions.read_bytes())
        self.assertNotIn(b"Example", revisions.read_bytes())

    def test_unavailable_generation(self):
        item = self.worker("add", b"initial-value", label="Example")["entries"][0]
        revisions = self.home / "vela-secrets.revisions"
        target = self.home / "unrelated"
        target.write_bytes(b"{}")
        revisions.symlink_to(target)
        self.assertEqual(self.worker("update", b"rejected-change", id=item["id"]), {})
        self.assertEqual(target.read_bytes(), b"{}")
        revisions.unlink()
        revisions.write_bytes(b"{")
        self.assertEqual(self.worker("remove", id=item["id"]), {})
        self.assertEqual(self.cli("lookup", "service", "Example"), b"initial-value")
        self.assertEqual(self.worker("lock")["state"], "locked")

    def test_identical_summaries(self):
        for profile in ["work", "personal"]:
            self.cli("store", "--label=App", "service", "example.invalid", "username", "demo",
                     "profile", profile, value=b"sample-" + profile.encode())
        entries = self.worker()["entries"]
        self.assertEqual(len(entries), 2)
        for entry in entries:
            self.assertEqual(self.worker("remove", id=entry["id"])["result"], "ambiguous")
        self.assertEqual(self.worker()["entries"], entries)
        for profile in ["work", "personal"]:
            self.assertEqual(self.cli("lookup", "profile", profile), b"sample-" + profile.encode())

    def test_placeholder_summary(self):
        for profile, label in [("work", ""), ("personal", "Unnamed credential")]:
            self.cli("store", "--label=" + label, "service", "example.invalid", "username", "demo",
                     "profile", profile, value=b"sample-" + profile.encode())
        entries = self.worker()["entries"]
        self.assertEqual({e["label"] for e in entries}, {"", "Unnamed credential"})
        for entry in entries:
            self.assertEqual(self.worker("remove", id=entry["id"])["result"], "ambiguous")

    def test_import_ambiguity(self):
        source = self.home / "data/keyrings/exercise.keyring"
        source.parent.mkdir(parents=True, exist_ok=True)
        for browser in (False, True):
            for reverse in (False, True):
                with self.subTest(browser=browser, reverse=reverse):
                    labels = ["B", "A"] if reverse else ["A", "B"]
                    text = "[keyring]\ndisplay-name=Trial\n\n"
                    for index, tag in enumerate([*labels, "Independent"], 1):
                        attrs = {"profile": tag}
                        if browser:
                            attrs["xdg:schema"] = "chrome_libsecret_os_crypt_password_v2"
                            attrs["application"] = "brave" if index == 3 else "chromium"
                        else:
                            attrs["service"] = "trial.invalid"
                            attrs["username"] = "independent" if index == 3 else "demo"
                        text += f"[{index}]\ndisplay-name={tag}\nsecret=synthetic-{tag}\n\n"
                        for n, (key, value) in enumerate(attrs.items()):
                            text += f"[{index}:attribute{n}]\nname={key}\ntype=string\nvalue={value}\n\n"
                    source.write_text(text)
                    selected = self.worker()["sources"][0]["id"]
                    reply = self.worker("import", id=selected)
                    self.assertEqual(reply["result"], "imported")
                    self.assertEqual((reply["copied"], reply["skipped"], reply["failed"]), (1, 2, 0))
                    self.assertEqual([e["label"] for e in reply["entries"]], ["Independent"])
                    self.assertEqual(source.read_text(), text)
                    self.assertEqual(self.worker("remove", id=reply["entries"][0]["id"])["entries"], [])

    def test_cancel_before_write(self):
        child = self.start([args.manager, "--worker"], SECRET_SERVICE_BUS_NAME=self.owner)
        child.stdin.write(b'{"action":"add","size":8,"label":"Abandoned"}\npartial')
        child.stdin.close()
        self.assertNotEqual(child.wait(timeout=5), 0)
        self.assertEqual(self.worker()["entries"], [])

    def test_cancel_during_import(self):
        source = self.home / "data/keyrings/batch.keyring"
        source.parent.mkdir(parents=True, exist_ok=True)
        total = 128
        original = "[keyring]\ndisplay-name=Batch\n\n" + "".join(
            f"[{i}]\ndisplay-name=CLI {i}\nsecret=fixture-{i}\n\n"
            f"[{i}:attribute0]\nname=service\ntype=string\nvalue=test.invalid\n\n"
            f"[{i}:attribute1]\nname=username\ntype=string\nvalue=demo-{i}\n\n"
            for i in range(1, total + 1)
        )
        source.write_text(original)
        selected = self.worker()["sources"][0]["id"]
        partial = self.worker("import", id=selected, cancel_after_write=True)
        self.assertEqual(partial["result"], "interrupted")
        # The daemon can commit a creation before libsecret receives its
        # reply. All inputs are valid. No in-flight item is a known failure.
        self.assertEqual(partial["failed"], 0)
        resumed = self.worker("import", id=selected)
        self.assertEqual(resumed["result"], "imported")
        self.assertGreaterEqual(resumed["skipped"], max(1, partial["copied"]))
        self.assertLessEqual(resumed["skipped"], partial["copied"] + 1)
        self.assertLess(resumed["skipped"], total)
        self.assertEqual(resumed["copied"] + resumed["skipped"], total)
        self.assertEqual(resumed["failed"], 0)
        self.assertEqual(len({entry["account"] for entry in resumed["entries"]}), total)
        self.assertEqual(len(resumed["entries"]), total)
        self.assertEqual(source.read_text(), original)
        self.assertEqual(list(self.home.glob("vela-import-*")), [])

    def test_missing_snapshot(self):
        source = self.home / "data/keyrings/unavailable.keyring"
        source.parent.mkdir(parents=True, exist_ok=True)
        source.write_text(SOURCE)
        selected = self.worker()["sources"][0]["id"]
        # Allow the initial verification and the one under the writer lock.
        # Fail the check before listing the store after a confirmed write.
        self.unit.checks_left = 2
        self.assertEqual(self.worker("add", b"fixture", label="App"), {"result": "ok"})
        self.unit.checks_left = 2
        reply = self.worker("import", id=selected)
        self.assertEqual(reply, {"result": "imported", "copied": 1, "failed": 2, "skipped": 0})
        self.unit.checks_left = None
        self.assertEqual(len(self.worker()["entries"]), 2)

    def test_roundtrip(self):
        self.assertEqual(self.worker()["state"], "ready")
        self.unit.pid = 0
        self.assertEqual(self.worker(), {})
        self.unit.pid = self.daemon.pid
        self.assertEqual(self.worker(owner=":0.999999"), {})
        service = dbus.Interface(self.bus.get_object(self.owner, ROOT), "org.freedesktop.Secret.Service")
        service.SetAlias("default", dbus.ObjectPath(ROOT + "/collection/session"))
        self.assertEqual(self.worker("add", b"temporary", label="Wrong destination"), {})
        service.SetAlias("default", dbus.ObjectPath(LOGIN))

        item = self.worker("add", b"synthetic-initial", label="App", account="Example")["entries"][0]
        self.assertEqual(self.worker("add", b"collision", label="App", account="Example")["result"], "duplicate")
        self.assertEqual(self.worker("update", b"synthetic-change", id=item["id"])["result"], "ok")

        source = self.home / "data/keyrings/test.keyring"
        source.parent.mkdir(parents=True, exist_ok=True)
        source.write_text(SOURCE)
        selected = self.worker()["sources"][0]["id"]
        for copied, skipped in [(1, 0), (0, 1)]:
            reply = self.worker("import", id=selected)
            self.assertEqual(reply["result"], "imported")
            self.assertEqual((reply["copied"], reply["skipped"], reply["failed"]), (copied, skipped, 2))
        self.assertEqual(source.read_text(), SOURCE)
        self.assertEqual(list(source.parent.iterdir()), [source])
        self.assertEqual(list(self.home.glob("vela-import-*")), [])
        self.assertEqual(self.cli("lookup", "service", "example.invalid", "username", "demo"), b"example-plain-value")

        self.cli("store", "--label=First", "probe", "shared", value=b"one")
        self.cli("store", "--label=Second", "probe", "shared", "user", "two", value=b"two")
        ids = {e["label"]: e["id"] for e in self.worker()["entries"]}
        self.assertEqual(self.worker("remove", id=ids["First"])["result"], "ambiguous")
        self.assertEqual(self.worker("remove", id=ids["Second"])["result"], "ok")
        previous = self.owner
        stop(self.daemon)
        self.until(lambda: not self.bus.name_has_owner(SERVICE))
        self.launch()
        self.assertNotEqual(previous, self.owner)
        self.assertEqual(self.worker("remove", owner=previous, id=ids["App"]), {})
        self.assertEqual(self.worker("remove", id=ids["App"])["result"], "stale")
        self.assertEqual(self.cli("lookup", "service", "App", "username", "Example"), b"synthetic-change")
        self.assertEqual(self.cli("lookup", "probe", "shared"), b"one")
        self.assertEqual(self.worker("lock")["state"], "locked")
        self.assertNotIn("entries", self.worker())


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("manager", type=lambda p: Path(p).resolve(strict=True))
    parser.add_argument("--daemon", default="/usr/libexec/oo7-daemon")
    args = parser.parse_args()
    dbus.mainloop.glib.DBusGMainLoop(set_as_default=True)
    os.umask(0o077)
    unittest.main(argv=["oo7_smoke"])
