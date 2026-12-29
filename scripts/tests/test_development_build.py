# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check the development options in a small project without Qt or GoogleTest."""

import json
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile
import unittest

MODULE = Path(__file__).resolve().parents[2] / "cmake/VelaDevelopment.cmake"


@unittest.skipUnless(all(shutil.which(tool) for tool in ("cmake", "ninja", "cc", "c++")),
                     "CMake, Ninja and both compilers required")
class DevelopmentBuild(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.build = self.root / "build"
        (self.root / "CMakeLists.txt").write_text(f"""
cmake_minimum_required(VERSION 3.22)
project(probe LANGUAGES C CXX)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
include("{MODULE.as_posix()}")
add_subdirectory(component)
if(VELA_FAST_TESTS)
    vela_fast_test_sources("${{PROJECT_SOURCE_DIR}}")
endif()
""", encoding="utf-8")
        component = self.root / "component"
        (component / "tests").mkdir(parents=True)
        for name in ("model.cpp", "tests/main.cpp", "tests/helper.c"):
            (component / name).write_text("int main() { return 0; }\n", encoding="utf-8")
        (component / "CMakeLists.txt").write_text("""
add_library(Qt6::Test INTERFACE IMPORTED)
add_executable(vela-probe-test tests/main.cpp tests/helper.c model.cpp)
target_link_libraries(vela-probe-test PRIVATE Qt6::Test)
add_executable(consumer tests/main.cpp)
add_executable(vela-plain-test tests/main.cpp)
""", encoding="utf-8")

    def configure(self, *args):
        subprocess.run(["cmake", "-G", "Ninja", "-S", self.root, "-B", self.build,
                        "-DCMAKE_BUILD_TYPE=RelWithDebInfo", *args], check=True,
                       stdout=subprocess.PIPE, timeout=60)
        return [shlex.split(row["command"]) for row in
                json.loads((self.build / "compile_commands.json").read_text(encoding="utf-8"))]

    def test_only_the_test_copy_changes(self):
        baseline = self.configure()
        fast = self.configure("-DVELA_FAST_TESTS=ON")
        changed = [cmd for old, cmd in zip(baseline, fast, strict=True) if old != cmd]
        self.assertEqual(len(changed), 1)
        self.assertIn("-Og", changed[0])
        self.assertIn("-g1", changed[0])
        self.assertTrue(any("vela-probe-test.dir/tests/main.cpp" in arg for arg in changed[0]))
        self.assertEqual(baseline, self.configure("-DVELA_FAST_TESTS=OFF"))
        debug = self.configure("-DCMAKE_BUILD_TYPE=Debug")
        self.assertEqual(debug, self.configure("-DCMAKE_BUILD_TYPE=Debug", "-DVELA_FAST_TESTS=ON"))

    def test_local_tools_respect_explicit_choices(self):
        self.configure("-DVELA_DEV_TOOLS=ON", "-DCMAKE_CXX_COMPILER_LAUNCHER=custom-launcher",
                       "-DCMAKE_EXE_LINKER_FLAGS_RELWITHDEBINFO=-fuse-ld=bfd")
        commands = subprocess.check_output(["ninja", "-C", self.build, "-t", "commands"], text=True)
        self.assertIn("custom-launcher", commands)
        self.assertIn("-fuse-ld=bfd", commands)
        self.assertNotIn("--threads=2", commands)
