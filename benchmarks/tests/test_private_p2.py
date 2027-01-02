# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""CPU-only fixtures for the private P2 controller and its offline audit."""
from contextlib import nullcontext, redirect_stdout
import io
from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

import private_p2
from session_integration import private_socket
from test_conditions import plasma
from test_contention import load_rows
from test_diagnostics import encode
from test_measurements import gpu_rows, input_rows, motion_rows
from vela_bench import BenchError, measurements
from vela_bench.archive import atomic_json, read_json
from vela_bench.host import Layout
from vela_bench.model import vela_environment


def outputs(target):
    if target == 'vela':
        return [{'name': 'HEADLESS-1', 'scale': 1, 'enabled': True,
                 'modeWidth': 1920, 'modeHeight': 1080, 'refreshMhz': 60000}]
    row = dict(plasma()[0], name='Virtual-1', scale=1)
    return {'backend': 'libkscreen-wayland-v1', 'outputs': [row]}


def shifted(rows, offset):
    for row in rows:
        for key in ('monotonic_ns', 'commit_clock_ns', 'presentation_ns', 'received_monotonic_ns',
                    'before_monotonic_ns', 'after_monotonic_ns', 'input_received_monotonic_ns',
                    'submitted_monotonic_ns', 'observed_monotonic_ns', 'last_submit_ns', 'end_request_monotonic_ns'):
            if key in row:
                row[key] += offset
        for key in ('delivered_ms', 'input_delivered_ms'):
            if key in row:
                row[key] += offset // 1_000_000
        if 'flags' in row:
            row['flags'] = 0  # Virtual compositors need not report VSYNC.
    return rows


class FixtureHost:
    """Replay the existing synthetic instrument streams through run_workload."""
    clock = 1_000_000_000
    fail_motion = False

    def inject(self, host, record, directory, target, layout, health, *, measurement_name):
        rows, injections = input_rows()
        prefix = directory / (target + '-' + measurement_name)
        prefix.with_suffix('.jsonl').write_text(encode(shifted(rows, self.clock)))
        atomic_json(prefix.with_suffix('.injections.json'), shifted(injections, self.clock))
        atomic_json(prefix.with_suffix('.json'), {'status': 'passed', 'uinput_cleanup': 'passed'})

    def run(self, command, **options):
        if '--frames' not in command:
            return SimpleNamespace(returncode=0, stdout='inactive\n')
        raw = encode(shifted(motion_rows()[1], self.clock + 12_000_000_000))
        self.clock += 24_000_000_000
        return SimpleNamespace(returncode=int(self.fail_motion), stdout=raw, stderr='')

    def spawn(self, command, errors):
        if any(arg.endswith('vela-bench-cpuload') for arg in command):
            rows = load_rows('cpu')
        elif '--contention' in command:
            rows = load_rows('gpu')
        else:
            rows = gpu_rows('implicit' if '--implicit' in command else 'explicit', 200)
            rows[1].update(clock='gpu-timestamps', samples=5, gpu_duration_ms=150)
        pending = iter(shifted(rows, self.clock - 1_000_000_000))
        records = []

        def advance(deadline):
            records.append(next(pending))
            return records[-1]

        return SimpleNamespace(records=records, next=advance, poll=lambda: 0, wait=lambda timeout: 0,
                               stdin=io.BytesIO(), stdout=None, stderr=None)


