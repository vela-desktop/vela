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
    "FLATPAK_USER_DIR",
    "FLATPAK_SYSTEM_DIR",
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
    "XDG_RUNTIME_DIR",
]
data = {k: os.environ.get(k) for k in keys}
data["argv"] = sys.argv[2:]
if "check-xdg" in data["argv"]:
    import stat
    data["modes"] = {k: stat.S_IMODE(os.stat(data[k]).st_mode) for k in keys
                     if k == "HOME" or k.startswith("XDG_")}
    with open(os.path.join(data["XDG_STATE_HOME"], "first-run"), "x"):
        pass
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
        module: Path = MODULE,
    ) -> subprocess.CompletedProcess[str]:
        cmakelists = (
            "cmake_minimum_required(VERSION 3.22)\n"
            f"project(vela_qt_test_helper LANGUAGES {languages})\n"
            "enable_testing()\n"
            f'include("{module.as_posix()}")\n'
            + body
        )
        (self.src / "CMakeLists.txt").write_text(cmakelists, encoding="utf-8")
        cmake = shutil.which("cmake")
        assert cmake is not None
        if shutil.which("ninja"):
            generator = "Ninja"
        elif shutil.which("make"):
            generator = "Unix Makefiles"
        else:
            self.skipTest("ninja or make required")
        cmd = [cmake, "-G", generator, "-S", str(self.src), "-B", str(self.build)]
        if extra_args:
            cmd.extend(extra_args)
        return subprocess.run(cmd, capture_output=True, text=True, timeout=60)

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
            "VELA_TEST_PRIVATE_BUS": "stale",
            "XDG_RUNTIME_DIR": "/host/runtime",
            "QT_QPA_PLATFORM": "wayland",
            "QT_QPA_PLATFORMTHEME": "kde",
            "QT_WAYLAND_RECONNECT": "1",
            "PIPEWIRE_REMOTE": "pipewire-0",
            "FLATPAK_USER_DIR": "/host/user/flatpak",
            "FLATPAK_SYSTEM_DIR": "/host/system/flatpak",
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
        self.assertIsNone(observed["FLATPAK_USER_DIR"])
        self.assertIsNone(observed["FLATPAK_SYSTEM_DIR"])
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

    def test_isolate_xdg_is_fresh_short_and_private(self):
        names = ("qt/xdg", "qt_xdg")
        res = self.configure("".join(
            f'vela_add_qt_test(NAME "{name}" COMMAND "{sys.executable}" "{self.probe}" '
            f'"{self.root}/{i}.json" check-xdg ISOLATE_XDG)\n'
            for i, name in enumerate(names)
        ))
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        roots = set()
        for _ in range(2):
            run = self.run_ctest("^qt[/_]xdg$", {"TMPDIR": str(self.build)})
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            for i in range(len(names)):
                data = json.loads((self.root / f"{i}.json").read_text())
                root = Path(data["HOME"]).parent
                self.assertNotIn(root, roots)
                roots.add(root)
                self.assertFalse(root.exists())
                self.assertLess(len(os.fsencode(data["XDG_RUNTIME_DIR"])), 40)
                self.assertEqual(len(data["modes"]), 7)
                for key, mode in data["modes"].items():
                    self.assertEqual(Path(data[key]).parent, root)
                    self.assertEqual(mode, 0o700)

    def test_arguments_and_exit_status_survive_wrapping(self):
        wrapper = self.root / "fake-dbus.sh"
        wrapper.write_text('#!/bin/sh\nshift\nexec "$@"\n')
        wrapper.chmod(0o755)
        body = ""
        for i, options in enumerate(("", "PRIVATE_DBUS", "ISOLATE_XDG", "PRIVATE_DBUS ISOLATE_XDG")):
            body += (
                f'vela_add_qt_test(NAME args-{i} COMMAND "{sys.executable}" "{self.probe}" '
                f'"{self.root}/{i}.json" "" "one;two" "three four" "" {options})\n'
                f'vela_add_qt_test(NAME fail-{i} COMMAND "{sys.executable}" -c '
                f'"import sys; sys.exit(17)" {options})\n'
            )
        res = self.configure(body, [f"-DDBUS_RUN_SESSION_EXECUTABLE={wrapper}"])
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        run = self.run_ctest("^args-")
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        for i in range(4):
            with self.subTest(i=i):
                data = json.loads((self.root / f"{i}.json").read_text())
                self.assertEqual(data["argv"], ["", "one;two", "three four", ""])
                failure = self.run_ctest(f"^fail-{i}$")
                self.assertNotEqual(failure.returncode, 0, failure.stdout + failure.stderr)
                self.assertIn("Failed", failure.stdout)

    def test_xdg_rejects_unregistered_commands_and_arguments(self):
        marker = self.root / "ran.json"
        res = self.configure(
            f'vela_add_qt_test(NAME guarded COMMAND "{sys.executable}" "{self.probe}" '
            f'"{marker}" expected ISOLATE_XDG)\n'
        )
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        entry = self.ctest_json()["guarded"]
        cmd = entry["command"]
        props = {p["name"]: p["value"] for p in entry["properties"]}
        env = dict(os.environ, **dict(pair.split("=", 1) for pair in props["ENVIRONMENT"]))
        for case, command, context in (
            ("unregistered", cmd, {"PATH": os.defpath}),
            ("program", [cmd[0], "/bin/true", *cmd[2:]], env),
            ("changed", [*cmd[:-1], "unexpected"], env),
            ("extra", [*cmd, "--extra"], env),
            ("missing", cmd[:-1], env),
        ):
            with self.subTest(case=case):
                run = subprocess.run(command, cwd=self.build, env=context, timeout=10,
                                     capture_output=True, text=True)
                self.assertEqual(run.returncode, 2, run.stderr)
                self.assertFalse(marker.exists())

    def test_environment_modifications_and_xdg_overrides(self):
        out_file = self.root / "modified.json"
        res = self.configure(
            f'vela_add_qt_test(NAME modified COMMAND "{sys.executable}" "{self.probe}" "{out_file}" '
            'ISOLATE_XDG ENVIRONMENT "HOME=/custom" "VELA_TEST_THEME=one;two" '
            'ENVIRONMENT_MODIFICATION "QT_WAYLAND_RECONNECT=set:0" '
            '"XDG_DATA_HOME=set:/custom/data" "VELA_TEST_THEME=string_append:!")\n'
        )
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        run = self.run_ctest("^modified$")
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        data = json.loads(out_file.read_text())
        self.assertEqual(data["HOME"], "/custom")
        self.assertEqual(data["XDG_DATA_HOME"], "/custom/data")
        self.assertEqual(data["QT_WAYLAND_RECONNECT"], "0")
        self.assertEqual(data["VELA_TEST_THEME"], "one;two!")

    def test_private_dbus_fallback_and_require_skip(self):
        out_file = self.root / "dbus-fallback.json"
        res = self.configure(
            f'vela_add_qt_test(NAME qt-dbus-opt COMMAND "{sys.executable}" "{self.probe.as_posix()}" "{out_file.as_posix()}" PRIVATE_DBUS)\n'
            f'vela_add_qt_test(NAME qt-dbus-req COMMAND "{sys.executable}" "{self.probe.as_posix()}" "{out_file.as_posix()}" REQUIRE_PRIVATE_DBUS)\n',
            extra_args=["-DDBUS_RUN_SESSION_EXECUTABLE=OFF"],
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

    def test_symlinked_checkout_registers_the_launcher_memcheck_expects(self):
        checkout = self.root / "checkout"
        checkout.symlink_to(ROOT, target_is_directory=True)
        res = self.configure(
            'vela_add_qt_test(NAME qt-alias COMMAND "${CMAKE_COMMAND}" -E true ISOLATE_XDG)\n',
            module=checkout / "cmake/VelaQtTest.cmake",
        )
        self.assertEqual(res.returncode, 0, res.stdout + res.stderr)
        run = self.run_ctest("^qt-alias$")
        self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
        # Memcheck compares the registered command literally, before resolving the executable.
        launcher = self.ctest_json()["qt-alias"]["command"][0]
        self.assertEqual(launcher, str(ROOT / "scripts/qt-test-xdg.sh"))

    def test_memcheck_runs_inside_xdg_and_preserves_arguments(self):
        checker = ROOT / "scripts" / "valgrind-ctest.sh"
        fake = self.root / "valgrind"
        fake.write_text(
            f"#!{sys.executable}\n"
            "import json, os, sys\n"
            "print(json.dumps([os.environ['XDG_RUNTIME_DIR'], *sys.argv[1:]]))\n"
            "sys.exit(99)\n"
        )
        fake.chmod(0o755)
        env = dict(os.environ, PATH=f"{self.root}{os.pathsep}{os.environ['PATH']}",
                   XDG_RUNTIME_DIR="/host/runtime", VELA_TEST_XDG_KEEP="")
        opts = ["--log-file=/tmp/a file", "--tool=memcheck"]
        args = ["/build/qt-test", "--flag", "", "a;b"]
        env["VELA_TEST_XDG_ARGC"] = str(len(args))
        env.update({f"VELA_TEST_XDG_ARG_{i}": value for i, value in enumerate(args)})
        for isolated in (False, True):
            with self.subTest(isolated=isolated):
                launcher = [ROOT / "scripts" / "qt-test-xdg.sh"] if isolated else []
                run = subprocess.run([checker, *opts, *launcher, *args], env=env,
                                     capture_output=True, text=True, timeout=10)
                self.assertEqual(run.returncode, 99, run.stderr)
                runtime, *received = json.loads(run.stdout)
                self.assertEqual(received, opts + args)
                if isolated:
                    self.assertNotEqual(runtime, "/host/runtime")
                    self.assertFalse(Path(runtime).exists())
                else:
                    self.assertEqual(runtime, "/host/runtime")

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
