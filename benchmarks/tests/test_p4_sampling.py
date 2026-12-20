# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Deterministic tests for B5 sampling and archived P4 schedules."""

from concurrent.futures import Future
from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

import lab
from test_suite import fixture
from vela_bench import BenchError, activity, desktop, platform_workloads as work, suite
from vela_bench.archive import atomic_json
from vela_bench.model import fingerprint


class IdleTests(unittest.TestCase):
    def idle(self, cost=0, delay=1):
        from test_platform_workloads import sample

        now = 0
        snapshots, readings = [], []

        def wait(seconds):
            nonlocal now
            self.assertEqual(seconds, 1)
            now += delay * 1_000_000_000

        def inventory(*args, **kwargs):
            nonlocal now
            snapshots.append(now)
            row = sample(now)
            now += cost
            return row

        def energy(*args, **kwargs):
            readings.append(now)
            return {}

        with tempfile.TemporaryDirectory() as tmp, patch.object(work, 'time') as clock, \
                patch.object(work, 'stop_instrument'), patch.object(work, 'resource_metrics'), \
                patch.object(work.resources, 'snapshot', side_effect=inventory), \
                patch.object(work.energy, 'sample', side_effect=energy):
            clock.monotonic_ns.side_effect = lambda: now
            clock.sleep.side_effect = wait
            work.resource_condition(None, {'uid': 1001}, Path(tmp), 'vela', None, 'idle', lambda: None, None)
        self.assertEqual(readings, [t + cost for t in snapshots])
        return snapshots

    def test_idle_uses_exactly_one_terminal_inventory(self):
        self.assertEqual(self.idle(), [i * 1_000_000_000 for i in range(31)])

    def test_inventory_straddling_deadline_keeps_regular_cadence(self):
        # 29 seconds of sleeping plus 28 inventories takes 29.98 s.
        # The next snapshot ends after 30 s, but began before the boundary.
        cost = 35_000_000
        self.assertEqual(self.idle(cost), [i * (1_000_000_000 + cost) for i in range(31)])

    def test_delayed_wakeup_respects_deadline(self):
        with self.assertRaisesRegex(BenchError, 'deadline'):
            self.idle(delay=126)

    def test_idle_audit_rejects_short_or_duplicate_final_sample_and_keeps_archives(self):
        from test_platform_workloads import sample

        def replay(stamps, spec=work.SPEC):
            rows = [sample(t) for t in stamps]
            readings = []
            for row in rows:
                with patch.object(work.energy.time, 'monotonic_ns', return_value=row['end_monotonic_ns']):
                    readings.append(work.energy.sample(private=True))
            return work.resource_metrics(rows, 1001, 'idle', '', energy_samples=readings, method=spec['version'])

        regular = [i * 1_000_000_100 for i in range(31)]
        self.assertEqual(replay(regular)['samples'], 31)
        with self.assertRaisesRegex(BenchError, 'idle window incomplete'):
            replay(regular[:-1])
        duplicate = [*regular, regular[-1] + 2_000_000]
        with self.assertRaisesRegex(BenchError, 'sampling interval'):
            replay(duplicate)
        for spec in (work.SPEC_V7, work.SPEC_V8):
            self.assertEqual(replay(duplicate, spec)['samples'], 32)


