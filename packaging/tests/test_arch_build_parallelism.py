#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""The job count vela-update exports reaches a real makepkg and CMake build.

A MAKEFLAGS set in makepkg.conf replaces the environment's, so the updater
passes CMAKE_BUILD_PARALLEL_LEVEL as well (issue #401). These
tests run the real tools with a makepkg.conf that sets MAKEFLAGS, as CachyOS
does, and with one that leaves it unset, as stock Arch does. CI runs them in
the Arch package job with VELA_REQUIRE_MAKEPKG=1, where a skip is a failure.
"""

import os
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]
TARGETS = 4
# Long enough that jobs make starts together overlap even on a loaded runner.
JOB_SECONDS = 1.5


class PkgbuildJobs(unittest.TestCase):
    def test_pkgbuilds_leave_the_job_count_to_the_environment(self):
        """Standalone makepkg keeps the user's configuration, and the updater's
        CMAKE_BUILD_PARALLEL_LEVEL needs this plain cmake --build."""
        for name in ("PKGBUILD", "PKGBUILD.beta"):
            with self.subTest(name=name):
                text = (ROOT / "packaging/arch" / name).read_text()
                build = text.split("\nbuild() {\n", 1)[1].split("\n}\n", 1)[0]
                self.assertRegex(build, r"(?m)^\s*cmake --build build$")
                self.assertNotRegex(
                    build, r"--parallel|\s-j|MAKEFLAGS|CMAKE_BUILD_PARALLEL_LEVEL|CMAKE_GENERATOR")


class RealMakepkgJobs(unittest.TestCase):
    def setUp(self):
        missing = [tool for tool in ("makepkg", "cmake", "make") if not shutil.which(tool)]
        if not Path("/etc/makepkg.conf").is_file():
            missing.append("/etc/makepkg.conf")
        if os.geteuid() == 0:
            missing.append("an unprivileged user (makepkg refuses root)")
        if missing:
            message = "requires " + ", ".join(missing)
            if os.environ.get("VELA_REQUIRE_MAKEPKG") == "1":
                self.fail(message)
            self.skipTest(message)
        self.temp = tempfile.TemporaryDirectory(prefix="vela-makepkg-jobs-")
        self.addCleanup(self.temp.cleanup)
        self.directory = Path(self.temp.name)

    def build(self, makeflags, jobs):
        """Concurrent jobs observed when the updater exports `jobs` and
        makepkg.conf sets `makeflags` (None: left unset)."""
        work = self.directory / f"build-{makeflags}-{jobs}"
        running = work / "running"
        counts = work / "counts"
        project = work / "project"
        running.mkdir(parents=True)
        project.mkdir()
        probe = project / "probe.sh"
        probe.write_text(
            '#!/bin/sh\nset -eu\nmkdir "$1/$3"\n'
            f"sleep {JOB_SECONDS}\n"
            'ls "$1" | wc -l >> "$2"\nrmdir "$1/$3"\n')
        probe.chmod(0o755)
        (project / "CMakeLists.txt").write_text(
            "cmake_minimum_required(VERSION 3.16)\nproject(jobs NONE)\n"
            f"foreach(i RANGE 1 {TARGETS})\n"
            f'  add_custom_target(t${{i}} ALL COMMAND "{probe}" "{running}" "{counts}" ${{i}})\n'
            "endforeach()\n")
        # The configuration, as the real PKGBUILD's build() runs it.
        (work / "PKGBUILD").write_text(
            "pkgname=vela-jobs-probe\npkgver=1\npkgrel=1\narch=(any)\n"
            f'build() {{\n    cmake -B build -S "{project}" >/dev/null\n'
            "    cmake --build build\n}\n"
            "package() { :; }\n")
        config = re.sub(r"(?m)^\s*MAKEFLAGS=.*$", "",
                        Path("/etc/makepkg.conf").read_text())
        if makeflags is not None:
            config += f'\nMAKEFLAGS="{makeflags}"\n'
        (work / "makepkg.conf").write_text(config)
        env = {key: value for key, value in os.environ.items()
               if not key.startswith(("CMAKE_", "MAKE", "MFLAGS", "GNUMAKE"))}
        # What vela-update exports for an Arch build.
        env.update(CMAKE_BUILD_PARALLEL_LEVEL=str(jobs), MAKEFLAGS=f"-j{jobs}",
                   BUILDDIR=str(work / "makepkg"), PKGDEST=str(work / "packages"),
                   SRCDEST=str(work / "sources"))
        result = subprocess.run(
            ["makepkg", "--nodeps", "--noarchive", "--force",
             "--config", str(work / "makepkg.conf")],
            cwd=work, env=env, stdin=subprocess.DEVNULL, text=True,
            capture_output=True, timeout=120)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        observed = [int(line) for line in counts.read_text().split()]
        self.assertEqual(len(observed), TARGETS, observed)
        return max(observed)

    def test_explicit_jobs_win_over_makepkg_conf(self):
        # CachyOS: MAKEFLAGS="-j$(nproc)". --jobs 1 used to build in parallel.
        self.assertEqual(self.build(f"-j{TARGETS}", 1), 1)

    def test_unset_makepkg_conf_builds_in_parallel(self):
        # Stock Arch: no MAKEFLAGS. The updater's default used to build serially.
        self.assertEqual(self.build(None, 3), 3)


if __name__ == "__main__":
    unittest.main()
