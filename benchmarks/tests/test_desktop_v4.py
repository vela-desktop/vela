# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Coarse timing, load validation and private desktop evidence lifetimes."""
import hashlib
from io import BytesIO
import os
from pathlib import Path
import subprocess
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

import desktop_integration as private
from test_contention import load_rows
from test_desktop import frames
from test_desktop_v2 import PROFILE, UID, picture, source
from test_measurements import gpu_rows
from vela_bench import BenchError, desktop, series
from vela_bench.archive import atomic_json, read_json
from vela_bench.host import Layout
from vela_bench.pixels import png_bytes, png_rgb


def receipt(command, start, index=1):
    return {'event': 'injected', 'command': command, 'action_id': index,
            'before_monotonic_ns': start*1_000_000, 'after_monotonic_ns': (start+1)*1_000_000}


class ObservationTiming(unittest.TestCase):
    def test_sample_intervals_include_both_clock_uncertainties_and_keep_v3(self):
        rows = frames('baseline')
        pulses = [receipt('launcher', 211)]
        for row in rows[5:]:
            row['tiles'][:20] = [0xffffff]*20
        for row in rows[5:7]:
            row['tiles'][20:40] = [0xffffff]*20
        current = desktop.visual_timing(rows, pulses)
        base = desktop.legacy.action_metrics(rows, pulses, 'launcher-open', intervals=True)
        for result in (current, base):
            self.assertEqual([result['first_observed_response_'+side+'_ms'] for side in ('lower', 'upper')], [288, 399])
            self.assertEqual([result['first_observed_stable_state_'+side+'_ms'] for side in ('lower', 'upper')], [488, 599])
        for version in (desktop.SPEC_V2, desktop.SPEC_V3):
            old = desktop.visual_timing(rows, pulses, method=version['version'])
            self.assertEqual(old['first_observed_response_lower_ms'], 0)
            self.assertNotIn('first_observed_stable_state_lower_ms', old)

    def test_movement_timing_excludes_prepress_samples_and_includes_pauses(self):
        rows = frames('baseline')
        press = receipt('down', 320)
        for row, x in zip(rows, (0, 0, 500, 0, 20, 40, 40, 40, 50, 60, 70, 80)):
            row['position'] = (x, 0)
        result = desktop.legacy.movement_timing(rows, press, lambda row: row['position'])
        self.assertEqual(result['first_observed_response_lower_ms'], 79)
        self.assertEqual(result['first_observed_response_upper_ms'], 190)
        self.assertIsNone(result['first_observed_stable_state_upper_ms'])
        self.assertEqual(result['unchanged_adjacent_observations'], 2)
        self.assertEqual(result['longest_observed_unchanged_interval_upper_ms'], 210)

    def test_restore_begins_at_the_second_injection_and_requires_maximized_pixels(self):
        rows = frames('baseline')
        for i, row in enumerate(rows):
            maximized = 2 <= i <= 6
            row['rectangles'] = {str(desktop.SCENE): [0, 0, 1280, 720] if maximized else [80, 80, 640, 360]}
            if maximized:
                row['tiles'] = [0xffffff]*576
        action = {'id':'restore', 'kind':'restore', 'captures':rows,
                  'injections':[receipt('maximize', 211), receipt('restore', 711, 2)]}
        streams = {'scene':[{'event':'scene-ready','protocol':'wayland','width':640,'height':360},
                            source(1,1), dict(source(2,250_000_000,1280,720),maximized=True), source(3,730_000_000)]}
        with patch.object(desktop, 'validate_frames', side_effect=lambda rows,*args:rows):
            result = desktop.metrics(action, Path('/unused'), 'vela', PROFILE, streams, UID, check_pixels=False)
            self.assertEqual(result['first_observed_response_upper_ms'], 99)
            self.assertEqual(result['changed_tiles'][6:8], [0, 576])
            rows[6]['rectangles'] = {}
            with self.assertRaisesRegex(BenchError, 'identified maximized'):
                desktop.metrics(action, Path('/unused'), 'vela', PROFILE, streams, UID, check_pixels=False)

    def test_menu_close_needs_visible_change_and_return_of_focus(self):
        rows = frames('baseline')
        for row in rows:
            row['rectangles'] = {}
        for row in rows[:2]:
            row['tiles'][:7] = [0xffffff]*7
        action = {'id':'window-menu-close', 'kind':'menu-close', 'captures':rows, 'injections':[receipt('escape',211)]}
        streams = {'scene':[{'event':'scene-ready','protocol':'wayland','width':640,'height':360},
                            source(1,1,active=False), source(2,230_000_000)]}
        with patch.object(desktop, 'validate_frames', side_effect=lambda rows,*args:rows):
            result = desktop.metrics(action, Path('/unused'), 'vela', PROFILE, streams, UID, check_pixels=False)
            self.assertEqual(result['first_observed_response_upper_ms'], 99)
            for row in rows[:2]:
                row['tiles'] = [0]*576
            with self.assertRaisesRegex(BenchError, 'visibly closed'):
                desktop.metrics(action, Path('/unused'), 'vela', PROFILE, streams, UID, check_pixels=False)

    def test_input_order_is_checked_across_actions(self):
        actions = [{'id':'launcher', 'captures':frames(), 'injections':[receipt('launcher',211)]},
                   {'id':'close', 'captures':frames(), 'injections':[receipt('escape',2211,2)]}]
        for row in actions[1]['captures']:
            for key in ('begin_monotonic_ns','end_monotonic_ns'):
                row[key] += 2_000_000_000
        desktop.legacy.check_input_sequence(actions)
        actions[1]['injections'][0]['action_id'] = 1
        with self.assertRaisesRegex(BenchError, 'input sequence'):
            desktop.legacy.check_input_sequence(actions)

    def test_small_menu_cannot_disappear_before_escape_or_stay_open_after_it(self):
        opened, closed = frames('baseline'), frames('baseline')
        for row in [*opened[2:], *closed[:2]]:
            row['tiles'][:7] = [0xffffff]*7
        desktop.legacy.check_panel_pair(opened, closed, 4)
        closed[-1]['tiles'] = opened[-1]['tiles']
        with self.assertRaisesRegex(BenchError, 'closed baseline'):
            desktop.legacy.check_panel_pair(opened, closed, 4)
        closed[1]['tiles'] = [0]*576
        with self.assertRaisesRegex(BenchError, 'before Escape'):
            desktop.legacy.check_panel_pair(opened, closed, 4)


