# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Versioned desktop evidence, disposable motion setup and campaign replay."""
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import lab
from test_desktop_v2 import UID, source
from test_suite import fixture
from vela_bench import BenchError, campaign, desktop, suite
from vela_bench.archive import atomic_json
from vela_bench.discovery import file_hash
from vela_bench.model import fingerprint


class HistoricalDesktopMethods(unittest.TestCase):
    def test_session_staging_changes_the_method_and_cannot_relabel_a_v7_campaign(self):
        plan, _ = fixture(phases=['motion'])
        plan['run_id'] = 'a' * 32
        observed = next(b for b in plan['blocks'] if b['track'] == 'desktop')
        self.assertEqual(observed['workload'], 'p3-desktop-observation-v8')
        legacy = dict(desktop.SPEC_V6, version='p3-desktop-observation-v7',
                      scene_method='native-desktop-scene-v3')
        self.assertEqual(desktop.SPECS[legacy['version']], legacy)
        staging = dict(format='rgb888', frames_per_action=12, write='after-action',
                       fdatasync='session-end', png='after-teardown')
        self.assertEqual(observed['measurement_spec'], dict(legacy, version=desktop.VERSION, capture_staging=staging))
        campaign.planned_block_request(plan, observed['id'], observed['target'], verify_current=True)
        self.old(observed, legacy)
        with self.assertRaisesRegex(BenchError, 'installed instrument'):
            campaign.planned_block_request(plan, observed['id'], observed['target'], verify_current=True)

    def test_archive_binds_native_scene_method_to_observation_version(self):
        ready = dict(event='scene-ready', protocol='wayland', width=640, height=360)
        for version in desktop.EXTENDED_VERSIONS:
            scene_v3 = version in (desktop.SPEC_V7['version'], desktop.VERSION)
            expected = 'native-desktop-scene-v3' if scene_v3 else 'native-desktop-scene-v2'
            for method in ('native-desktop-scene-v2', 'native-desktop-scene-v3'):
                state = dict(source(1, 1), method=method)
                with self.subTest(version=version, method=method):
                    if method == expected:
                        self.assertEqual(desktop.sources_audit([ready, state], desktop.SCENE, UID, method=version), [state])
                    else:
                        with self.assertRaisesRegex(BenchError, 'method changed'):
                            desktop.sources_audit([ready, state], desktop.SCENE, UID, method=version)

    def test_detector_and_observation_intervals_are_independent(self):
        current_detector = (desktop.SPEC_V5, desktop.SPEC_V6, desktop.SPEC_V7, desktop.SPEC)
        for spec in (desktop.SPEC_V2, desktop.SPEC_V3, desktop.SPEC_V4, *current_detector):
            version = spec['version']
            expected = desktop.DETECTOR if spec in current_detector else desktop.LEGACY_DETECTOR
            self.assertEqual(spec['pixel_audit'], expected)
            self.assertEqual(version in desktop.INTERVAL_VERSIONS,
                             spec in (desktop.SPEC_V4, *current_detector))
            self.assertEqual(version in desktop.WORKSPACE_VERSIONS, spec in current_detector)
            with patch.object(desktop, 'evidence') as read:
                reader = desktop.capture_reader(spec['pixel_audit'])
                reader('image.png', b'image', 'same-digest')
                reader('second.png', b'image', 'same-digest')
                self.assertEqual(read.call_count, 1)
                self.assertEqual(read.call_args.kwargs['detector'], expected)
        self.assertNotEqual(desktop.DETECTOR, desktop.LEGACY_DETECTOR)

    @staticmethod
    def old(block, spec=desktop.SPEC_V4):
        block.update(workload=spec['version'], measurement_spec=spec)

    def test_old_suites_are_readable_but_mixed_methods_are_rejected(self):
        for left, right in ((desktop.SPEC_V4, desktop.SPEC_V4), (desktop.SPEC_V5, desktop.SPEC_V5),
                            (desktop.SPEC_V6, desktop.SPEC_V6), (desktop.SPEC_V7, desktop.SPEC_V7),
                            (desktop.SPEC_V4, desktop.SPEC_V5), (desktop.SPEC_V5, desktop.SPEC_V6),
                            (desktop.SPEC_V6, desktop.SPEC_V7), (desktop.SPEC_V7, desktop.SPEC)):
            plan, _ = fixture(phases=['motion'])
            schedule = plan['execution']
            for matrix in (schedule['blocks'], plan['blocks']):
                observed = [b for b in matrix if b['track'] == 'desktop']
                self.assertEqual(len(observed), 2)
                self.old(observed[0], left)
                self.old(observed[1], right)
            schedule.pop('fingerprint')
            schedule['fingerprint'] = fingerprint(schedule)
            if left != right:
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
