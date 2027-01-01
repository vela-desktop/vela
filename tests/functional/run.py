#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Vela's functional tests, for ctest.

    run.py              every module (ctest runs each on its own, as
                        functional-<module>)
    run.py test_shell   only these modules
    run.py --sharpness  the bit-for-bit test of scripts/test-sharpness.sh
    run.py --sharpness --sync-file=0
                        the same with CPU synchronization (sharpness-cpu)

These suites require hardware Vulkan 1.4. Without a render node the runner
returns CTest's skip code 77. The separate lavapipe.py test covers software."""

import fnmatch
import os
import subprocess
import sys
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
SKIP = 77

sys.path.insert(0, HERE)
from harness import gpu_available, isolate_from_host # noqa: E402


def unittest_result_exit_code(result, strict=False):
    """CTest must not treat an internally skipped unittest suite as a GPU pass."""
    if strict and not result.testsRun:
        print("::error::No Python unittest cases executed", file=sys.stderr)
        return 1
    if strict and result.skipped:
        for case, reason in result.skipped:
            print(f"::error::Python unittest skipped: {case}: {reason}", file=sys.stderr)
        return 1
    return 0 if result.wasSuccessful() else 1


def sharpness_environment(environ, python, sync_file=None):
    """scripts/test-sharpness.sh's environment: this process's (isolated)
    one without a display, and VELA_SYNC_FILE only when asked for on the
    command line (sharpness-cpu's --sync-file=0). A variable of the host
    would never get this far: isolate_from_host() drops it, so the CPU
    variant can't lose its setting to that, nor the GPU one gain it."""
    env = {key: value for key, value in environ.items() if key not in ("WAYLAND_DISPLAY", "DISPLAY")}
    env["VELA_TEST_MARK"] = "menu"
    env["VELA_REQUIRE_GPU"] = "1"
    env["VELA_TEST_PYTHON"] = python
    env.pop("VELA_SYNC_FILE", None)
    if sync_file is not None:
        if sync_file not in ("0", "1"):
            raise ValueError(f"--sync-file must be 0 or 1, not {sync_file!r}")
        env["VELA_SYNC_FILE"] = sync_file
    return env


def _cases(suite):
    for test in suite:
        if isinstance(test, unittest.TestSuite):
            yield from _cases(test)
        else:
            yield test


def main():
    # Nothing of the machine running the tests, or of the session running
    # them, may reach the sessions under test (docs/testing.md).
    isolate_from_host()
    if not gpu_available():
        print("No GPU (/dev/dri/renderD*): functional tests skipped.")
        return SKIP
    if "--sharpness" in sys.argv:
        # Match the CTest-selected interpreter even if PATH resolves python3
        # to a different installation without NumPy or Pillow.
        if subprocess.run([sys.executable, "-c", "import numpy, PIL"], capture_output=True).returncode != 0:
            print(f"{sys.executable} needs numpy and Pillow: sharpness test skipped.")
            return SKIP
        sync_file = next((argument.split("=", 1)[1] for argument in sys.argv if argument.startswith("--sync-file=")),
                         None)
        env = sharpness_environment(os.environ, sys.executable, sync_file)
        return subprocess.run(["sh", "scripts/test-sharpness.sh"], cwd=ROOT, env=env).returncode
    modules = [argument for argument in sys.argv[1:] if not argument.startswith("-")]
    loader = unittest.defaultTestLoader
    if modules:
        suite = loader.loadTestsFromNames(modules)
    else:
        suite = loader.loadTestsFromNames(sorted(name[:-3] for name in os.listdir(HERE)
                                                 if name.startswith("test_") and name.endswith(".py")))
    # VELA_TEST_FILTER=snipping: only the tests with that in their ids, as
    # unittest's -k (the GPU workflows' test_filter), methods named on the
    # command line included.
    if pattern := os.environ.get("VELA_TEST_FILTER"):
        pattern = pattern if "*" in pattern else f"*{pattern}*"
        suite = unittest.TestSuite(test for test in _cases(suite) if fnmatch.fnmatchcase(test.id(), pattern))
    result = unittest.TextTestRunner(verbosity=2).run(suite)
    return unittest_result_exit_code(result, strict=os.environ.get("VELA_GPU_CI_STRICT") == "1")


if __name__ == "__main__":
    sys.exit(main())
