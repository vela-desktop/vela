# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Standalone regressions for cmake/VelaQtTest.cmake (no Qt dependencies needed)."""

from __future__ import annotations

import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
MODULE = ROOT / "cmake/VelaQtTest.cmake"

PROBE_SCRIPT = """\
import json, os, sys
out = sys.argv[1]
keys = [
    "QT_QPA_PLATFORM",
    "QT_QPA_PLATFORMTHEME",
    "QT_WAYLAND_RECONNECT",
    "PIPEWIRE_REMOTE",
    "DBUS_SESSION_BUS_ADDRESS",
    "DBUS_SYSTEM_BUS_ADDRESS",
    "VELA_TEST_PRIVATE_BUS",
    "VELA_TEST_THEME",
    "HOME",
    "XDG_CONFIG_HOME",
    "XDG_CACHE_HOME",
    "XDG_DATA_HOME",
    "XDG_STATE_HOME",
    "XDG_CONFIG_DIRS",
]
data = {k: os.environ.get(k) for k in keys}
data["argv"] = sys.argv[2:]
with open(out, "w", encoding="utf-8") as fh:
    json.dump(data, fh)
"""


class VelaQtTestCMakeTests(unittest.TestCase):
    def setUp(self):
        if not all(shutil.which(name) for name in ("cmake", "ctest")):
            self.skipTest("cmake and ctest are required")
        temp = tempfile.TemporaryDirectory(prefix="vela-qt-test-cmake-")
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.src = self.root / "src"
        self.build = self.root / "build"
        self.src.mkdir()
        self.probe = self.src / "probe.py"
        self.probe.write_text(PROBE_SCRIPT, encoding="utf-8")

    def configure(
        self,
        body: str,
        extra_args: list[str] | None = None,
        languages: str = "NONE",
        env: dict[str, str] | None = None,
    ) -> subprocess.CompletedProcess[str]:
        cmakelists = (
            "cmake_minimum_required(VERSION 3.22)\n"
            f"project(vela_qt_test_helper LANGUAGES {languages})\n"
            "enable_testing()\n"
            f'include("{MODULE.as_posix()}")\n'
            + body
        )
        (self.src / "CMakeLists.txt").write_text(cmakelists, encoding="utf-8")
        cmake = shutil.which("cmake")
        assert cmake is not None
        cmd = [cmake, "-S", str(self.src), "-B", str(self.build)]
        if extra_args:
            cmd.extend(extra_args)
        return subprocess.run(cmd, env=env, capture_output=True, text=True, timeout=60)

    def ctest_json(self) -> dict[str, dict]:
        out = subprocess.check_output(
            ["ctest", "--test-dir", str(self.build), "--show-only=json-v1"],
            text=True,
            timeout=30,
        )
        return {entry["name"]: entry for entry in json.loads(out)["tests"]}

    def run_ctest(self, pattern: str, host_env: dict[str, str] | None = None) -> subprocess.CompletedProcess[str]:
        env = dict(os.environ)
        env.update({
            "QT_QPA_PLATFORM": "wayland",
            "QT_QPA_PLATFORMTHEME": "kde",
            "QT_WAYLAND_RECONNECT": "1",
            "PIPEWIRE_REMOTE": "pipewire-0",
            "DBUS_SESSION_BUS_ADDRESS": "unix:path=/run/user/1000/bus",
            "DBUS_SYSTEM_BUS_ADDRESS": "unix:path=/run/dbus/system_bus_socket",
            "XDG_CONFIG_HOME": "/host/config",
            "XDG_CACHE_HOME": "/host/cache",
            "XDG_DATA_HOME": "/host/data",
            "XDG_STATE_HOME": "/host/state",
            "XDG_CONFIG_DIRS": "/home/user/.config/kdedefaults:/etc/xdg",
        })
        if host_env:
            env.update(host_env)
        return subprocess.run(
            ["ctest", "--test-dir", str(self.build), "-R", pattern, "--output-on-failure"],
            env=env,
            capture_output=True,
            text=True,
            timeout=60,
        )

    def test_defaults_isolate_from_host_desktop_session(self):
        out_file = self.root / "defaults.json"
        res = self.configure(
            f'vela_add_qt_test(NAME qt-default COMMAND "{sys.executable}" "{self.probe.as_posix()}" "{out_file.as_posix()}" --arg1)\n'
        )
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)

        run = self.run_ctest("^qt-default$")
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        observed = json.loads(out_file.read_text(encoding="utf-8"))
        self.assertEqual(observed["QT_QPA_PLATFORM"], "offscreen")
        self.assertEqual(observed["QT_QPA_PLATFORMTHEME"], "generic")
        self.assertIsNone(observed["QT_WAYLAND_RECONNECT"])
        self.assertEqual(observed["PIPEWIRE_REMOTE"], "vela-nonexistent")
        self.assertEqual(observed["DBUS_SESSION_BUS_ADDRESS"], "unix:path=/nonexistent")
        self.assertEqual(observed["DBUS_SYSTEM_BUS_ADDRESS"], "unix:path=/nonexistent")
        self.assertIsNone(observed["VELA_TEST_PRIVATE_BUS"])
        self.assertEqual(observed["argv"], ["--arg1"])

        props = {p["name"]: p["value"] for p in self.ctest_json()["qt-default"]["properties"]}
        self.assertEqual(props["TIMEOUT"], 60.0)

    def test_overrides_and_opt_outs(self):
        out_inherit = self.root / "inherit.json"
        out_override = self.root / "override.json"
        res = self.configure(
            f'vela_add_qt_test(NAME qt-inherit COMMAND "{sys.executable}" "{self.probe.as_posix()}" "{out_inherit.as_posix()}" '
            'INHERIT_PLATFORM KEEP_PIPEWIRE LABELS rhi unit SKIP_RETURN_CODE 77 TIMEOUT 90)\n'
            f'vela_add_qt_test(NAME qt-override COMMAND "{sys.executable}" "{self.probe.as_posix()}" "{out_override.as_posix()}" '
            'PLATFORM xcb ENVIRONMENT "QT_QPA_PLATFORMTHEME=" "VELA_TEST_THEME=expressive" "QT_WAYLAND_RECONNECT=0")\n'
        )
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)

        run = self.run_ctest("^qt-(inherit|override)$")
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)

        inherited = json.loads(out_inherit.read_text(encoding="utf-8"))
        self.assertEqual(inherited["QT_QPA_PLATFORM"], "wayland")
        self.assertEqual(inherited["QT_QPA_PLATFORMTHEME"], "generic")
        self.assertEqual(inherited["PIPEWIRE_REMOTE"], "pipewire-0")

        overridden = json.loads(out_override.read_text(encoding="utf-8"))
        self.assertEqual(overridden["QT_QPA_PLATFORM"], "xcb")
        self.assertEqual(overridden["QT_QPA_PLATFORMTHEME"], "")
        self.assertEqual(overridden["VELA_TEST_THEME"], "expressive")
        self.assertEqual(overridden["QT_WAYLAND_RECONNECT"], "0")

        tests = self.ctest_json()
        props = {p["name"]: p["value"] for p in tests["qt-inherit"]["properties"]}
        self.assertEqual(props["LABELS"], ["rhi", "unit"])
        self.assertEqual(props["SKIP_RETURN_CODE"], 77)
        self.assertEqual(props["TIMEOUT"], 90.0)

    def test_isolate_xdg_creates_private_directories(self):
        out_file = self.root / "xdg.json"
        res = self.configure(
            f'vela_add_qt_test(NAME qt-xdg COMMAND "{sys.executable}" "{self.probe.as_posix()}" "{out_file.as_posix()}" ISOLATE_XDG)\n'
        )
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)

        run = self.run_ctest("^qt-xdg$")
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        observed = json.loads(out_file.read_text(encoding="utf-8"))
        expected_root = str((self.build / "ctest-xdg" / "qt-xdg").resolve())
        for var, sub in (
            ("HOME", "home"),
            ("XDG_CONFIG_HOME", "config"),
            ("XDG_CACHE_HOME", "cache"),
            ("XDG_DATA_HOME", "data"),
            ("XDG_STATE_HOME", "state"),
            ("XDG_CONFIG_DIRS", "config-dirs"),
        ):
            self.assertEqual(Path(observed[var]).resolve(), Path(expected_root) / sub)
            self.assertTrue(Path(observed[var]).is_dir())

    def test_private_dbus_fallback_and_require_skip(self):
        out_file = self.root / "dbus-fallback.json"
        make_prog = shutil.which("make") or shutil.which("ninja")
        if not make_prog:
            self.skipTest("make or ninja required")
        ignore_dirs = {"/usr/bin", "/usr/sbin", "/bin", "/sbin", "/usr/local/bin", "/usr/local/sbin"}
        found = shutil.which("dbus-run-session")
        if found:
            ignore_dirs.add(str(Path(found).parent))
            ignore_dirs.add(str(Path(found).resolve().parent))
        env = dict(os.environ, PATH="")
        extra = [
            f"-DCMAKE_MAKE_PROGRAM={make_prog}",
            "-DCMAKE_IGNORE_PATH=" + ";".join(sorted(ignore_dirs)),
            "-DCMAKE_SYSTEM_IGNORE_PATH=" + ";".join(sorted(ignore_dirs)),
        ]
        if Path(make_prog).name == "ninja":
            extra.extend(["-G", "Ninja"])
        res = self.configure(
            f'vela_add_qt_test(NAME qt-dbus-opt COMMAND "{sys.executable}" "{self.probe.as_posix()}" "{out_file.as_posix()}" PRIVATE_DBUS)\n'
            f'vela_add_qt_test(NAME qt-dbus-req COMMAND "{sys.executable}" "{self.probe.as_posix()}" "{out_file.as_posix()}" REQUIRE_PRIVATE_DBUS)\n',
            extra_args=extra,
            env=env,
        )
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        tests = self.ctest_json()
        self.assertIn("qt-dbus-opt", tests)
        self.assertNotIn("qt-dbus-req", tests)

        run = self.run_ctest("^qt-dbus-opt$")
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        observed = json.loads(out_file.read_text(encoding="utf-8"))
        self.assertEqual(observed["DBUS_SESSION_BUS_ADDRESS"], "unix:path=/nonexistent")
        self.assertEqual(observed["DBUS_SYSTEM_BUS_ADDRESS"], "unix:path=/nonexistent")
        self.assertIsNone(observed["VELA_TEST_PRIVATE_BUS"])

    def test_private_dbus_wraps_command_with_fake_wrapper(self):
        wrapper = self.root / "fake-dbus-run-session.py"
        wrapper.write_text(
            f"#!{sys.executable}\n"
            "import os, subprocess, sys\n"
            "args = sys.argv[1:]\n"
            "if args and args[0] == '--': args = args[1:]\n"
            "env = dict(os.environ, DBUS_SESSION_BUS_ADDRESS='unix:path=/tmp/fake-private-bus')\n"
            "sys.exit(subprocess.call(args, env=env))\n",
            encoding="utf-8",
        )
        wrapper.chmod(0o755)
        out_file = self.root / "dbus-wrap.json"
        res = self.configure(
            f'vela_add_qt_test(NAME qt-dbus-wrap COMMAND "{sys.executable}" "{self.probe.as_posix()}" "{out_file.as_posix()}" REQUIRE_PRIVATE_DBUS)\n',
            extra_args=[f"-DDBUS_RUN_SESSION_EXECUTABLE={wrapper.as_posix()}"],
        )
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)

        run = self.run_ctest("^qt-dbus-wrap$")
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        observed = json.loads(out_file.read_text(encoding="utf-8"))
        self.assertEqual(observed["DBUS_SESSION_BUS_ADDRESS"], "unix:path=/tmp/fake-private-bus")
        self.assertEqual(observed["DBUS_SYSTEM_BUS_ADDRESS"], "unix:path=/nonexistent")
        self.assertEqual(observed["VELA_TEST_PRIVATE_BUS"], "1")

    def test_private_dbus_resolves_cmake_target_to_build_tree_path(self):
        if not shutil.which("cc"):
            self.skipTest("C compiler required")
        (self.src / "dummy.c").write_text("int main(void) { return 0; }\n", encoding="utf-8")
        wrapper = self.root / "fake-dbus.sh"
        wrapper.write_text("#!/bin/sh\nshift\nexec \"$@\"\n", encoding="utf-8")
        wrapper.chmod(0o755)
        res = self.configure(
            "add_executable(dummy-target dummy.c)\n"
            "vela_add_qt_test(NAME qt-target COMMAND dummy-target --flag REQUIRE_PRIVATE_DBUS)\n",
            extra_args=[f"-DDBUS_RUN_SESSION_EXECUTABLE={wrapper.as_posix()}"],
            languages="C",
        )
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        cmd = self.ctest_json()["qt-target"]["command"]
        self.assertEqual(cmd[0], wrapper.as_posix())
        self.assertEqual(cmd[1], "--")
        self.assertEqual(Path(cmd[2]).resolve(), (self.build / "dummy-target").resolve())
        self.assertEqual(cmd[3], "--flag")

    def test_environment_overrides_do_not_duplicate_keys(self):
        res = self.configure(
            f'vela_add_qt_test(NAME qt-dedup COMMAND "{sys.executable}" -c "pass" '
            'ENVIRONMENT "QT_QPA_PLATFORM=minimal" "QT_QPA_PLATFORMTHEME=custom" '
            '"PIPEWIRE_REMOTE=pw-custom" "DBUS_SESSION_BUS_ADDRESS=unix:path=/tmp/a" '
            '"DBUS_SYSTEM_BUS_ADDRESS=unix:path=/tmp/b")\n'
        )
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        props = {p["name"]: p["value"] for p in self.ctest_json()["qt-dedup"]["properties"]}
        keys = [entry.split("=", 1)[0] for entry in props["ENVIRONMENT"]]
        self.assertEqual(len(keys), len(set(keys)), props["ENVIRONMENT"])
        env_map = dict(entry.split("=", 1) for entry in props["ENVIRONMENT"])
        self.assertEqual(env_map["QT_QPA_PLATFORM"], "minimal")
        self.assertEqual(env_map["QT_QPA_PLATFORMTHEME"], "custom")
        self.assertEqual(env_map["PIPEWIRE_REMOTE"], "pw-custom")
        self.assertEqual(env_map["DBUS_SESSION_BUS_ADDRESS"], "unix:path=/tmp/a")
        self.assertEqual(env_map["DBUS_SYSTEM_BUS_ADDRESS"], "unix:path=/tmp/b")

    def test_invalid_arguments_fail_configuration(self):
        for name, snippet, expected in (
            ("missing-name", 'vela_add_qt_test(COMMAND true)\n', "NAME is required"),
            ("missing-cmd", 'vela_add_qt_test(NAME x)\n', "COMMAND is required"),
            ("both-platform", 'vela_add_qt_test(NAME x COMMAND true INHERIT_PLATFORM PLATFORM xcb)\n', "mutually exclusive"),
            ("both-dbus", 'vela_add_qt_test(NAME x COMMAND true PRIVATE_DBUS REQUIRE_PRIVATE_DBUS)\n', "mutually exclusive"),
            ("bad-env", 'vela_add_qt_test(NAME x COMMAND true ENVIRONMENT "NOEQUALS")\n', "invalid ENVIRONMENT entry"),
            ("bad-timeout", 'vela_add_qt_test(NAME x COMMAND true TIMEOUT 0)\n', "TIMEOUT must be a positive integer"),
        ):
            with self.subTest(name):
                shutil.rmtree(self.build, ignore_errors=True)
                res = self.configure(snippet)
                self.assertNotEqual(res.returncode, 0)
                normalized = " ".join((res.stdout + res.stderr).split())
                self.assertIn(expected, normalized)


if __name__ == "__main__":
    unittest.main()
