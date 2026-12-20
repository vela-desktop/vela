# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Versioned desktop evidence, disposable motion setup and campaign replay."""
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import lab
from test_suite import fixture
from vela_bench import BenchError, campaign, desktop, suite
from vela_bench.archive import atomic_json
from vela_bench.discovery import file_hash
from vela_bench.host import Layout
from vela_bench.model import fingerprint


class DisposableDesktops(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.account = {'uid': os.getuid(), 'gid': os.getgid()}

    def test_only_vela_native_motion_prepares_a_pair_before_launch(self):
        for target in ('vela', 'plasma'):
            for phase in desktop.PHASES:
                layout = Layout(self.root / f'{target}-{phase}')
                desktop.prepare_scene(layout, self.account, target=target, phase=phase)
                config = layout.home / '.config/vela/desktop.conf'
                if target == 'vela' and phase == 'motion':
                    self.assertEqual(config.read_bytes(), b'desktop=\ndesktop=Vela benchmark fixture\n')
                    self.assertEqual(config.stat().st_uid, self.account['uid'])
                else:
                    self.assertFalse(config.exists())

    def test_observation_requires_the_prepared_vela_pair_and_origin_of_ids(self):
        pair = dict(target='vela', current_index=0, count=2, ids=['0', '1'], names=['Desktop 1', 'Vela benchmark fixture'])
        desktop.check_fixture(pair, pair)
        with self.assertRaisesRegex(BenchError, 'identity'):
            desktop.check_fixture(pair, pair, require_identity=True)
        pair['stable_ids'] = False
        desktop.check_fixture(pair, pair, require_identity=True)
        pair['names'][1] = 'Different'
        with self.assertRaisesRegex(BenchError, 'disposable workspace'):
            desktop.check_fixture(pair, pair, require_identity=True)

    def test_stale_desktop_configuration_is_never_overwritten(self):
        layout = Layout(self.root)
        config = layout.home / '.config/vela/desktop.conf'
        config.parent.mkdir(parents=True)
        config.write_bytes(b'desktop=original\n')
        with self.assertRaises(FileExistsError):
            desktop.prepare_scene(layout, self.account, target='vela', phase='motion')
        self.assertEqual(config.read_bytes(), b'desktop=original\n')


class HistoricalDesktopMethods(unittest.TestCase):
    def test_detector_and_observation_intervals_are_independent(self):
        for spec in (desktop.SPEC_V2, desktop.SPEC_V3, desktop.SPEC_V4, desktop.SPEC):
            version = spec['version']
            expected = desktop.DETECTOR if version == desktop.VERSION else desktop.LEGACY_DETECTOR
            self.assertEqual(spec['pixel_audit'], expected)
            self.assertEqual(version in desktop.INTERVAL_VERSIONS, spec in (desktop.SPEC_V4, desktop.SPEC))
            with patch.object(desktop, 'evidence') as read:
                reader = desktop.capture_reader(spec['pixel_audit'])
                reader('image.png', b'image', 'same-digest')
                reader('second.png', b'image', 'same-digest')
                self.assertEqual(read.call_count, 1)
                self.assertEqual(read.call_args.kwargs['detector'], expected)
        self.assertNotEqual(desktop.DETECTOR, desktop.LEGACY_DETECTOR)

    @staticmethod
    def old(block):
        block.update(workload=desktop.SPEC_V4['version'], measurement_spec=desktop.SPEC_V4)

    def test_exact_v4_suite_is_readable_mixed_methods_are_rejected(self):
        for mixed in (False, True):
            plan, _ = fixture(phases=['motion'])
            schedule = plan['execution']
            for matrix in (schedule['blocks'], plan['blocks']):
                observed = [b for b in matrix if b['track'] == 'desktop']
                self.assertEqual(len(observed), 2)
                self.old(observed[0])
                if not mixed:
                    self.old(observed[1])
            schedule.pop('fingerprint')
            schedule['fingerprint'] = fingerprint(schedule)
            if mixed:
                with self.assertRaises(BenchError):
                    suite.verify_schedule(plan)
            else:
                suite.verify_schedule(plan)

    def test_old_private_plan_can_only_be_reopened_with_all_checks(self):
        path = Path(self.enterContext(tempfile.TemporaryDirectory()))
        selection = dict(targets=['vela', 'plasma'], phases=['motion'], fast=True, seed=0)
        rows = lab.schedule(**selection)
        observed = [b for b in rows if b['track'] == 'desktop']
        plan = dict(kind=lab.KIND, selection=selection, blocks=rows, physical_acceptance=False,
                    limitations=lab.LIMITS)
        for i, block in enumerate(observed):
            self.old(block)
            atomic_json(path/'plan.json', dict(plan, fingerprint=fingerprint(plan)))
            with self.assertRaises(BenchError):
                lab.read_plan(path)
            if i == 0:
                with self.assertRaises(BenchError):
                    lab.read_plan(path, historical=True)
        self.assertEqual(lab.read_plan(path, historical=True)['blocks'], rows)
        observed[1]['measurement_spec'] = desktop.SPEC
        atomic_json(path/'plan.json', dict(plan, fingerprint=fingerprint(plan)))
        with self.assertRaises(BenchError):
            lab.read_plan(path, historical=True)

    def test_standalone_observations_cannot_avoid_schedule_checks_with_a_legacy_header(self):
        path = Path(self.enterContext(tempfile.TemporaryDirectory()))
        run = 'a' * 32
        for fields in ({'execution_mode': 'observe'}, {'plan': {'case': 'observe'}}):
            summary = dict(run_id=run, kind='execution-campaign', **fields)
            atomic_json(path/'summary.json', summary)
            atomic_json(path/'manifest.json', {
                'schema': 1, 'kind': 'execution-campaign-export', 'run_id': run,
                'files': {'summary.json': file_hash(path/'summary.json')}})
            with self.assertRaisesRegex(BenchError, 'desktop observation.*checkpoint'):
                campaign.read_export(path)
