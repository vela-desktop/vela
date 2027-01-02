# SPDX-FileCopyrightText: 2026 Vela contributors
# SPDX-License-Identifier: GPL-3.0-or-later

import os
from pathlib import Path
import subprocess
import sys
import unittest


class GpuResults(unittest.TestCase):
    def test_required_suites_and_filters(self):
        check = Path(__file__).resolve().parents[1] / "ci/check-gpu-junit.py"
        sharp = '<testcase name="sharpness"/><testcase name="sharpness-cpu"/>'
        functional = '<testcase name="functional-shell"/>'
        for cases, partial, pattern, error in (
            (sharp + functional, False, "", ""),
            ("", True, "", "No GPU tests"),
            (functional, False, "", "sharpness, sharpness-cpu"),
            (sharp, False, "", "functional-*"),
            (sharp, True, "", ""),
            (sharp, True, "look", "selected no functional"),
            (functional, True, "look", ""),
            ('<testcase name="one"><skipped/></testcase>', True, "", "skipped: one"),
        ):
            with self.subTest(cases=cases, partial=partial, pattern=pattern):
                result = subprocess.run(
                    [sys.executable, check, "/dev/stdin"], text=True, capture_output=True,
                    input=f"<testsuite>{cases}</testsuite>",
                    env=dict(os.environ, PARTIAL=str(partial).lower(), TEST_FILTER=pattern))
                self.assertEqual(result.returncode, int(bool(error)), result.stderr)
                self.assertIn(error or "none skipped", result.stdout)
