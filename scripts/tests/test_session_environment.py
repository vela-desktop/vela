#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Session-owned Mesa selection must reach activation and be cleared on exit."""
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
HOOK = ROOT / "session" / "vela-session-env"


class SessionEnvironment(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        self.root = Path(self.directory.name)
        self.bin = self.root / "bin"
        self.bin.mkdir()
        self.log = self.root / "calls.jsonl"
        fake = '''#!/usr/bin/python3
import json, os, pathlib, sys
if sys.argv[0].endswith("/busctl"):
    print("b true" if "NameHasOwner" in sys.argv else "u 42")
    sys.exit(0)
if sys.argv[0].endswith("/readlink"):
    if sys.argv[1:] != ["/proc/42/exe"]:
        sys.exit(1)
    print("/usr/bin/ksecretd")
    sys.exit(0)
with open(os.environ["VELA_ENV_TEST_LOG"], "a") as log:
    log.write(json.dumps({"tool": pathlib.Path(sys.argv[0]).name, "args": sys.argv[1:],
                          "mesa": os.environ.get("MESA_LOADER_DRIVER_OVERRIDE")}) + "\\n")
if "is-active" in sys.argv:
    # Another desktop's graphical-session.target, never Vela's own target.
    if "vela-session.target" in sys.argv:
        sys.exit(1)
    sys.exit(0 if os.environ.get("VELA_ENV_TEST_ACTIVE") == "1" else 1)
if "cat" in sys.argv:
    sys.exit(1)
# The user manager's environment: the hook records what it imported and
# unsets on stop only what still holds that value.
manager = pathlib.Path(os.environ["VELA_ENV_TEST_LOG"]).with_name("manager.env")
values = dict(line.split("=", 1) for line in manager.read_text().splitlines()) if manager.exists() else {}
if pathlib.Path(sys.argv[0]).name == "systemctl":
    if "import-environment" in sys.argv:
        names = sys.argv[sys.argv.index("import-environment") + 1:]
        values.update({name: os.environ[name] for name in names if name in os.environ})
    elif "unset-environment" in sys.argv:
        for name in sys.argv[sys.argv.index("unset-environment") + 1:]:
            key, sep, expected = name.partition("=")
            if not sep or values.get(key) == expected:
                values.pop(key, None)
    elif "show-environment" in sys.argv:
        print("\\n".join(f"{name}={value}" for name, value in values.items()))
    manager.write_text("".join(f"{name}={value}\\n" for name, value in values.items()))
'''
        # Simulate an existing KWallet owner on first login. The real bus
        # and notification service must never participate in a Mesa test.
        for name in ("systemctl", "dbus-update-activation-environment", "busctl", "readlink"):
            path = self.bin / name
            path.write_text(fake)
            path.chmod(0o755)
        self.env = dict(os.environ, PATH=str(self.bin) + os.pathsep + os.defpath,
                        XDG_RUNTIME_DIR=str(self.root), WAYLAND_DISPLAY="wayland-test",
                        VELA_ENV_TEST_LOG=str(self.log), VELA_ENV_TEST_ACTIVE="0",
                        VELA_SECRET_CONFIGURED="1", VELA_SECRET_BACKEND="kwallet")
        # Nothing from the developer's own login reaches the hook's logind checks.
        for name in ("MESA_LOADER_DRIVER_OVERRIDE", "XDG_SESSION_ID", "VELA_LOGIN_ID"):
            self.env.pop(name, None)

    def run_hook(self, action):
        subprocess.run(["/bin/sh", str(HOOK), action], env=self.env, check=True, timeout=10,
                       capture_output=True, text=True)

    def calls(self):
        return [json.loads(line) for line in self.log.read_text().splitlines()]

    def test_venus_driver_reaches_activation_and_is_cleared(self):
        self.env["MESA_LOADER_DRIVER_OVERRIDE"] = "zink"
        self.run_hook("start")
        imports = [call for call in self.calls() if "import-environment" in call["args"]
                   or call["tool"] == "dbus-update-activation-environment"]
        self.assertEqual(len(imports), 2)
        systemd = next(call for call in imports if "import-environment" in call["args"])
        dbus = next(call for call in imports if call["tool"] == "dbus-update-activation-environment")
        self.assertIn("MESA_LOADER_DRIVER_OVERRIDE", systemd["args"])
        self.assertEqual(systemd["mesa"], "zink")
        self.assertNotIn("MESA_LOADER_DRIVER_OVERRIDE", dbus["args"])
        self.log.write_text("")
        self.run_hook("stop")
        calls = self.calls()
        self.assertTrue(any("unset-environment" in call["args"]
                            and "MESA_LOADER_DRIVER_OVERRIDE=zink" in call["args"] for call in calls))
        self.assertFalse(any(call["tool"] == "dbus-update-activation-environment" for call in calls))
        self.assertFalse((self.root / "vela-session-wayland-test").exists())

    def test_explicit_driver_override_stays_out_of_dbus(self):
        self.env["MESA_LOADER_DRIVER_OVERRIDE"] = "virgl"
        self.run_hook("start")
        imports = self.calls()
        systemd = next(call for call in imports if "import-environment" in call["args"])
        dbus = next(call for call in imports if call["tool"] == "dbus-update-activation-environment")
        self.assertIn("MESA_LOADER_DRIVER_OVERRIDE", systemd["args"])
        self.assertEqual(systemd["mesa"], "virgl")
        self.assertNotIn("MESA_LOADER_DRIVER_OVERRIDE", dbus["args"])
        self.run_hook("stop")
        self.assertFalse(any(call["tool"] == "dbus-update-activation-environment"
                             and "MESA_LOADER_DRIVER_OVERRIDE=" in call["args"] for call in self.calls()))

    def test_unspecified_driver_is_not_imported(self):
        self.run_hook("start")
        imports = [call for call in self.calls() if "import-environment" in call["args"]
                   or call["tool"] == "dbus-update-activation-environment"]
        self.assertEqual(len(imports), 2)
        for call in imports:
            self.assertNotIn("MESA_LOADER_DRIVER_OVERRIDE", call["args"])

    def test_another_desktop_is_left_alone(self):
        self.env.update(MESA_LOADER_DRIVER_OVERRIDE="zink", VELA_ENV_TEST_ACTIVE="1")
        self.run_hook("start")
        self.run_hook("stop")
        calls = self.calls()
        self.assertTrue(calls)
        self.assertTrue(all("is-active" in call["args"] for call in calls))
        self.assertFalse((self.root / "vela-session-wayland-test").exists())


if __name__ == "__main__":
    unittest.main()
