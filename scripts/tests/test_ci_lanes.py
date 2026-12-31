# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
import importlib.util
import io
import json
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path
import unittest
from unittest.mock import patch

spec = importlib.util.spec_from_file_location("lanes", Path(__file__).parents[1] / "ci-lanes.py")
m = importlib.util.module_from_spec(spec)
spec.loader.exec_module(m)


def test(name, command, labels=()):
    entry = {"name": name, "command": command, "properties": []}
    if labels:
        entry["properties"].append({"name": "LABELS", "value": list(labels)})
    return entry


class Lanes(unittest.TestCase):
    def setUp(self):
        self.root = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.root)
        self.source = self.root / "src"
        self.build = self.source / "build"
        self.build.mkdir(parents=True)
        (self.build / "CMakeCache.txt").write_text(f"CMAKE_HOME_DIRECTORY:INTERNAL={self.source}\n")
        self.lanes = m.Build(self.build)
        self.programs = {}
        self.lanes.needs_qt = lambda path, seen=None: self.programs.get(Path(path).name)

    def program(self, name, qt, directory=""):
        path = self.build / directory / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(b"\x7fELF")
        self.programs[name] = qt
        return str(path)

    def test_a_program_linked_to_qt_is_in_the_qt_lane(self):
        self.assertEqual(self.lanes.test_lane(test("t", [self.program("shell-test", True)])), "qt")

    def test_a_program_without_qt_is_native(self):
        self.assertEqual(self.lanes.test_lane(test("t", [self.program("compositor-test", False)])), "native")

    def test_wrapped_programs_count(self):
        wrapped = test("t", ["/usr/bin/dbus-run-session", "--", self.program("tray-test", True)])
        self.assertEqual(self.lanes.test_lane(wrapped), "qt")
        script = test("t", ["/usr/bin/python3", str(self.source / "fixture.py"), "--",
                            self.program("audio-test", False)])
        self.assertEqual(self.lanes.test_lane(script), "native")

    def test_memcheck_moves_whole_qt_programs_to_the_notifications_job(self):
        launcher = str(self.source / "scripts" / "qt-test-xdg.sh")
        qt = self.program("shell-test", True)
        taskbar = self.program("vela-taskbar-test", True, "shell")
        settings = self.program("vela-settings-test", True, "settings")
        views = self.program("vela-files-views-test", True, "explorer")
        tests = [
            test("shell", [launcher, qt]),
            test("files-views-tabs", [launcher, views, "-input", "tabs"]),
            test("fuzz-replay.notifications", [self.program("vela-fuzz-replay-notifications", True)]),
            test("shell-taskbar", [launcher, taskbar]),
            test("shell-clock-formats", [launcher, taskbar, "-input", "clock"]),
            test("controls", [launcher, self.program("vela-controls-test", True)]),
            test("settings-customshortcuts", [self.program("vela-customshortcuts-test", True, "settings")]),
            test("settings-controls", [launcher, settings]),
            test("settings-controls-no-effects", [launcher, settings]),
            test("shell-controls", [launcher, self.program("vela-shell-test", True, "shell")]),
            test("shell-searchresults", [self.program("vela-searchresults-test", True, "shell")]),
            test("fuzz-replay.themefile", [self.program("vela-fuzz-replay-themefile", True)]),
            test("gpu", [qt], ["gpu"]),
            test("wrapped", ["/usr/bin/dbus-run-session", "--", qt]),
            test("core", [self.program("core", False)]),
        ]

        def selected(lane, *options):
            with patch.object(m.Build, "tests", return_value=tests), patch.object(
                    m.Build, "needs_qt", staticmethod(self.lanes.needs_qt)), patch("sys.stdout", new_callable=io.StringIO) as out:
                self.assertEqual(m.main(["memcheck", str(self.build), "--lane", lane, *options]), 0)
                return out.getvalue().splitlines()

        moved = ["fuzz-replay.notifications", "shell-taskbar", "shell-clock-formats",
                 "controls", "settings-customshortcuts", "settings-controls",
                 "settings-controls-no-effects", "shell-controls", "shell-searchresults", "fuzz-replay.themefile"]
        self.assertEqual(selected("qt"), ["shell", "files-views-tabs", *moved])
        self.assertEqual(selected("qt", "--split"), ["shell", "files-views-tabs"])
        self.assertEqual(selected("qt", "--split", "--with-programs"),
                         [f"shell\t{qt}", f"files-views-tabs\t{views}"])
        self.assertEqual(selected("notifications", "--split"), moved)
        self.assertEqual(selected("native", "--split"), ["core"])

    def test_memcheck_targets_must_cover_the_full_build(self):
        program = self.program("core-test", False)
        with (self.build / "CMakeCache.txt").open("a") as cache:
            cache.write("CMAKE_BUILD_TYPE:STRING=Debug\n")
        manifest = self.build / "memcheck-targets-Debug.txt"
        with patch.object(self.lanes, "tests", return_value=[test("core", [program])]):
            manifest.write_text(f"qt {program}\n")
            self.assertEqual(self.lanes.check_memcheck_targets(), ["core: add core-test to vela-memcheck-native"])
            manifest.write_text(f"native {program}\n")
            self.assertEqual(self.lanes.check_memcheck_targets(), [])

    def test_partial_build_checks_discovery_wrappers_and_helpers(self):
        helper = self.build / "fixture"
        script = test("wrapped", ["/usr/bin/python3", str(helper)])
        launcher = test("launcher", [self.program("core", False)])
        launcher["properties"].append({"name": "ENVIRONMENT", "value": [f"LD_PRELOAD=/lib/asan.so:{helper}"]})
        tests = [test("missing", []), test("unit_NOT_BUILT", ["dummy"]), script, launcher]
        self.assertEqual(self.lanes.missing_cpu_inputs(tests), [
            "missing: CPU test executable was not built",
            "unit_NOT_BUILT: CPU test executable was not built",
            f"wrapped: missing CPU test input {helper}",
            f"launcher: missing CPU test input {helper}",
        ])
        helper.touch()
        self.assertEqual(self.lanes.missing_cpu_inputs([script, launcher]), [])

    def test_one_qt_program_is_enough(self):
        both = test("t", [self.program("daemon", False), self.program("client", True)])
        self.assertEqual(self.lanes.test_lane(both), "qt")

    def test_no_build_tree_program_is_a_script(self):
        self.assertEqual(self.lanes.test_lane(test("t", ["/usr/bin/python3", "check.py"])), "scripts")

    def test_programs_outside_the_build_tree_do_not_count(self):
        self.programs["sh"] = False
        self.assertEqual(self.lanes.test_lane(test("t", ["/bin/sh", "-c", "true"])), "scripts")

    def test_graphics_labels_win(self):
        program = self.program("functional", True)
        self.assertEqual(self.lanes.test_lane(test("t", [program], ["functional", "gpu"])), "gpu")
        self.assertEqual(self.lanes.test_lane(test("t", [program], ["rhi"])), "gpu")
        self.assertEqual(self.lanes.test_lane(test("t", ["/usr/bin/python3"], ["lavapipe"])), "gpu")

    def test_sources_only_checks_coverage_without_test_binaries(self):
        (self.build / "compile_commands.json").write_text(json.dumps([
            {"directory": str(self.build), "file": str(self.source / "a.c"), "command": "clang -c a.c"},
            {"directory": str(self.build), "file": str(self.source / "b.cpp"),
             "command": "clang++ -I/usr/include/qt6/QtCore -c b.cpp"},
        ]))
        tracked = [self.source / "a.c", self.source / "b.cpp"]
        with patch.object(m, "tracked_sources", return_value=tracked), patch.object(
                m.Build, "tests", side_effect=AssertionError("unexpected test discovery")):
            args = ["check", str(self.build), "--sources-only"]
            self.assertEqual(m.main(args), 0)
            tracked.append(self.source / "missing.cpp")
            with patch("sys.stderr", new_callable=io.StringIO) as errors:
                self.assertEqual(m.main(args), 1)
                self.assertIn("missing.cpp", errors.getvalue())

    def test_translation_units(self):
        def entry(file, command):
            return {"directory": str(self.build), "file": str(self.source / file), "command": command}

        qt = "clang++ -isystem /usr/include/qt6/QtCore -c"
        (self.build / "compile_commands.json").write_text(json.dumps([
            entry("compositor/src/a.c", "clang -c a.c"),
            entry("compositor/src/a.c", "clang -DTEST -c a.c"),
            entry("shell/src/b.cpp", qt + " b.cpp"),
            entry("compositor/src/color.c", qt + " color.c"),
            entry("compositor/src/color.c", "clang -c color.c"),
            entry("build/shell/vela-shell_autogen/mocs_compilation.cpp", qt + " m.cpp"),
            entry("shell/vela-shell_autogen/moc.cpp", qt + " m.cpp"),
            entry("shell/qml/Panel.qml", qt),
            {"directory": "/", "file": "/usr/src/other.c", "command": "clang -c other.c"},
        ]))
        lanes = self.lanes.source_lanes()
        files = {lane: [Path(e["file"]).relative_to(self.source).as_posix() for e in entries]
                 for lane, entries in lanes.items()}
        self.assertEqual(files["native"], ["compositor/src/a.c", "compositor/src/color.c"])
        self.assertEqual(files["qt"], ["shell/src/b.cpp", "compositor/src/color.c"])


