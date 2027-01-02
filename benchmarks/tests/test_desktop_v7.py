# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""P3 native window transitions, load evidence, workspace ownership and cleanup."""
import hashlib
from io import BytesIO
import os
from pathlib import Path
import subprocess
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

from test_contention import load_rows
from test_desktop import frames
from test_desktop_v2 import PROFILE, UID, picture, source
from test_measurements import gpu_rows
from vela_bench import BenchError, desktop, desktop_base, series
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
        base = desktop_base.action_metrics(rows, pulses, 'launcher-open')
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
        result = desktop_base.movement_timing(rows, press, lambda row: row['position'])
        self.assertEqual(result['first_observed_response_lower_ms'], 79)
        self.assertEqual(result['first_observed_response_upper_ms'], 190)
        self.assertIsNone(result['first_observed_stable_state_upper_ms'])
        self.assertEqual(result['unchanged_adjacent_observations'], 2)
        self.assertEqual(result['longest_observed_unchanged_interval_upper_ms'], 210)

    def test_restore_begins_at_the_second_injection_and_requires_maximized_pixels(self):
        rows = frames('baseline')
        for i, row in enumerate(rows):
            # Maximize and restore have different delays. Measuring the
            # first change since the setup key would give 99 ms, not 199.
            maximized = 2 <= i <= 7
            row['rectangles'] = {str(desktop.SCENE): [0, 0, 1280, 720] if maximized else [80, 80, 640, 360]}
            if maximized:
                row['tiles'] = [0xffffff]*576
        action = {'id':'restore', 'kind':'restore', 'captures':rows,
                  'injections':[receipt('maximize', 211), receipt('restore', 711, 2)]}
        streams = {'scene':[{'event':'scene-ready','protocol':'wayland','width':640,'height':360},
                            source(1,1), dict(source(2,250_000_000,1280,720),maximized=True), source(3,830_000_000)]}
        with patch.object(desktop, 'validate_frames', side_effect=lambda rows,*args:rows):
            result = desktop.metrics(action, Path('/unused'), 'vela', PROFILE, streams, UID, check_pixels=False)
            self.assertEqual(result['first_observed_response_lower_ms'], 88)
            self.assertEqual(result['first_observed_response_upper_ms'], 199)
            self.assertEqual(result['changed_tiles'][6:9], [0, 0, 576])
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
        desktop_base.check_input_sequence(actions)
        actions[1]['injections'][0]['action_id'] = 1
        with self.assertRaisesRegex(BenchError, 'input sequence'):
            desktop_base.check_input_sequence(actions)

    def test_small_menu_cannot_disappear_before_escape_or_stay_open_after_it(self):
        opened, closed = frames('baseline'), frames('baseline')
        for row in [*opened[2:], *closed[:2]]:
            row['tiles'][:7] = [0xffffff]*7
        desktop_base.check_panel_pair(opened, closed, 4)
        closed[-1]['tiles'] = opened[-1]['tiles']
        with self.assertRaisesRegex(BenchError, 'closed baseline'):
            desktop_base.check_panel_pair(opened, closed, 4)
        closed[1]['tiles'] = [0]*576
        with self.assertRaisesRegex(BenchError, 'before Escape'):
            desktop_base.check_panel_pair(opened, closed, 4)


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
            desktop.workspace_audit(value, 'plasma', UID, require_identity=False)
            with self.assertRaisesRegex(BenchError, 'identity evidence'):
                desktop.workspace_audit(value, 'plasma', UID)
        desktop.check_fixture(before, prepared, require_identity=False)
        with self.assertRaisesRegex(BenchError, 'identity evidence'):
            desktop.check_fixture(before, prepared)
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


class CleanupEvidence(unittest.TestCase):
    def test_capture_keeps_first_input_and_original_failure_when_second_pulse_and_stop_fail(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            c = desktop.Controller(Mock(), {'uid':UID,'gid':UID}, root, 'vela', Layout(root),
                                   dict(PROFILE,primary='HEADLESS-1'), lambda:None, None, {'actions':[]})
            self.addCleanup(c.errors.close)
            c.keyboard = SimpleNamespace(stdin=BytesIO())
            c.input_lines = desktop_base.DesktopInput(c.keyboard)
            c.input_lines.next = Mock(side_effect=[receipt('point',211), BenchError('input interrupted'),
                                                   receipt('down',212,2)])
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
            self.assertEqual(c.input_lines.next.call_count, 2)
            self.assertEqual(c.keyboard.stdin.getvalue().splitlines()[-2:], [b'down', b'up'])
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
        desktop.check_fixture(pair, pair, require_identity=False)
        with self.assertRaisesRegex(BenchError, 'identity'):
            desktop.check_fixture(pair, pair)
        pair['stable_ids'] = False
        desktop.check_fixture(pair, pair)
        pair['names'][1] = 'Different'
        with self.assertRaisesRegex(BenchError, 'disposable workspace'):
            desktop.check_fixture(pair, pair)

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

    def test_workspace_receipts_require_identity_from_v5_onwards(self):
        del self.out['workspace_after']['stable_ids']
        for revision in (desktop.SPEC_V4, desktop.SPEC_V5, desktop.SPEC_V6, desktop.SPEC):
            with self.subTest(method=revision['version']):
                for state in self.out['source_streams']['scene'][1:]:
                    state['method'] = revision['scene_method']
                if revision is desktop.SPEC_V4:
                    self.measure(self.out, revision['version'])
                else:
                    with self.assertRaisesRegex(BenchError, 'identity evidence'):
                        self.measure(self.out, revision['version'])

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

    def test_observation_rejects_previous_scene_protocol(self):
        stream = self.out['source_streams']['scene']
        stream[1]['method'] = 'native-desktop-scene-v2'
        with self.assertRaisesRegex(BenchError, 'method changed'):
            self.measure(self.out)
