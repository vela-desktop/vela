# SPDX-FileCopyrightText: 2027 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Check the shell benchmark's trace parser and test lifecycle without a GPU."""

import importlib.util
import io
import json
from pathlib import Path
import sys
import unittest
from unittest.mock import Mock, patch


class StartFrames(unittest.TestCase):
    def setUp(self):
        script = Path(__file__).resolve().parents[2] / "docs/benchmarks/shell-graphics-memory.py"
        spec = importlib.util.spec_from_file_location("shell_graphics_memory", script)
        self.benchmark = importlib.util.module_from_spec(spec)
        with patch.object(sys, "path", sys.path.copy()):
            spec.loader.exec_module(self.benchmark)

    def trace(self, marker, stamps):
        trace = f'get_layer_surface(new id, wl_surface{marker}7, null, 2, "vela-start-menu")\n'
        for stamp in stamps:
            trace += f"[{stamp}] {{Default Queue}}  -> wl_surface{marker}7.commit()\n"
            trace += f"[{stamp}] -> wl_surface{marker}71.commit()\n"
        return trace

    def test_frame_gaps_with_and_without_clock_wrap(self):
        clocks = (
            ("#", ["19:24:19.290"] * 5 + ["19:24:19.300", "19:24:19.312"]),
            ("#", ["23:59:59.990100"] * 5 + ["00:00:00.000100", "00:00:00.012100"]),
            ("#", ["1234567.890"] * 5 + ["1234577.890", "1234589.890"]),
            ("@", ["4294960.000"] * 5 + ["      2.704", "     14.704"]),
        )
        for marker, stamps in clocks:
            with self.subTest(marker=marker):
                result = self.benchmark.start_pacing(self.trace(marker, stamps))
                self.assertEqual(result, {"median_ms": 11.0, "max_ms": 12.0})

    def test_unusable_trace_warns(self):
        few = ["00:00:00.000"] * 5
        for stamps in ([], few, few + ["unknown", "00:00:00.010"], few + ["     10.000"],
                       few + ["00:00:00.015", "00:00:00.012"]):
            with self.subTest(stamps=stamps), patch("sys.stderr", new_callable=io.StringIO) as errors:
                self.assertIsNone(self.benchmark.start_pacing(self.trace("@", stamps)))
                self.assertIn("Start", errors.getvalue())

    def test_missing_timing_preserves_memory(self):
        desktop = Mock(assertEqual=self.assertEqual)
        desktop.vela.state.return_value.windows = []
        desktop.vela.log_text.return_value = ""
        with (patch("time.sleep"), patch("sys.stderr", new_callable=io.StringIO) as errors,
              patch.object(self.benchmark, "open_all", return_value={}),
              patch.object(self.benchmark, "memory_mib", return_value={"vram": 123})):
            result = json.loads(json.dumps(self.benchmark.sample(desktop, 0)))
        self.assertIsNone(result["start_frames_after"])
        self.assertEqual(result["closed_11s"], {"vram": 123})
        self.assertIn("Start", errors.getvalue())

    def test_explicit_shell_runs_when_the_tools_build_has_no_shell(self):
        shell = self.benchmark.test_shell
        with (patch.object(shell.RealShell, "__unittest_skip__", True, create=True),
              patch.object(shell, "SHELL", sys.executable),
              patch.object(shell.RealShell, "setUp") as setup,
              patch.object(self.benchmark, "sample", return_value={"windows": 4})):
            self.assertEqual(self.benchmark.run_sample(4), {"windows": 4})
            setup.assert_called_once()
            self.assertTrue(shell.RealShell.__unittest_skip__)

    def test_failed_shutdown_rejects_the_sample(self):
        class BadSession(unittest.TestCase):
            def runTest(self):
                self.measurement = {}
                self.addCleanup(self.fail, "shutdown failed")

        with (patch.object(self.benchmark, "Desktop", return_value=BadSession()),
              self.assertRaisesRegex(RuntimeError, "shutdown")):
            self.benchmark.run_sample(0)
