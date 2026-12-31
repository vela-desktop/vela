# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the compositor's shader rules without Qt, wlroots or a GPU."""

from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
MODULE = ROOT / "cmake/VelaShaders.cmake"


@unittest.skipUnless(shutil.which("cmake") and shutil.which("glslc"), "CMake and glslc required")
class ShaderBuild(unittest.TestCase):
    @unittest.skipUnless(shutil.which("ninja"), "Ninja required")
    def test_ninja(self):
        self.check_rebuilds("Ninja")

    @unittest.skipUnless(shutil.which("make"), "Make required")
    def test_make(self):
        self.check_rebuilds("Unix Makefiles")

    def check_rebuilds(self, generator):
        with tempfile.TemporaryDirectory() as tmp:
            src = Path(tmp) / "source tree"
            build = Path(tmp) / "build tree"
            shaders = src / "src/render/shaders"
            shutil.copytree(ROOT / "compositor/src/render/shaders", shaders)
            (src / "CMakeLists.txt").write_text(f"""
cmake_minimum_required(VERSION 3.22)
project(shaders NONE)
include("{MODULE.as_posix()}")
add_custom_target(compile ALL DEPENDS ${{VELA_SHADERS}})
""", encoding="utf-8")
            subprocess.run(["cmake", "-G", generator, "-S", src, "-B", build],
                           check=True, stdout=subprocess.PIPE, timeout=60)

            def compile_shaders():
                subprocess.run(["cmake", "--build", build, "--parallel", "4"],
                               check=True, stdout=subprocess.PIPE, timeout=60)
                return {path.name.removesuffix(".spv.inc"): path.stat().st_mtime_ns
                        for path in (build / "shaders").glob("*.spv.inc")}

            sources = {path.name: path.read_text(encoding="utf-8") for path in shaders.iterdir()
                       if path.suffix in (".vert", ".frag")}
            before = compile_shaders()
            self.assertEqual(before.keys(), sources.keys())
            self.assertEqual(compile_shaders(), before)
            edits = {"quad.vert": {"quad.vert"}}
            for header in sorted(shaders.glob("*.glsl")):
                edits[header.name] = {name for name, text in sources.items() if f'#include "{header.name}"' in text}
            for filename, expected in edits.items():
                (shaders / filename).touch()
                after = compile_shaders()
                self.assertEqual({name for name in sources if after[name] != before[name]}, expected, filename)
                self.assertEqual(compile_shaders(), after)
                before = after
