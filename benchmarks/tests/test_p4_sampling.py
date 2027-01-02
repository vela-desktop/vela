# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Deterministic tests for B5 sampling and archived P4 schedules."""

from concurrent.futures import Future
from pathlib import Path
import tempfile
from threading import Event
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, call, patch

import lab
from test_suite import fixture
from vela_bench import BenchError, activity, desktop, platform_workloads as work, suite
from vela_bench.archive import atomic_json, read_json
from vela_bench.host import Layout
from vela_bench.model import fingerprint


class IdleTests(unittest.TestCase):
    def test_live_power_change_stops_the_window_and_preserves_the_reading(self):
        from test_platform_workloads import sample

        conditions = work.energy.SampledConditions({"brightness": {"backend": "ddcutil-vcp10"},
                                                    "power_sources": {"AC": "0"}})
        readings = [dict(private=False, end_monotonic_ns=i*1_000_000_000,
                         power_supply={"devices": {"AC": {"type": "Mains", "online": i}}}) for i in range(2)]
        directory = Path(self.enterContext(tempfile.TemporaryDirectory()))
        with (patch.object(work, 'time') as clock, patch.object(work, 'stop_instrument') as stop,
              patch.object(work.resources, 'snapshot', side_effect=[sample(), sample(2_000_000_000)]),
              patch.object(work.energy, 'sample', side_effect=readings)):
            clock.monotonic_ns.return_value = 1_000_000_000
            with self.assertRaisesRegex(BenchError, 'Power source changed'):
                work.resource_condition(None, {'uid': 1001}, directory, 'vela', None, 'idle', lambda: None, None,
                                        conditions=conditions)
        stop.assert_called_once()
        self.assertEqual(read_json(directory/'vela-resources-idle.json')['energy_samples'], readings)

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
            return {'end_monotonic_ns': now}

        with tempfile.TemporaryDirectory() as tmp, patch.object(work, 'time') as clock, \
                patch.object(work, 'stop_instrument'), patch.object(work, 'resource_metrics'), \
                patch.object(work.resources, 'snapshot', side_effect=inventory), \
                patch.object(work.energy, 'sample', side_effect=energy):
            # The next clock read is already later than the recorded energy endpoint.
            clock.monotonic_ns.side_effect = lambda: now + 1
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

        def replay(stamps, spec=work.SPEC, with_workload=False):
            rows = [sample(t) for t in stamps]
            if with_workload:
                from test_p4_resources import workload_sample
                workload_sample(rows[5])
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
        with self.assertRaisesRegex(BenchError, 'extra idle'):
            replay([*regular, regular[-1] + 1_000_000_100])
        slow = regular[::2]
        self.assertEqual(replay(slow)['samples'], 16)
        with self.assertRaisesRegex(BenchError, 'extra idle'):
            replay([*slow, slow[-1] + 2_000_000_200])
        with self.assertRaisesRegex(BenchError, 'workload'):
            replay(regular, with_workload=True)
        for spec in (work.SPEC_V7, work.SPEC_V8):
            self.assertEqual(replay(duplicate, spec)['samples'], 32)