class SanitizerRunner(unittest.TestCase):
    def test_runs_every_lane_and_propagates_each_failure(self):
        script = Path(__file__).parents[1] / "ci" / "sanitizer-tests.sh"
        with tempfile.TemporaryDirectory() as work:
            root = Path(work)
            ctest = root / "ctest"
            ctest.write_text("""#!/bin/sh
case "$*" in
    *lane-native.txt*) lane=native ;;
    *lane-qt.txt*) lane=qt ;;
    *lane-scripts.txt*) lane=scripts ;;
    *) exit 2 ;;
esac
echo "$*" > "$lane.args"
test "$lane" != "$FAIL_LANE"
""")
            ctest.chmod(0o700)
            for fail in ("native", "qt", "scripts", ""):
                with self.subTest(fail=fail):
                    build = root / (fail or "all-pass")
                    build.mkdir()
                    event = "pull_request" if fail else "workflow_dispatch"
                    env = dict(os.environ, PATH=work + os.pathsep + os.environ["PATH"],
                               FAIL_LANE=fail, GITHUB_EVENT_NAME=event)
                    result = subprocess.run(["bash", script, build], env=env, timeout=15)
                    self.assertEqual(result.returncode, int(bool(fail)))
                    for lane in ("native", "qt", "scripts"):
                        args = (build / f"{lane}.args").read_text()
                        self.assertIn(f"sanitizer-{lane}.xml", args)
                        if lane == "scripts":
                            self.assertIn("--test-dir ctest-scripts", args)
                            self.assertEqual("^packaging-update$" in args, bool(fail))


class Needed(unittest.TestCase):
    def test_reads_a_real_programs_libraries(self):
        names = m.needed(Path(os.path.realpath(sys.executable)))
        self.assertIsNotNone(names)
        self.assertTrue(any(name.startswith("libc.so") for name in names), names)

    def test_a_script_is_not_elf(self):
        self.assertIsNone(m.needed(Path(__file__)))

    def test_a_missing_file_is_not_elf(self):
        self.assertIsNone(m.needed(Path("/nonexistent/vela")))


if __name__ == "__main__":
    unittest.main()