class CompletionTests(unittest.TestCase):
    def test_completion_and_inventory_races(self):
        for event, expected in (('immediate', [12]), ('wake', [12]), ('health', [12]),
                                ('before-snapshot', [12]), ('during-snapshot', [10, 12])):
            with self.subTest(event=event):
                future = Future()
                samples = []
                checks = []

                def finish():
                    future.set_result((b'work', 11))

                def wake(futures, timeout):
                    self.assertEqual(futures, (future,))
                    self.assertEqual(timeout, 1)
                    if event == 'wake':
                        finish()
                    return SimpleNamespace(done=future.done())

                def health():
                    if event == 'health' and not checks:
                        finish()
                    checks.append(future.done())

                def inventory():
                    if event == 'before-snapshot':
                        finish()
                    samples.append(12 if future.done() else 10)
                    if event == 'during-snapshot' and not future.done():
                        finish()
                    return samples[-1]

                if event == 'immediate':
                    finish()
                with patch.object(work, 'wait', side_effect=wake), patch.object(work.time, 'monotonic', return_value=0):
                    self.assertEqual(work.sample_active_work(future, health, inventory), (b'work', 11))
                self.assertEqual(samples, expected)
                self.assertTrue(checks[-1])

    def test_inventory_cost_does_not_accumulate_and_skipped_ticks_are_not_replayed(self):
        future = Future()
        now = 0
        waits = []

        def inventory():
            nonlocal now
            now += .25 if len(waits) == 1 else 1.25
            return len(waits)

        def wake(_, timeout):
            nonlocal now
            waits.append(timeout)
            now += timeout
            if len(waits) == 3:
                future.set_result((b'work', 3))
            return SimpleNamespace(done=future.done())

        with patch.object(work, 'wait', side_effect=wake), patch.object(work.time, 'monotonic', side_effect=lambda: now):
            self.assertEqual(work.sample_active_work(future, lambda: None, inventory), (b'work', 3))
        self.assertEqual(waits, [1, .75, .75])

    def test_deadline_and_worker_error_are_not_accepted_as_completion(self):
        future = Future()
        with patch.object(work.time, 'monotonic', side_effect=[0, 125]), self.assertRaisesRegex(BenchError, 'deadline'):
            work.sample_active_work(future, self.fail, self.fail)
        future.set_exception(TimeoutError('in worker'))
        with self.assertRaisesRegex(TimeoutError, 'in worker'):
            work.sample_active_work(future, self.fail, self.fail)

    def test_completion_stamp_is_taken_in_worker_after_operation(self):
        with patch.object(work.time, 'monotonic_ns', return_value=1) as clock:
            def complete(value):
                clock.return_value = 10
                return value
            self.assertEqual(work.timed_work(complete, b'test'), (b'test', 10))


class ResourceArchives(unittest.TestCase):
    @staticmethod
    def historical(blocks, platform=work.SPEC_V7):
        for block in blocks:
            spec = {'desktop': desktop.SPEC_V4, 'platform': platform}.get(block['track'])
            if spec:
                block.update(workload=spec['version'], measurement_spec=spec)

    def test_complete_prior_methods_reopen_with_their_own_specifications(self):
        for platform in (work.SPEC_V7, work.SPEC_V8):
            plan, _ = fixture(phases=['motion', 'scaling', 'overhead'])
            schedule = plan['execution']
            for blocks in (schedule['blocks'], plan['blocks']):
                self.historical(blocks, platform)
            schedule.pop('fingerprint')
            schedule['fingerprint'] = fingerprint(schedule)
            suite.verify_schedule(plan)

    def test_private_reader_rejects_mixed_methods_and_current_runner_refuses_history(self):
        directory = Path(self.enterContext(tempfile.TemporaryDirectory()))
        selection = dict(targets=['vela', 'plasma'], phases=['motion', 'scaling', 'overhead'], fast=True, seed=0)
        rows = lab.schedule(**selection)
        plan = dict(kind=lab.KIND, selection=selection, blocks=rows, physical_acceptance=False,
                    limitations=lab.LIMITS, activity_method=activity.METHOD)
        self.historical(rows)
        atomic_json(directory / 'plan.json', dict(plan, fingerprint=fingerprint(plan)))
        self.assertEqual(lab.read_plan(directory, historical=True)['blocks'], rows)
        with self.assertRaises(BenchError):
            lab.read_plan(directory)
        platform = next(b for b in rows if b['phase'] == 'overhead')
        for version in (work.VERSION, work.SPEC_V7['version']):
            platform.update(workload=version, measurement_spec=work.SPEC)
            atomic_json(directory / 'plan.json', dict(plan, fingerprint=fingerprint(plan)))
            with self.subTest(version=version), self.assertRaises(BenchError):
                lab.read_plan(directory, historical=True)