class PrivateP2(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)

    def collect(self, target, workload, *, fail_motion=False):
        host = FixtureHost()
        host.fail_motion = fail_motion
        with (patch.object(measurements, 'run_input', host.inject),
              patch.object(measurements, 'Lines', lambda process: process), redirect_stdout(io.StringIO())):
            private_p2.collect(nullcontext(host), {'uid': 1001, 'gid': 1001}, self.root, target,
                               Layout(self.root), outputs(target), lambda: None, workload)
        return private_p2.audit(self.root)

    def test_historical_v4_reopens_only_when_all_phases_match(self):
        self.collect('vela', 'neutral')
        method = measurements.SPEC_V4['version']
        for phase in ('responsiveness', 'motion'):
            path = self.root / phase / 'vela-measurements.json'
            data = read_json(path)
            data.update(method=method, spec=measurements.SPEC_V4)
            metric = 'input' if phase == 'responsiveness' else 'motion'
            data['scenarios']['neutral'][metric]['method'] = method
            atomic_json(path, data)
            if phase == 'responsiveness':
                with self.assertRaisesRegex(BenchError, 'Unexpected P2 method'):
                    private_p2.review(self.root, 'vela', 'neutral', method=method)
            else:
                atomic_json(self.root / phase / 'vela-measure-neutral-motion.json',
                            {'status': 'passed', 'metrics': data['scenarios']['neutral'][metric]})
        saved = private_p2.review(self.root, 'vela', 'neutral', method=method)
        atomic_json(self.root / 'selftest-result.json', saved)
        self.assertEqual(private_p2.audit(self.root), saved)
        with self.assertRaisesRegex(BenchError, 'Unexpected P2 method'):
            private_p2.review(self.root, 'vela', 'neutral')

    def test_vela_sync_neutral_preserves_both_phases_and_rejects_edits(self):
        atomic_json(self.root / 'runtime-profile.json', {'environment': vela_environment(True),
                    'scanout_policy': {'envDisabled': True}, 'gpu_wait_log_verified': True, 'physical_acceptance': False})
        result = self.collect('vela', 'neutral')
        self.assertTrue(result['vela_sync_test'])
        self.assertFalse(result['physical_acceptance'])
        self.assertFalse(result['kernel_uinput'])
        self.assertEqual(result['metrics']['input']['actions'], 100)
        self.assertEqual(result['metrics']['motion']['submitted'], 600)
        self.assertFalse(result['metrics']['motion']['physical_output_verified'])
        for phase in ('responsiveness', 'motion'):
            self.assertIn(f'{phase}/vela-measurements.json', result['sha256'])
        # The private override must not escape to the physical runner.
        with self.assertRaisesRegex(BenchError, 'fixed refresh'):
            measurements.audit_measurements(self.root / 'motion', 'vela', result['profile'], 'motion')
        summary = self.root / 'selftest-result.json'
        atomic_json(summary, dict(result, physical_acceptance=True))
        with self.assertRaises(BenchError):
            private_p2.audit(self.root)
        atomic_json(summary, result)
        (self.root / 'responsiveness/vela-measure-input.jsonl').write_text('{}\n')
        with self.assertRaises(BenchError):
            private_p2.audit(self.root)

    def test_kwin_full_producers_and_contention_reopen_from_raw(self):
        result = self.collect('plasma', 'slow-apps')
        self.assertEqual(result['input_fixture'], 'org_kde_kwin_fake_input_v4')
        self.assertFalse(result['performance_comparison_available'])
        self.assertEqual(len(result['metrics']), 8)
        for kind in ('cpu', 'gpu'):
            self.assertTrue(result['metrics'][kind]['contention']['window_covered'])
        for mode in ('explicit', 'implicit'):
            self.assertEqual(result['calibration'][mode]['clock'], 'gpu-timestamps')
        session = self.root / 'slow-apps/plasma-session.json'
        self.assertTrue(read_json(session)['private_user_fixture'])
        atomic_json(session, {'session': {'User': '1002'}})
        with self.assertRaises(BenchError):
            private_p2.audit(self.root)

    def test_single_phase_runs_keep_their_own_session_evidence(self):
        base = self.root
        for phase, key in (('responsiveness', 'input'), ('motion', 'motion')):
            with self.subTest(phase=phase):
                self.root = base / phase
                self.root.mkdir()
                result = self.collect('plasma', phase)
                self.assertEqual(result['workload'], phase)
                self.assertEqual(list(result['metrics']), [key])
                self.assertEqual([path.name for path in self.root.iterdir() if path.is_dir()], [phase])

    def test_failed_phase_keeps_raw_without_publishing_success(self):
        with self.assertRaisesRegex(BenchError, 'motion failed'):
            self.collect('plasma', 'neutral', fail_motion=True)
        self.assertTrue((self.root / 'motion/plasma-measure-neutral-motion.jsonl').is_file())
        self.assertFalse((self.root / 'selftest-result.json').exists())
        scope = read_json(self.root / 'development-scope.json')
        self.assertFalse(scope['physical_acceptance'])

    def test_only_the_private_socket_and_active_mode_are_accepted(self):
        data = outputs('plasma')
        data['outputs'][0]['modes'][0]['refresh_mhz'] = 59940
        self.assertEqual(private_p2.profile_from_outputs('plasma', data)['mode']['refresh_mhz'], 59940)
        with self.assertRaises(BenchError):
            private_p2.profile_from_outputs('vela', outputs('vela') * 2)
        env = {'XDG_RUNTIME_DIR': str(self.root / 'runtime'), 'WAYLAND_DISPLAY': 'wayland-session-selftest'}
        self.assertEqual(private_socket('plasma', self.root / 'evidence', env),
                         self.root / 'runtime/wayland-session-selftest')
        for change in ({'WAYLAND_DISPLAY': '/tmp/other'}, {'WAYLAND_SOCKET': '3'}, {'XDG_RUNTIME_DIR': '/tmp'}):
            with self.assertRaises(RuntimeError):
                private_socket('plasma', self.root / 'evidence', dict(env, **change))