class CleanupTests(unittest.TestCase):
    def setUp(self):
        from test_interactions import transcript
        from test_platform_workloads import sample

        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.host = Mock()
        self.keyboard, self.scene = Mock(), Mock(returncode=None)
        self.scene.poll.return_value = None
        self.record = {'uid': 1001, 'gid': 1001, 'before_input': Mock()}
        self.enterContext(patch.object(work, 'Lines')).return_value.next.return_value = transcript()['keyboard_ready']
        self.enterContext(patch.object(work, 'Path')).return_value.exists.return_value = False
        self.enterContext(patch.object(work.time, 'sleep'))
        self.enterContext(patch.object(work.resources, 'snapshot', return_value=sample()))
        self.enterContext(patch.object(work.resources, 'transport_identity', return_value=None))
        self.enterContext(patch.object(work.energy, 'sample', return_value={}))
        self.run_actions = self.enterContext(patch.object(work.interactions, 'run', return_value=(b'{}', None)))
        self.stop = self.enterContext(patch.object(work, 'stop_process'))
        self.unit = self.enterContext(patch.object(work, 'stop_instrument'))

    def measure(self):
        self.host.spawn.side_effect = [self.keyboard, self.scene]
        work.resource_condition(self.host, self.record, self.root, 'vela', Layout(self.root),
                                'window-interaction', lambda: None, None)

    def check_cleanup(self):
        self.assertEqual(self.stop.call_args_list, [call(self.keyboard), call(self.scene)])
        self.unit.assert_called_once_with(self.host, self.record, Layout(self.root), 'measurement')
        return read_json(self.root / 'vela-resources-window-interaction.json')

    def test_failed_process_stop_preserves_evidence_and_still_stops_the_unit(self):
        for index in (0, 1):
            with self.subTest(stop=index):
                self.stop.reset_mock()
                self.unit.reset_mock()
                outcomes = [None, None]
                outcomes[index] = BenchError('stop failed')
                self.stop.side_effect = outcomes
                with self.assertRaisesRegex(BenchError, 'stop failed'):
                    self.measure()
                source = self.check_cleanup()
                self.assertIsNone(source['controller_cleanup_end_monotonic_ns'])
                self.assertEqual(len(source['samples']), 2)
                self.assertEqual(len(source['energy_samples']), 2)

    def test_inventory_failure_cancels_worker_input_before_cleanup(self):
        started, stopping, cancelled = Event(), Event(), Event()

        def actions(*args):
            before_input = args[-1]
            before_input()
            started.set()
            self.assertTrue(stopping.wait(2))
            try:
                before_input()
            except BenchError:
                cancelled.set()
                raise

        def fail_inventory(*args):
            self.assertTrue(started.wait(2))
            raise BenchError('inventory failed')

        self.run_actions.side_effect = actions
        self.stop.side_effect = lambda _: stopping.set()
        with patch.object(work, 'sample_active_work', side_effect=fail_inventory), \
                self.assertRaisesRegex(BenchError, 'inventory failed'):
            self.measure()
        self.check_cleanup()
        self.assertTrue(cancelled.is_set())
        self.record['before_input'].assert_called_once_with()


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
    def rehash(schedule):
        schedule.pop('fingerprint')
        schedule['fingerprint'] = fingerprint(schedule)

    @staticmethod
    def historical(blocks, platform):
        for block in blocks:
            spec = {'desktop': desktop.SPEC_V4, 'platform': platform}.get(block['track'])
            if spec:
                block.update(workload=spec['version'], measurement_spec=spec)

    def test_complete_prior_methods_reopen_with_their_own_specifications(self):
        for platform in (work.SPEC_V7, work.SPEC_V8, work.SPEC_V9, work.SPEC_V10):
            with self.subTest(version=platform['version']):
                plan, _ = fixture(phases=['motion', 'scaling', 'overhead'])
                schedule = plan['execution']
                for blocks in (schedule['blocks'], plan['blocks']):
                    self.historical(blocks, platform)
                self.rehash(schedule)
                suite.verify_schedule(plan)

    def test_only_historical_overhead_plans_included_calibration_in_the_estimate(self):
        plan, _ = fixture(phases=['overhead'])
        schedule = plan['execution']
        includes = schedule['estimate']['includes']
        self.assertNotIn('calibration', includes)
        includes.insert(2, 'calibration')
        self.rehash(schedule)
        with self.assertRaisesRegex(BenchError, 'matrix'):
            suite.verify_schedule(plan)
        for blocks in (schedule['blocks'], plan['blocks']):
            self.historical(blocks, work.SPEC_V9)
        self.rehash(schedule)
        suite.verify_schedule(plan)
        includes.remove('calibration')
        self.rehash(schedule)
        with self.assertRaisesRegex(BenchError, 'matrix'):
            suite.verify_schedule(plan)

    def test_p5_reopens_v9_but_rejects_rehashed_mixed_v9_v11_platform_blocks(self):
        plan, _ = fixture(phases=['motion', 'scaling', 'overhead'])
        schedule = plan['execution']
        self.assertEqual({b['workload'] for b in plan['blocks'] if b['track'] == 'platform'},
                         {'p4-pattern-resources-v11'})
        for blocks in (schedule['blocks'], plan['blocks']):
            for block in blocks:
                if block['track'] == 'platform':
                    block.update(workload=work.SPEC_V9['version'], measurement_spec=work.SPEC_V9)
        self.rehash(schedule)
        suite.verify_schedule(plan)
        for blocks in (schedule['blocks'], plan['blocks']):
            block = next(b for b in blocks if b['phase'] == 'overhead')
            block.update(workload=work.VERSION, measurement_spec=work.SPEC)
        self.rehash(schedule)
        with self.assertRaisesRegex(BenchError, 'matrix'):
            suite.verify_schedule(plan)

    def test_private_reader_rejects_mixed_methods_and_current_runner_refuses_history(self):
        directory = Path(self.enterContext(tempfile.TemporaryDirectory()))
        selection = dict(targets=['vela', 'plasma'], phases=['motion', 'scaling', 'overhead'], fast=True, seed=0)
        rows = lab.schedule(**selection)
        plan = dict(kind=lab.KIND, selection=selection, blocks=rows, physical_acceptance=False,
                    limitations=lab.LIMITS, activity_method=activity.METHOD)
        for spec in (work.SPEC_V7, work.SPEC_V8, work.SPEC_V9, work.SPEC_V10):
            self.historical(rows, spec)
            atomic_json(directory / 'plan.json', dict(plan, fingerprint=fingerprint(plan)))
            self.assertEqual(lab.read_plan(directory, historical=True)['blocks'], rows)
            with self.assertRaises(BenchError):
                lab.read_plan(directory)
            platform = next(b for b in rows if b['phase'] == 'overhead')
            for version in (work.VERSION, spec['version']):
                platform.update(workload=version, measurement_spec=work.SPEC)
                atomic_json(directory / 'plan.json', dict(plan, fingerprint=fingerprint(plan)))
                with self.subTest(version=version), self.assertRaises(BenchError):
                    lab.read_plan(directory, historical=True)
