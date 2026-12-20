# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Deterministic tests for active B5 sampling and archived P4 schedules."""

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
    def historical(blocks):
        for block in blocks:
            spec = {'desktop': desktop.SPEC_V4, 'platform': work.SPEC_V7}.get(block['track'])
            if spec:
                block.update(workload=spec['version'], measurement_spec=spec)

    def test_complete_prior_methods_reopen_with_their_own_specifications(self):
        plan, _ = fixture(phases=['motion', 'scaling', 'overhead'])
        schedule = plan['execution']
        for blocks in (schedule['blocks'], plan['blocks']):
            self.historical(blocks)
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
