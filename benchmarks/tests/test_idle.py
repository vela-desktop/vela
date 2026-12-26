# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the controller handshake over anonymous pipes without a seat."""

from pathlib import Path
import subprocess
import sys
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

from vela_bench import BenchError, idle
from vela_bench.archive import read_json
from vela_bench.campaign import require_selection_instruments
from vela_bench.host import Layout


FAKE = """
import json, sys
mode = sys.argv[1]
bound = dict(target='vela', uid=1002 if mode == 'wrong' else 1001, pid=42, backend='vela-caffeine')
print(json.dumps(dict(bound, status='held')), flush=True)
if sys.stdin.readline() != 'release\\n':
    sys.exit(7)
if mode == 'replacement':
    bound['pid'] += 1
print(json.dumps(dict(bound, status='released')), flush=True)
if mode == 'extra':
    print('trailing response', flush=True)
sys.exit(1 if mode == 'failed' else 0)
"""


class TemporaryIdleGuard(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.directory = Path(temporary.name)
        self.layout = Layout(self.directory)
        self.record = {"uid": 1001, "gid": 1001}
        self.bound = {role: {"pid": pid, "start_ticks": 321,
                             "cgroup": "0::/user.slice/user-1001.slice/app.slice/" + idle.UNITS[role]}
                      for role, pid in (("transport", 41), ("inhibitor", 42))}

    def open(self, mode):
        def spawn(command, log):
            self.assertEqual(command[-2:], ["--idle-inhibit", "vela"])
            return subprocess.Popen([sys.executable, "-I", "-c", FAKE, mode], stdin=subprocess.PIPE,
                                    stdout=subprocess.PIPE, stderr=log, bufsize=0)

        directory = self.directory / mode
        directory.mkdir()
        guard = idle.IdleGuard(SimpleNamespace(spawn=spawn), self.layout, self.record, directory, "vela")
        guard.identities = lambda: self.bound
        self.addCleanup(guard.close)
        return guard

    def test_controller_reopens_receipt_and_releases_when_requested(self):
        guard = self.open("pass")
        guard.acquire()
        self.assertNotIn("released", read_json(guard.path))
        guard.check()
        guard.release()
        receipt = read_json(guard.path)
        self.assertEqual(idle.audit(receipt, "vela", 1001, receipt["acquired_ns"] + 1,
                                    receipt["release_requested_ns"] - 1), self.bound)
        self.assertIsNone(guard.process)

    def test_partial_or_mismatched_dialogue_does_not_publish_success(self):
        for mode in ("wrong", "replacement", "extra", "failed"):
            guard = self.open(mode)
            with self.subTest(mode=mode), self.assertRaises(BenchError):
                guard.acquire()
                guard.release()
            guard.close()
            if guard.path.exists():
                self.assertNotIn("released", read_json(guard.path))

    def test_abort_closes_stdin_before_stopping_the_private_unit(self):
        guard = self.open("cancel")
        guard.acquire()
        process = guard.process
        guard.close()
        self.assertEqual(process.returncode, 7)
        self.assertNotIn("released", read_json(guard.path))

    def test_fixed_units_are_limited_and_share_the_reserved_uid(self):
        command = idle.command(self.record, self.layout, "plasma")
        self.assertIn("--reuid=1001", command)
        self.assertEqual(command.count("--user"), 2)
        self.assertEqual(command.count("--property=RuntimeMaxSec=600"), 2)
        self.assertIn("--property=NoNewPrivileges=yes", command)
        for unit in idle.UNITS.values():
            self.assertIn("--unit=" + unit, command)
        for uid, target in ((0, "vela"), (1001, "other")):
            with self.assertRaises(BenchError):
                idle.command(dict(self.record, uid=uid), self.layout, target)

    def test_preflight_even_for_capture_free_overhead(self):
        selection = {"case": "suite", "kind": "execution-campaign", "execution": {"phases": ["overhead"]}}
        tools = ("vela-bench-desktop", "vela-bench-probe", "vela-bench-input", "vela-pattern")
        installed = {str(self.layout.helper.parent / name): "fixture" for name in tools}
        qt = {"toolkit_version": "6.9.2", "font_sha256": "f" * 64}
        with (patch("vela_bench.campaign.trusted"), patch("vela_bench.campaign.require_uinput"),
              patch("vela_bench.platform_workloads.require_window_instruments"),
              patch("vela_bench.platform_workloads.require_local_application", return_value=qt),
              self.assertRaisesRegex(BenchError, "temporary idle")):
            require_selection_instruments(SimpleNamespace(run=lambda *a, **k: SimpleNamespace(stdout="--outputs")),
                                          self.layout, {"files": installed}, {}, selection)