class PanelMotion(unittest.TestCase):
    def setUp(self):
        opened, closed = frames(), frames('baseline')
        for row in [*opened, *closed]:
            row['rectangles'] = {}
        for row in closed:
            row['begin_monotonic_ns'] += 2_000_000_000
            row['end_monotonic_ns'] += 2_000_000_000
        for row in closed[:2]:
            row['tiles'][:20] = [0xffffff]*20
        scene = [{'event':'scene-ready','protocol':'wayland','width':640,'height':360},
                 source(1,1), source(2,230_000_000,active=False)]
        self.opened = {'id':'panel-open', 'kind':'launcher-open', 'captures':opened,
                       'injections':[receipt('launcher',211)], 'source_streams':{'scene':scene}}
        self.closed = {'id':'panel-close', 'kind':'launcher-close', 'captures':closed,
                       'injections':[receipt('escape',2211,2)],
                       'source_streams':{'scene':[*scene, source(3,2_230_000_000)]}}

    def metrics(self, action, method=desktop.VERSION):
        with patch.object(desktop, 'validate_frames', side_effect=lambda rows,*args:rows):
            return desktop.metrics(action, Path('/unused'), 'vela', PROFILE, action['source_streams'], UID,
                                   check_pixels=False, method=method)

    def test_load_launcher_requires_focus_exchange_without_panel_statistics(self):
        for action, suffix in ((self.opened, 'launcher'), (self.closed, 'launcher-close')):
            action['id'] = 'gpu-loaded-' + suffix
            self.assertNotIn('panel_transition', self.metrics(action))
            action['source_streams']['scene'] = action['source_streams']['scene'][:2]
            with self.assertRaisesRegex(BenchError, 'exchange native focus'):
                self.metrics(action)
            scene = action['source_streams']['scene']
            scene[1] = dict(scene[1], method='native-desktop-scene-v2')
            with self.assertRaisesRegex(BenchError, 'exchange native focus'):
                self.metrics(action, desktop.SPEC_V6['version'])
            for spec in (desktop.SPEC_V4, desktop.SPEC_V5):
                self.assertNotIn('panel_transition', self.metrics(action, spec['version']))

    def test_load_drag_must_continue_the_restored_scene(self):
        drag = {'captures':frames(), 'source_streams':{'scene':list(self.closed['source_streams']['scene'])}}
        desktop.check_load_scene(self.opened, self.closed, drag)
        drag['source_streams']['scene'] = self.opened['source_streams']['scene']
        with self.assertRaisesRegex(BenchError, 'Launcher and drag'):
            desktop.check_load_scene(self.opened, self.closed, drag)
        drag['source_streams'] = self.closed['source_streams']
        drag['captures'][1]['markers'][0]['x'] += 10
        with self.assertRaisesRegex(BenchError, 'Launcher and drag'):
            desktop.check_load_scene(self.opened, self.closed, drag)

    def test_insufficient_panel_statistics_are_separate_in_new_summaries_only(self):
        self.opened['metrics'] = self.metrics(self.opened)
        for spec in (desktop.SPEC_V4, desktop.SPEC_V5, desktop.SPEC_V6, desktop.SPEC):
            gaps = []
            data = {'actions':[self.opened], 'spec':spec}
            block = dict(status='complete', track='desktop', phase='motion', target='vela',
                         repetition=1, audit={'desktop_observation':data})
            series.statistics_by_block([block], gaps=gaps)
            missing = [g['metric'] for g in gaps]
            self.assertEqual(missing.count('longest_observed_unchanged_interval_upper_ms'), 1)
            self.assertEqual(missing.count('unchanged_adjacent_observations'), int(spec in (desktop.SPEC_V6, desktop.SPEC)))

    def test_direct_or_single_sample_transitions_have_no_pause_estimate(self):
        desktop.check_motion_panel(self.opened, self.closed)
        for action in (self.opened, self.closed):
            for count in (0, 1):
                if count:
                    action['captures'][2]['tiles'][:20] = [0x808080]*20
                result = self.metrics(action)
                self.assertEqual(result['first_observed_response_upper_ms'], 99)
                self.assertEqual(result['first_observed_stable_state_upper_ms'], 99 + count*100)
                self.assertEqual(result['panel_transition']['status'], 'insufficient-temporal-resolution')
                self.assertIsNone(result['longest_observed_unchanged_interval_upper_ms'])
                self.assertIsNone(result['unchanged_adjacent_observations'])
                self.assertIsNone(result['missed_refreshes'])
                self.assertFalse(result['fine_grained_motion'])

    def test_ignores_background_changes_and_stable_suffix_when_measuring_repeats(self):
        rows = self.opened['captures']
        rows[2]['tiles'] = [0]*576
        for i, row in enumerate(rows[2:6], 2):
            row['tiles'][20*i:20*i+20] = [0xffffff]*20
        for row in rows[3:6]:
            row['tiles'][:20] = [0x404040]*20
        result = self.metrics(self.opened)
        self.assertEqual(result['first_observed_response_lower_ms'], 88)
        self.assertEqual(result['first_observed_response_upper_ms'], 199)
        self.assertEqual(result['first_observed_stable_state_upper_ms'], 499)
        self.assertEqual(result['panel_transition']['endpoint_tile_count'], 20)
        self.assertEqual(result['panel_transition']['transient_indices'], [3,4,5])
        self.assertEqual(result['panel_transition']['status'], 'sampled')
        self.assertEqual(result['unchanged_adjacent_observations'], 2)
        self.assertEqual(result['longest_observed_unchanged_interval_upper_ms'], 210)

    def test_distinct_transients_allow_zero_but_slow_drift_cannot_extend_a_repeat(self):
        rows = self.opened['captures']
        for i, row in enumerate(rows[2:5]):
            row['tiles'][:20] = [0x404040]*20
            row['tiles'][:i*6] = [0x909090]*(i*6)
        result = self.metrics(self.opened)
        self.assertEqual(result['unchanged_adjacent_observations'], 2)
        self.assertEqual(result['longest_observed_unchanged_interval_upper_ms'], 110)
        rows[3]['tiles'][:20] = [0x202020]*20
        result = self.metrics(self.opened)
        self.assertEqual(result['unchanged_adjacent_observations'], 0)
        self.assertEqual(result['longest_observed_unchanged_interval_upper_ms'], 0)

    def test_reopened_panel_uses_original_pixels_even_after_a_file_is_rehashed(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            path = root/'source.png'
            path.write_bytes(picture([80,80,640,360]))
            width, height, rgb = png_rgb(path)
            variants = []
            for color in (None, 128, 255):
                if color is not None:
                    rgb[-80*width*3:] = bytes([color])*80*width*3
                    path.write_bytes(png_bytes(width, height, rgb))
                variants.append((path.read_bytes(), desktop.evidence(path)))

            def measure(action):
                return desktop.metrics(action, root, 'plasma', PROFILE, action['source_streams'], UID)

            for action, sequence in ((self.opened, [0]*2+[1]*2+[2]*8), (self.closed, [2]*2+[0]*10)):
                for row, variant in zip(action['captures'], sequence):
                    raw, meta = variants[variant]
                    name = f"plasma-desktop-{action['id']}-{row['index']:02d}.png"
                    (root/name).write_bytes(raw)
                    row.update(meta, backend='kwin-screenshot2-v1', image_file=name,
                               image_sha256=hashlib.sha256(raw).hexdigest())
            self.assertEqual(measure(self.opened)['longest_observed_unchanged_interval_upper_ms'], 110)
            self.assertIsNone(measure(self.closed)['longest_observed_unchanged_interval_upper_ms'])
            desktop.check_motion_panel(self.opened, self.closed)
            row = self.closed['captures'][2]
            raw = variants[1][0]
            (root/row['image_file']).write_bytes(raw)
            row['image_sha256'] = hashlib.sha256(raw).hexdigest()
            with self.assertRaisesRegex(BenchError, 'original pixels'):
                measure(self.closed)

    def test_rejects_focus_change_missing_or_before_stimulus_and_unrelated_scene(self):
        for stamp in (210_500_000, 1_300_000_000):
            self.opened['source_streams']['scene'][-1]['monotonic_ns'] = stamp
            with self.assertRaisesRegex(BenchError, 'native focus'):
                self.metrics(self.opened)
        self.opened['source_streams']['scene'][-1]['monotonic_ns'] = 230_000_000
        self.closed['source_streams']['scene'][-1]['monotonic_ns'] = 2_210_500_000
        with self.assertRaisesRegex(BenchError, 'native focus'):
            self.metrics(self.closed)
        self.closed['source_streams']['scene'] = [dict(s,pid=77) if 'pid' in s else s
                                                for s in self.closed['source_streams']['scene']]
        with self.assertRaisesRegex(BenchError, 'same identified scene'):
            desktop.check_motion_panel(self.opened, self.closed)

    def test_panel_is_required_only_by_the_current_motion_matrix(self):
        actions = [{'id':'window-resize' if kind=='resize' else kind, 'kind':kind, 'captures':frames(),
                    'source_streams':{}} for kind in desktop.SPEC_V3['motion'][1:]]
        with tempfile.TemporaryDirectory() as temporary, patch.object(
                desktop, 'metrics', side_effect=BenchError('reached metrics')):
            for spec in (desktop.SPEC_V2, desktop.SPEC_V3, desktop.SPEC_V4, desktop.SPEC):
                saved = {'spec':spec, 'method':spec['version'], 'phase':'motion', 'uid':UID, 'status':'passed',
                         'failures':[], 'family_complete':False, 'uinput_cleanup':'passed', 'actions':actions}
                atomic_json(Path(temporary)/'vela-desktop.json', saved)
                message = 'matrix incomplete' if spec['version'] in desktop.INTERVAL_VERSIONS else 'reached metrics'
                with self.assertRaisesRegex(BenchError, message):
                    desktop.audit_observation(temporary, 'vela', PROFILE, 'motion')
            saved['actions'] = [self.opened, self.closed, *actions]
            atomic_json(Path(temporary)/'vela-desktop.json', saved)
            with self.assertRaisesRegex(BenchError, 'reached metrics'):
                desktop.audit_observation(temporary, 'vela', PROFILE, 'motion')


class WorkspaceFixture(unittest.TestCase):
    def setUp(self):
        self.initial = {'event':'workspace-state','schema':1,'target':'plasma','uid':UID,'current_index':0,
                        'names':['Desktop 1'],'ids':['first'],'count':1,'begin_monotonic_ns':'100','stable_ids':True}
        self.pair = dict(self.initial, count=2, ids=['first','added'], names=['Desktop 1','Vela benchmark fixture'])
        self.prepared = dict(self.pair, created_id='added')
        self.c = Mock(record={'uid':UID})
        self.result = {'failures':[]}

    def test_failed_switch_restores_and_removes_only_the_new_workspace(self):
        second = dict(self.pair, current_index=1)
        self.c.workspace.side_effect = [self.initial, self.prepared, second, self.pair, self.initial]
        self.c.simple.side_effect = BenchError('capture failed')
        with patch.object(desktop.time, 'sleep'), self.assertRaisesRegex(BenchError, 'capture failed'):
            desktop.workspace_actions(self.c, 'plasma', self.result)
        self.c.pulse.assert_called_once_with('workspace-first-plasma')
        self.c.workspace.assert_called_with('remove', 'added')
        self.assertEqual(self.result['workspace_restored'], self.initial)

    def test_unacknowledged_or_replaced_workspace_is_left_untouched(self):
        for failed in (False, True):
            with self.subTest(failed=failed):
                workspace = self.c.workspace = Mock()
                workspace.side_effect = [self.initial, BenchError('creation failed') if failed else self.prepared,
                                         dict(self.pair, ids=['first','replacement'])]
                with self.assertRaisesRegex(BenchError, 'creation failed' if failed else 'topology changed'):
                    desktop.workspace_actions(self.c, 'plasma', self.result)
                self.assertFalse(any(call.args[:1] == ('remove',) for call in workspace.call_args_list))
        self.assertIn('topology changed', self.result['failures'][0])

    def test_existing_second_workspace_is_never_removed(self):
        original = dict(self.pair, names=['Main','Other'])
        self.c.workspace.return_value = original
        desktop.workspace_actions(self.c, 'plasma', self.result)
        self.assertTrue(all(not call.args for call in self.c.workspace.call_args_list))
        self.assertEqual(self.result['workspace_restored'], original)

    def test_creation_receipt_must_be_for_the_added_desktop(self):
        for reported in (self.pair, dict(self.pair, created_id='first'), dict(self.pair, created_id='other')):
            with self.subTest(reported=reported):
                self.c.workspace = Mock(side_effect=[self.initial, reported, self.pair])
                with self.assertRaisesRegex(BenchError, 'creation receipt'):
                    desktop.workspace_actions(self.c, 'plasma', self.result)
                self.c.start.assert_not_called()
                self.assertEqual([call.args for call in self.c.workspace.call_args_list], [(), ('create',), ()])

    def test_cleanup_error_alone_fails_and_does_not_replace_a_switch_error(self):
        for failed in (False, True):
            with self.subTest(failed=failed):
                self.c.workspace = Mock(side_effect=[self.initial, self.prepared, self.pair, BenchError('remove failed')])
                self.c.simple.side_effect = BenchError('switch failed') if failed else None
                with self.assertRaisesRegex(BenchError, 'switch failed' if failed else 'Workspace cleanup: remove failed'):
                    desktop.workspace_actions(self.c, 'plasma', self.result)
                self.c.workspace.assert_called_with('remove', 'added')
                self.assertNotIn('workspace_restored', self.result)
        self.assertEqual(self.result['failures'], ['Workspace cleanup: remove failed'])

    def test_preset_workspace_is_untouched_if_active_or_switch_back_fails(self):
        second = dict(self.pair, current_index=1)
        self.c.workspace.return_value = second
        with self.assertRaisesRegex(BenchError, 'workspace one'):
            desktop.workspace_actions(self.c, 'plasma', self.result)
        self.c.workspace.assert_called_once_with()
        self.c.start.assert_not_called()
        self.c.workspace = Mock(side_effect=[self.pair, self.pair, second])
        self.c.simple.side_effect = BenchError('switch failed')
        with patch.object(desktop.time, 'monotonic', side_effect=[0, 3]), self.assertRaisesRegex(BenchError, 'switch failed'):
            desktop.workspace_actions(self.c, 'plasma', self.result)
        self.c.pulse.assert_called_once_with('workspace-first-plasma')
        self.assertTrue(all(not call.args for call in self.c.workspace.call_args_list))
        self.assertIn('Workspace cleanup', self.result['failures'][0])

    def test_vela_requires_preconfigured_pair_and_only_reads_state(self):
        for stable in (True, False):
            with self.subTest(stable=stable):
                ids = ['42','179'] if stable else ['0','1']
                initial = dict(self.initial, target='vela', stable_ids=stable, ids=ids[:1])
                self.c.workspace = Mock(return_value=initial)
                self.c.start.reset_mock()
                with self.assertRaisesRegex(BenchError, 'preconfigured'):
                    desktop.workspace_actions(self.c, 'vela', self.result)
                self.c.workspace.assert_called_once_with()
                self.c.start.assert_not_called()
                pair = dict(self.pair, target='vela', stable_ids=stable, ids=ids)
                self.c.workspace = Mock(return_value=pair)
                desktop.workspace_actions(self.c, 'vela', self.result)
                self.assertTrue(all(not call.args for call in self.c.workspace.call_args_list))
                self.assertEqual(self.result['workspace_restored'], pair)

    def test_replay_distinguishes_historical_and_stable_id_evidence(self):
        before, prepared = (dict(value) for value in (self.initial, self.pair))
        for value in (before, prepared):
            del value['stable_ids']
            desktop.workspace_audit(value, 'plasma', UID)
        desktop.check_fixture(before, prepared)
        with self.assertRaisesRegex(BenchError, 'identity evidence'):
            desktop.check_fixture(before, prepared, require_identity=True)
        for value in (dict(self.pair, stable_ids=False), dict(self.pair, target='vela'),
                      dict(self.pair, target='vela', stable_ids=False, ids=['0','3']),
                      dict(self.pair, stable_ids=1), self.prepared):
            with self.subTest(value=value), self.assertRaises(BenchError):
                desktop.workspace_audit(value, value['target'], UID)
        positional = dict(self.pair, target='vela', stable_ids=False, ids=['0','1'])
        self.assertFalse(desktop.same_workspaces(positional, dict(positional, stable_ids=True)))

    def test_positional_ids_match_every_workspace_up_to_the_adapter_limit(self):
        ids = [str(index) for index in range(32)]
        state = dict(self.initial, target='vela', stable_ids=False, count=32, current_index=31,
                     ids=ids, names=['Desktop ' + item for item in ids])
        desktop.workspace_audit(state, 'vela', UID)
        for invalid in (ids[:-2] + ['31', '30'], ids[:-1] + ['031']):
            with self.subTest(tail=invalid[-2:]), self.assertRaisesRegex(BenchError, 'ID provenance'):
                desktop.workspace_audit(dict(state, ids=invalid), 'vela', UID)
        for invalid in (dict(state, count=31, current_index=0, names=state['names'][:-1]),
                        dict(state, count=33, ids=ids + ['32'], names=state['names'] + ['Extra'])):
            with self.subTest(count=invalid['count']), self.assertRaisesRegex(BenchError, 'topology'):
                desktop.workspace_audit(invalid, 'vela', UID)

    def test_controller_cannot_send_unowned_removals_or_mutate_vela(self):
        c = desktop.Controller.__new__(desktop.Controller)
        c.host, c.layout, c.record = Mock(), Layout(Path('/private')), {'uid':UID,'gid':UID}
        c.host.run.return_value.stdout = '{}'
        c.target = 'vela'
        for args in (('create',), ('remove','2')):
            with self.assertRaisesRegex(BenchError, 'read-only'):
                c.workspace(*args)
        c.target = 'plasma'
        for args in (('remove',), ('remove',''), ('remove','bad id'), ('create','id')):
            with self.assertRaises(BenchError):
                c.workspace(*args)
        c.host.run.assert_not_called()
        c.workspace('remove', '{123-abc}')
        self.assertEqual(c.host.run.call_args.args[0][-4:], ['--workspace','plasma','remove','{123-abc}'])


class ObservedLoads(unittest.TestCase):
    def test_interval_subtraction_preserves_overlap_missing_evidence_and_history(self):
        actions = []
        for mode in desktop.SPEC['loads']:
            for condition, lo, hi in (('control',10,130), ('loaded',70,210)):
                for name in ('launcher','launcher-close','drag'):
                    actions.append({'id':f'{mode}-{condition}-{name}', 'metrics':{
                        'first_observed_response_lower_ms':lo, 'first_observed_response_upper_ms':hi,
                        'first_observed_stable_state_lower_ms':None, 'first_observed_stable_state_upper_ms':None,
                        'maximum_capture_gap_ms':hi+20, 'longest_observed_unchanged_interval_upper_ms':lo}})
        result = desktop.paired_effects(actions)['explicit']['drag']
        self.assertEqual(result['first_observed_response_ms']['loaded_minus_control_bounds'], [-60,200])
        self.assertIsNone(result['first_observed_stable_state_ms']['loaded_minus_control_bounds'])
        self.assertEqual(result['maximum_capture_gap_ms']['loaded_minus_control'], 80)
        self.assertEqual(result['longest_observed_unchanged_interval_upper_ms'], {'control':10,'loaded':70})
        old = desktop.paired_effects(actions, method=desktop.SPEC_V3['version'])['explicit']['drag']
        self.assertEqual(old['first_observed_response_upper_ms']['loaded_minus_control'], 80)

    def test_desktop_producer_requires_static_pixels_and_pending_fences(self):
        window = [400_000_000,1_400_000_000]
        for mode in ('explicit','implicit'):
            rows = gpu_rows(mode)
            rows[0]['desktop_static'] = True
            metric = desktop.observed_load_metrics(rows, mode, window, UID, capture=True)
            self.assertEqual(metric['gpu_duration_ms']['p50'], 150)
            rows[2]['fence_pending'] = False
            with self.assertRaisesRegex(BenchError, 'fence'):
                desktop.observed_load_metrics(rows, mode, window, UID, capture=True)
            rows[2]['fence_pending'] = True
            rows[0]['desktop_static'] = False
            with self.assertRaisesRegex(BenchError, 'static'):
                desktop.observed_load_metrics(rows, mode, window, UID, capture=True)

    def test_current_load_rejects_stalled_workers_even_with_good_overall_progress(self):
        window = [1_000_000_000,12_000_000_000]
        rows = load_rows('cpu')
        baseline = next(row for row in rows if row.get('worker')==0 and row['sequence']==6)
        for row in rows:
            if row.get('worker')==0 and 6 < row['sequence'] < 13:
                row.update(chunks=baseline['chunks'], cpu_time_ns=baseline['cpu_time_ns'])
        with self.assertRaisesRegex(BenchError, 'stalled'):
            desktop.observed_load_metrics(rows, 'cpu', window, UID, capture=True)
        for spec in (desktop.SPEC_V2, desktop.SPEC_V3):
            old = desktop.observed_load_metrics(rows, 'cpu', window, UID, capture=spec==desktop.SPEC_V3,
                                                method=spec['version'])
            self.assertEqual(old['capture'], spec==desktop.SPEC_V3)


class PrivateEvidence(unittest.TestCase):
    def test_isolated_socket_rejects_an_inherited_display_or_non_headless_vela(self):
        directory = Path('/private/evidence')
        env = {'XDG_RUNTIME_DIR':'/private/runtime', 'WAYLAND_DISPLAY':'wayland-0', 'WLR_BACKENDS':'headless'}
        with patch.object(Path, 'is_socket', return_value=True):
            self.assertEqual(private.private_socket(directory, 'vela', env), Path('/private/runtime/wayland-0'))
            for change in ({'WAYLAND_SOCKET':'3'}, {'WAYLAND_DISPLAY':'/other/wayland-0'}, {'WLR_BACKENDS':'drm'}):
                with self.subTest(change=change), self.assertRaisesRegex(BenchError, 'private compositor'):
                    private.private_socket(directory, 'vela', dict(env, **change))
            with self.assertRaisesRegex(BenchError, 'private compositor'):
                private.private_socket(directory, 'plasma', env)

    def test_private_mode_binds_actual_refresh_and_records_fixture_limits(self):
        outputs = [{'name':'HEADLESS-1','enabled':True,'scale':1,'modeWidth':1920,
                    'modeHeight':1080,'refreshMhz':59940}]
        scope = private.private_scope('vela','slow-apps',outputs,UID)
        self.assertEqual(scope['profile']['mode']['refresh_mhz'],59940)
        self.assertEqual(scope['cpu_load_max_cores'],2)
        self.assertFalse(scope['kernel_uinput'])
        self.assertFalse(scope['performance_comparison_available'])
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            atomic_json(root/'development-scope.json',scope)
            outputs[0]['refreshMhz'] = 60000
            atomic_json(root/'outputs.json',outputs)
            with self.assertRaisesRegex(RuntimeError,'saved output'):
                private.audit_private(root,'vela','slow-apps')

    def test_stalled_shell_does_not_skip_other_owned_cleanup(self):
        shell, activities = Mock(), Mock()
        shell.wait.side_effect = subprocess.TimeoutExpired('shell',3)
        with self.assertRaisesRegex(RuntimeError,'cleanup failed'):
            private.stop_owned([shell,activities])
        self.assertEqual(shell.wait.call_count,2)
        activities.wait.assert_called_once()

    def test_clean_kwin_exit_alone_cannot_pass_a_missing_child_result(self):
        process = Mock(pid=999999, wait=Mock(return_value=0))
        with (patch.dict(os.environ, {'VELA_P3_EVIDENCE':'', 'VELA_P3_KWIN':'/custom/kwin',
                                     'VELA_P3_DBUS_RUN':'/custom/dbus-run-session',
                                     'VELA_KBUILDSYCOCA':'/custom/cache', 'VELA_PLASMASHELL':'/custom/shell'}),
              patch.object(private, 'prepare_tools'), patch.object(private.desktop, 'prepare_scene'),
              patch.object(private, 'activity_manager', return_value='/fixture/kactivitymanagerd'),
              patch.object(private.subprocess, 'Popen', return_value=process) as start, patch.object(private.os, 'killpg'),
              self.assertRaisesRegex(BenchError, 'controller-complete')):
            private.plasma('motion')
        self.assertEqual(start.call_args.args[0][:3], ['/custom/dbus-run-session', '--', '/custom/kwin'])
        self.assertEqual(start.call_args.kwargs['env']['VELA_PLASMASHELL'], '/custom/shell')
        self.assertEqual(start.call_args.kwargs['env']['VELA_KBUILDSYCOCA'], '/custom/cache')

    def test_motion_controller_starts_plasma_shell_and_counts_the_base_drag(self):
        services = [Mock(), Mock(poll=Mock(return_value=None))]
        result = {'base':{'actions':[{}]}, 'actions':[{}]*9}
        with (tempfile.TemporaryDirectory() as temporary, patch.object(private, 'private_socket'),
              patch.dict(os.environ, {'VELA_KACTIVITYMANAGERD':'/fixture/kactivitymanagerd',
                                      'VELA_PLASMASHELL':'/custom/shell','VELA_KBUILDSYCOCA':'/custom/cache'}),
              patch.object(private.subprocess, 'Popen', side_effect=services) as spawn,
              patch.object(private.subprocess, 'run') as cache, patch.object(private.time, 'sleep'),
              patch.object(private, 'tool'), patch.object(private, 'check', return_value=result),
              patch.object(private, 'stop_owned') as stop, patch('builtins.print')):
            private.plasma_child(temporary, 'motion')
            self.assertEqual([call.args[0] for call in spawn.call_args_list],
                             [['/fixture/kactivitymanagerd'], ['/custom/shell','--no-respawn']])
            self.assertEqual(cache.call_args.args[0], ['/custom/cache','--noincremental'])
            stop.assert_called_once_with(list(reversed(services)))
            self.assertEqual(read_json(Path(temporary)/'controller-complete.json')['actions'], 10)

    def test_private_export_skips_home_tools_and_symlinks(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            incoming, output = root/'evidence', root/'copied'
            layout = Layout(incoming)
            layout.home.mkdir(parents=True)
            layout.helper.parent.mkdir(parents=True)
            layout.helper.write_text('fixture')
            (incoming/'vela-desktop-link.png').symlink_to(layout.helper)
            selected = ['outputs.json', 'renderer.json', 'vela-desktop.json', 'vela-desktop-base.json', 'vela-desktop-load-explicit.jsonl',
                        'vela-desktop-window-drag-00.png', 'development-scope.json', 'controller-complete.json']
            for name in selected:
                (incoming/name).write_text('evidence')
            with patch.dict(os.environ, VELA_P3_EVIDENCE=str(output)):
                private.save_evidence(incoming, 'vela')
            self.assertEqual({p.name for p in output.iterdir()}, set(selected))

    def test_offline_private_audit_binds_session_target_profile_and_uid(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            scope = {'target':'vela', 'phase':'motion', 'uid':UID, 'physical_acceptance':False,
                     'input':'fixture', 'profile':PROFILE, 'real_user_manager':True}
            atomic_json(root/'development-scope.json', scope)
            with patch.object(desktop, 'audit_observation', return_value={'uid':UID}) as audit:
                private.audit_private(root, 'vela', 'motion')
                audit.assert_called_once_with(root,'vela',PROFILE,'motion')
                with self.assertRaisesRegex(RuntimeError,'scope'):
                    private.audit_private(root,'plasma','motion')
                audit.return_value = {'uid':UID+1}
                with self.assertRaisesRegex(RuntimeError,'UID'):
                    private.audit_private(root,'vela','motion')

    def test_capture_keeps_first_input_and_original_failure_when_second_pulse_and_stop_fail(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            c = desktop.Controller(Mock(), {'uid':UID,'gid':UID}, root, 'vela', Layout(root),
                                   dict(PROFILE,primary='HEADLESS-1'), lambda:None, None, {'actions':[]})
            self.addCleanup(c.errors.close)
            c.keyboard = SimpleNamespace(stdin=BytesIO())
            c.input_lines = Mock()
            c.input_lines.next.side_effect = [receipt('point',211), BenchError('input interrupted')]
            frame = {'rectangles':{str(desktop.SCENE):[80,80,640,360]}, 'end_monotonic_ns':210_000_000}
            with (patch.object(desktop, 'Lines') as capture, patch.object(desktop, 'validate_frames'),
                  patch.object(desktop, 'stop_process', side_effect=subprocess.TimeoutExpired('capture', 5)),
                  patch.object(desktop, 'stop_instrument', side_effect=BenchError('unit stop failed'))):
                capture.return_value.next.side_effect = [frame, frame]
                with self.assertRaisesRegex(BenchError,'input interrupted'):
                    c.pointer('window-resize','resize')
            action = c.result['actions'][0]
            self.assertEqual(len(action['injections']),1)
            self.assertTrue(action['injections'][0]['command'].startswith('point '))
            self.assertIn('input interrupted',action['error'])
            self.assertIn('unit stop failed',action['cleanup_error'])
            self.assertIn('timed out',action['cleanup_error'])

    def test_producer_log_survives_failed_stop_and_interrupted_ui(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            controller = SimpleNamespace(record={'uid':UID,'gid':UID}, layout=Layout(root), directory=root,
                                         target='vela', host=Mock(), start=Mock(), result={'actions':[],'failures':[]})
            stream = [{'event':'producer-presented','frame':1}]
            with (patch.object(desktop, 'Lines') as lines, patch.object(desktop, 'stop_process') as stop,
                  patch.object(desktop, 'ui_actions',side_effect=BenchError('no UI')),
                  patch.object(desktop, 'stop_instrument',side_effect=BenchError('stop failed'))):
                lines.return_value.next.side_effect = [stream[0], {'event':'producer-summary'}]
                lines.return_value.records = stream
                with self.assertRaisesRegex(BenchError,'no UI'):
                    desktop.loaded(controller, 'explicit')
            stop.assert_called_once()
            self.assertIn('stop failed',controller.result['failures'][0])
            self.assertEqual(read_json(root/'vela-desktop-load-explicit.jsonl'),stream[0])
