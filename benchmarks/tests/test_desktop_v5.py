# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Versioned desktop evidence, disposable motion setup and campaign replay."""
import hashlib
import os
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import lab
from test_desktop import frames
from test_desktop_v2 import PROFILE, UID, picture, source
from test_suite import fixture
from vela_bench import BenchError, campaign, desktop, suite
from vela_bench.archive import atomic_json
from vela_bench.discovery import file_hash
from vela_bench.host import Layout
from vela_bench.model import fingerprint
from vela_bench.pixels import png_bytes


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


class WorkspaceTransitions(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        blank = png_bytes(1280, 720, b'\x08\x10\x18' * (1280 * 720))
        rect = [80, 80, 640, 360]
        images = {'blank': blank, 'scene': picture(rect), 'peer': picture(rect, desktop.PEER),
                  'shifted': picture([88, 80, 640, 360])}
        cls.images = {key: (raw, desktop.evidence(None, raw=raw)) for key, raw in images.items()}

    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.reader = desktop.capture_reader(desktop.DETECTOR)
        scene = [dict(event='scene-ready', protocol='wayland', width=640, height=360),
                 source(1, 1), source(2, 230_000_000, active=False)]
        self.out = self.action('workspace-out', 'workspace-second-plasma', 1, scene)
        self.back = self.action('workspace-back', 'workspace-first-plasma', 2, [*scene, source(3, 2_230_000_000)])

    def frame(self, action, index, image):
        row = action['captures'][index]
        raw, meta = self.images[image]
        name = f"plasma-desktop-{action['id']}-{row['index']:02d}.png"
        (self.root / name).write_bytes(raw)
        row.update(meta, backend='kwin-screenshot2-v1', image_file=name, image_sha256=hashlib.sha256(raw).hexdigest())

    def action(self, kind, command, number, scene):
        offset = (number - 1) * 2_000_000_000
        injection = dict(event='injected', command=command, action_id=number,
                         before_monotonic_ns=offset + 211_000_000, after_monotonic_ns=offset + 212_000_000)
        state = dict(event='workspace-state', schema=1, target='plasma', uid=UID, count=2, current_index=2 - number,
                     names=['Main', 'Other'], ids=['a', 'b'], stable_ids=True, begin_monotonic_ns=str(offset + 1_220_000_000))
        action = dict(id=kind, kind=kind, captures=frames(), injections=[injection],
                      workspace_after=state, source_streams={'scene': scene})
        for i, row in enumerate(action['captures']):
            row['begin_monotonic_ns'] += offset
            row['end_monotonic_ns'] += offset
            visible = (i < 2) == (kind == 'workspace-out')
            self.frame(action, i, 'scene' if visible else 'blank')
        return action

    def measure(self, action, method=desktop.VERSION):
        return desktop.metrics(action, self.root, 'plasma', PROFILE, action['source_streams'], UID,
                               pixel_reader=self.reader if method == desktop.VERSION else None, method=method)

    def test_return_already_visible_before_shortcut_only_passes_historical_method(self):
        self.frame(self.back, 0, 'scene')
        self.frame(self.back, 1, 'scene')
        scene = self.back['source_streams']['scene']
        for state in scene[1:]:
            state['method'] = 'native-desktop-scene-v2'
        old = self.measure(self.back, desktop.SPEC_V4['version'])
        for state in scene[1:]:
            state['method'] = desktop.SPEC['scene_method']
        self.assertIsNone(old['first_observed_response_upper_ms'])
        with self.assertRaisesRegex(BenchError, 'visible on the second desktop'):
            self.measure(self.back)

    def test_both_samples_at_each_endpoint_are_required(self):
        # A peer in the same position keeps the coarse grid below its response threshold.
        for action in (self.out, self.back):
            for row in action['captures']:
                if not row['markers']:
                    self.frame(action, row['index'], 'peer')
            self.assertIsNone(self.measure(action)['first_observed_response_upper_ms'])
        for action, index in ((self.out, 0), (self.out, -2), (self.back, 0), (self.back, -2)):
            with self.subTest(kind=action['kind'], index=index):
                visible = (index == 0) == (action is self.out)
                self.frame(action, index, 'peer' if visible else 'scene')
                with self.assertRaisesRegex(BenchError, 'visible'):
                    self.measure(action)
                self.frame(action, index, 'scene' if visible else 'peer')

    def test_return_must_continue_the_native_scene_even_with_identical_pixels(self):
        for action in (self.out, self.back):
            self.assertEqual(self.measure(action)['first_observed_response_upper_ms'], 99)
        desktop.check_workspace_pair(self.out, self.back)
        scene = self.back['source_streams']['scene']
        self.back['source_streams']['scene'] = [dict(row, pid=77) if 'pid' in row else row for row in scene]
        self.measure(self.back)
        with self.assertRaisesRegex(BenchError, 'same identified scene'):
            desktop.check_workspace_pair(self.out, self.back)

    def test_return_must_settle_at_original_position(self):
        self.frame(self.back, -1, 'shifted')
        with self.assertRaisesRegex(BenchError, 'marker moved'):
            self.measure(self.back)
        self.frame(self.back, -2, 'shifted')
        self.measure(self.back)
        with self.assertRaisesRegex(BenchError, 'same identified scene'):
            desktop.check_workspace_pair(self.out, self.back)

    def test_native_scene_must_exist_before_the_first_capture(self):
        self.out['source_streams']['scene'][1]['monotonic_ns'] = 220_000_000
        with self.assertRaisesRegex(BenchError, 'No source state'):
            self.measure(self.out)


class HistoricalDesktopMethods(unittest.TestCase):
    def test_archive_binds_native_scene_method_to_observation_version(self):
        ready = dict(event='scene-ready', protocol='wayland', width=640, height=360)
        for version in desktop.EXTENDED_VERSIONS:
            expected = 'native-desktop-scene-v3' if version == desktop.VERSION else 'native-desktop-scene-v2'
            for method in ('native-desktop-scene-v2', 'native-desktop-scene-v3'):
                state = dict(source(1, 1), method=method)
                with self.subTest(version=version, method=method):
                    if method == expected:
                        self.assertEqual(desktop.sources_audit([ready, state], desktop.SCENE, UID, method=version), [state])
                    else:
                        with self.assertRaisesRegex(BenchError, 'method changed'):
                            desktop.sources_audit([ready, state], desktop.SCENE, UID, method=version)

    def test_detector_and_observation_intervals_are_independent(self):
        for spec in (desktop.SPEC_V2, desktop.SPEC_V3, desktop.SPEC_V4, desktop.SPEC_V5, desktop.SPEC_V6, desktop.SPEC):
            version = spec['version']
            expected = desktop.DETECTOR if spec in (desktop.SPEC_V5, desktop.SPEC_V6, desktop.SPEC) else desktop.LEGACY_DETECTOR
            self.assertEqual(spec['pixel_audit'], expected)
            self.assertEqual(version in desktop.INTERVAL_VERSIONS,
                             spec in (desktop.SPEC_V4, desktop.SPEC_V5, desktop.SPEC_V6, desktop.SPEC))
            self.assertEqual(version in desktop.WORKSPACE_VERSIONS, spec in (desktop.SPEC_V5, desktop.SPEC_V6, desktop.SPEC))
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
                            (desktop.SPEC_V6, desktop.SPEC_V6), (desktop.SPEC_V4, desktop.SPEC_V5),
                            (desktop.SPEC_V5, desktop.SPEC_V6), (desktop.SPEC_V6, desktop.SPEC)):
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
