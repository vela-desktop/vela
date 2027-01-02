# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Scheduled pointer movements and per-action B3 load qualification."""
import hashlib
from pathlib import Path
from threading import Event
import time
import unittest
from unittest.mock import MagicMock, Mock, patch

from test_contention import load_rows
from test_desktop import actions, frames
from test_desktop_v2 import PROFILE, UID, picture, source
from test_measurements import gpu_rows
from vela_bench import BenchError, desktop, desktop_base, series
from vela_bench.targets import measured


def sparse_motion(kind='drag', *, spacing=750, offset=95):
    rows, inputs = frames('drag'), actions('drag')
    start = [80, 80, 640, 360]
    path = desktop.pointer_path(start, PROFILE, kind)
    for i, command in enumerate([path[0], 'down', *path[1:], 'up']):
        inputs[i].update(command=command, action_id=i+1)
    # The first capture can straddle the first displacement. Sample the window
    # at the start of each capture, with immediate updates after each receipt.
    for i, row in enumerate(rows):
        if i >= 2:
            begin = inputs[1]['after_monotonic_ns'] + (offset + (i-2)*spacing) * 1_000_000
            row.update(begin_monotonic_ns=begin, end_monotonic_ns=begin+10_000_000)
        step = sum(move['after_monotonic_ns'] <= row['begin_monotonic_ns'] for move in inputs[2:-1])
        growth = round(120 * step / 9) if kind == 'resize' else 0
        x = 80 + (18 * step if kind == 'drag' else 0)
        row['markers'][0].update(x=x+16, y=96)
        row['rectangles'] = {str(desktop.SCENE): [x, 80, 640+growth, 360+growth]}
    release = rows[-1]['end_monotonic_ns'] + 1
    inputs[-1].update(before_monotonic_ns=release, after_monotonic_ns=release+1)
    return rows, inputs


class PointerTiming(unittest.TestCase):
    def assert_endpoint_only(self, metrics):
        self.assertEqual(metrics['movement_observation'], 'endpoint-only')
        self.assertGreaterEqual(metrics['distance_pixels'], 80)
        for field in ('first_observed_response_lower_ms', 'first_observed_response_upper_ms',
                      'first_observed_stable_state_lower_ms', 'first_observed_stable_state_upper_ms',
                      'unchanged_adjacent_observations', 'longest_observed_unchanged_interval_upper_ms'):
            self.assertIsNone(metrics[field])

    def test_slow_capture_uses_real_intervals_and_preserves_sampled_trajectories(self):
        for spacing, offset, observed in ((600, 95, True), (625, 95, False), (750, 95, False), (750, 175, True)):
            with self.subTest(spacing=spacing, offset=offset):
                rows, inputs = sparse_motion(spacing=spacing, offset=offset)
                result = desktop_base.action_metrics(rows, inputs, 'drag')
                if observed:
                    self.assertNotIn('movement_observation', result)
                    self.assertIsNotNone(result['first_observed_response_upper_ms'])
                else:
                    self.assert_endpoint_only(result)

    def test_first_displacement_can_be_pending_at_the_only_interior_capture(self):
        # A 20 ms display delay leaves the 5–15 ms capture at the origin.
        # With 750 ms spacing, the next capture sees only the destination.
        rows, inputs = sparse_motion(offset=105)
        immediate = desktop_base.action_metrics(rows, inputs, 'drag')
        self.assertEqual(immediate['first_observed_response_upper_ms'], 15)
        rows[2]['markers'] = rows[1]['markers']
        self.assert_endpoint_only(desktop_base.action_metrics(rows, inputs, 'drag'))
        # A read may sample anywhere in its interval. Once even its beginning
        # is a full step after the first receipt, a jump must be rejected.
        first = inputs[2]['after_monotonic_ns']
        threshold = first + desktop_base.POINTER['step_ms'] * 1_000_000
        rows[2].update(begin_monotonic_ns=threshold-1, end_monotonic_ns=threshold+10_000_000)
        self.assert_endpoint_only(desktop_base.action_metrics(rows, inputs, 'drag'))
        rows[2]['begin_monotonic_ns'] = threshold
        with self.assertRaisesRegex(BenchError, 'distinct window geometries'):
            desktop_base.action_metrics(rows, inputs, 'drag')

    def test_intermediate_position_cannot_mask_an_early_arrival_or_reversal(self):
        rows, inputs = sparse_motion(spacing=150, offset=140)
        measured = desktop_base.action_metrics(rows, inputs, 'drag')
        self.assertEqual(measured['first_observed_stable_state_upper_ms'], 650)
        # Departure from the destination, even when it was reached on time.
        rows[7]['markers'] = rows[1]['markers']
        with self.subTest(fault='reversal'), self.assertRaisesRegex(BenchError, 'after reaching the destination'):
            desktop_base.action_metrics(rows, inputs, 'drag')
        # Keep one intermediate geometry, then arrive 400 ms before the last move.
        for row in rows[3:]:
            row['markers'] = rows[-1]['markers']
        with self.subTest(fault='early'), self.assertRaisesRegex(BenchError, 'before the final pointer movement'):
            desktop_base.action_metrics(rows, inputs, 'drag')

    def test_arrival_and_departure_use_the_requested_position_not_the_final_sample(self):
        rows, inputs = sparse_motion(spacing=150, offset=140)
        # Both extremes are within two pixels of the request, four apart.
        for row in rows[6:]:
            row['markers'][0]['x'] -= 2
        previous = rows[5]['markers'][0]['x']
        rows[5]['markers'][0]['x'] = rows[1]['markers'][0]['x'] + 164
        with self.assertRaisesRegex(BenchError, 'before the final pointer movement'):
            desktop_base.action_metrics(rows, inputs, 'drag')
        # After arrival, moving from -1 to -3 leaves the requested destination
        # even though the window is only one pixel from its final position.
        rows[5]['markers'][0]['x'] = previous
        rows[6]['markers'][0]['x'] += 1
        rows[7]['markers'][0]['x'] -= 1
        with self.assertRaisesRegex(BenchError, 'after reaching the destination'):
            desktop_base.action_metrics(rows, inputs, 'drag')

    def test_settling_at_the_destination_is_neither_a_reversal_nor_a_pause(self):
        rows, inputs = sparse_motion(spacing=150, offset=140)
        for row in rows[7:9]:
            row['markers'][0]['x'] -= 1
        result = desktop_base.action_metrics(rows, inputs, 'drag')
        self.assertEqual(result['first_observed_stable_state_upper_ms'], 1100)
        self.assertEqual(result['unchanged_adjacent_observations'], 0)
        self.assertEqual(result['longest_observed_unchanged_interval_upper_ms'], 0)
        rows[-2]['markers'][0]['x'] -= 1
        with self.assertRaisesRegex(BenchError, 'stable window samples'):
            desktop_base.action_metrics(rows, inputs, 'drag')

        # One intermediate capture cannot quantify pauses, even if the
        # window settles through several slightly different positions.
        rows, inputs = sparse_motion(offset=140)
        rows[3]['markers'][0]['x'] += 1
        result = desktop_base.action_metrics(rows, inputs, 'drag')
        self.assertEqual(result['first_observed_response_upper_ms'], 50)
        self.assertIsNone(result['unchanged_adjacent_observations'])
        self.assertIsNone(result['longest_observed_unchanged_interval_upper_ms'])

    def test_captures_spanning_moves_do_not_hide_a_sampled_jump(self):
        rows, inputs = sparse_motion()
        # Capture starts before the first move and the next spans the last.
        last = inputs[-2]['before_monotonic_ns']
        rows[3].update(begin_monotonic_ns=last-5_000_000, end_monotonic_ns=last+5_000_000)
        self.assert_endpoint_only(desktop_base.action_metrics(rows, inputs, 'drag'))
        # A complete observation inside the trajectory still requires a third geometry.
        rows[3]['end_monotonic_ns'] = last
        for x in (rows[1]['markers'][0]['x'], rows[-1]['markers'][0]['x']):
            rows[3]['markers'][0]['x'] = x
            with self.assertRaisesRegex(BenchError, 'distinct window geometries'):
                desktop_base.action_metrics(rows, inputs, 'drag')

    def test_capture_spanning_all_moves_still_proves_a_later_reversal(self):
        rows, inputs = sparse_motion()
        rows[2]['end_monotonic_ns'] = inputs[-2]['after_monotonic_ns'] + 1
        rows[2]['markers'] = rows[-1]['markers']
        self.assert_endpoint_only(desktop_base.action_metrics(rows, inputs, 'drag'))
        rows[3]['markers'] = rows[1]['markers']
        with self.assertRaisesRegex(BenchError, 'destination'):
            desktop_base.action_metrics(rows, inputs, 'drag')

    def test_sparse_drag_requires_the_signed_destination_in_each_direction(self):
        for x, y, dx, dy in ((80, 80, 162, 0), (560, 80, -162, 0), (320, 24, 0, 162), (320, 336, 0, -162)):
            with self.subTest(direction=(dx, dy)):
                rows, inputs = sparse_motion()
                for i, row in enumerate(rows):
                    row['markers'][0].update(x=x+16+(dx if i >= 3 else 0), y=y+16+(dy if i >= 3 else 0))
                path = desktop_base.drag_path(rows[1]['markers'][0], 1280, 720)
                for event, command in zip(inputs, [path[0], 'down', *path[1:], 'up'], strict=True):
                    event['command'] = command
                self.assert_endpoint_only(desktop_base.action_metrics(rows, inputs, 'drag'))
                for row in rows[3:]:
                    row['markers'][0].update(x=x+16-dx, y=y+16-dy)
                with self.assertRaisesRegex(BenchError, 'destination'):
                    desktop_base.action_metrics(rows, inputs, 'drag')

    def test_endpoint_only_still_checks_path_tail_and_receipts(self):
        for fault in ('missed', 'unstable', 'early-release', 'late-move', 'missing-receipt', 'premature', 'reversed'):
            rows, inputs = sparse_motion()
            if fault == 'missed':
                for row in rows[3:]:
                    row['markers'][0]['x'] -= 18
            elif fault == 'unstable':
                rows[-2]['markers'][0]['x'] -= 18
            elif fault == 'early-release':
                inputs[-1]['before_monotonic_ns'] = rows[-1]['begin_monotonic_ns']
            elif fault == 'late-move':
                inputs[3]['after_monotonic_ns'] += 40_000_000
            elif fault == 'premature':
                rows[2]['markers'] = rows[-1]['markers']
            elif fault == 'reversed':
                rows[4]['markers'] = rows[1]['markers']
            else:
                del inputs[3]
            with self.subTest(fault=fault), self.assertRaises(BenchError):
                desktop_base.action_metrics(rows, inputs, 'drag')

    def test_slow_resize_and_loaded_drag_with_original_pixels_on_both_backends(self):
        reader = desktop.capture_reader()
        for kind in ('resize', 'drag'):
            name = 'window-resize' if kind == 'resize' else 'cpu-loaded-drag'
            rows, inputs = sparse_motion(kind)
            stream = [{'event': 'scene-ready', 'protocol': 'wayland', 'width': 640, 'height': 360},
                      source(1, 50_000_000),
                      {'event': 'resize-request' if kind == 'resize' else 'move-request',
                       'id': desktop.SCENE, 'accepted': True, 'monotonic_ns': 218_000_000}]
            if kind == 'resize':
                stream.append(source(2, 925_000_000, 760, 480))
            action = dict(id=name, kind=kind, captures=rows, injections=inputs)
            # Capture missed the entire trajectory. A one-pixel adjustment
            # at the requested destination cannot establish an intermediate.
            rows[3]['rectangles'][str(desktop.SCENE)][0 if kind == 'drag' else 3] += 1
            images = [picture(row['rectangles'][str(desktop.SCENE)]) for row in (rows[1], rows[3], rows[-1])]
            for target in ('vela', 'plasma'):
                files = {}
                for i, row in enumerate(rows):
                    filename = f'{target}-desktop-{name}-{i:02d}.png'
                    raw = files[filename] = images[0 if i < 3 else 1 if i == 3 else 2]
                    digest = hashlib.sha256(raw).hexdigest()
                    row.update(reader(None, raw, digest), backend=measured(target).capture,
                               image_file=filename, image_sha256=digest)
                # The last unchanged image may straddle the displacement or
                # be captured just after it, before the next display update.
                for offset in (-5, 5):
                    begin = inputs[2]['before_monotonic_ns'] + offset * 1_000_000
                    rows[2].update(begin_monotonic_ns=begin, end_monotonic_ns=begin+10_000_000)
                    with self.subTest(kind=kind, target=target, offset=offset), patch.object(
                            desktop_base, 'image_bytes', side_effect=lambda path: files[path.name]):
                        result = desktop.metrics(action, Path('synthetic'), target, PROFILE, {'scene': stream}, UID,
                                                 pixel_reader=reader)
                        self.assert_endpoint_only(result)

    def test_unsampled_load_cannot_create_a_paired_timing_delta(self):
        normal = desktop_base.action_metrics(frames('drag'), actions('drag'), 'drag')
        sparse = desktop_base.action_metrics(*sparse_motion(), 'drag')
        panel = desktop_base.action_metrics(frames(), actions(), 'launcher-open')
        reference = [dict(id=f'{mode}-{condition}-{name}', metrics=normal if name == 'drag' else panel)
                     for mode in desktop.SPEC['loads'] for condition in ('control', 'loaded')
                     for name in ('launcher', 'launcher-close', 'drag')]
        observations = [dict(a, metrics=sparse) if a['id'] == 'cpu-loaded-drag' else a for a in reference]
        pairs = desktop.paired_effects(observations)
        for key in ('first_observed_response_ms', 'first_observed_stable_state_ms'):
            self.assertIsNone(pairs['cpu']['drag'][key]['loaded_minus_control_bounds'])
        result = dict(actions=observations, spec=desktop.SPEC, paired_effects=pairs)
        block = dict(status='complete', track='desktop', phase='slow-apps', target='vela',
                     repetition=1, audit={'desktop_observation': result})
        gaps = []
        measured_rows = series.statistics_by_block([block], gaps=gaps)
        missing = [g for g in gaps if g['scenario'] == 'cpu-loaded-drag']
        self.assertEqual(len(missing), 4)
        self.assertTrue(all('trajectory' in g['reason'] for g in missing))
        self.assertEqual(sum(g['scenario'] == 'cpu-drag' for g in gaps), 3)
        baseline = dict(result, actions=reference, paired_effects=desktop.paired_effects(reference))
        compared = series.statistics_by_block([dict(block, target='plasma', audit={'desktop_observation': baseline})])
        deltas, omitted = series.contrasts(compared, measured_rows, 'plasma', 'vela', 1)
        self.assertEqual(len([r for r in omitted if r['scenario'] == 'cpu-drag']), 3)
        self.assertEqual({r['metric'] for r in deltas if r['scenario'] == 'cpu-drag'},
                         {'loaded_minus_control/maximum_capture_gap_ms'})

    def test_same_immediate_response_at_different_capture_rates(self):
        for spacing in (100, 110, 300, 500):
            with self.subTest(spacing=spacing):
                captures, inputs = frames('drag'), actions('drag')
                moves = inputs[2:-1]
                for i, frame in enumerate(captures[2:], 1):
                    begin = (200 + i * spacing) * 1_000_000
                    frame.update(begin_monotonic_ns=begin, end_monotonic_ns=begin + 10_000_000)
                    step = sum(move['after_monotonic_ns'] <= begin for move in moves)
                    frame['markers'][0]['x'] = 32 + 18 * step
                release = captures[-1]['end_monotonic_ns'] + 1
                inputs[-1].update(before_monotonic_ns=release, after_monotonic_ns=release+1)
                result = desktop_base.action_metrics(captures, inputs, 'drag')
                self.assertEqual(result['first_observed_response_lower_ms'], 0)
                self.assertLessEqual(result['first_observed_response_upper_ms'], spacing+10)
                self.assertIsNotNone(result['first_observed_stable_state_upper_ms'])
                self.assertEqual(result['unchanged_adjacent_observations'], None if spacing == 500 else 0)
                self.assertEqual(result['longest_observed_unchanged_interval_upper_ms'], None if spacing == 500 else 0)
                data = {'actions': [{'id': 'window-drag', 'metrics': result}], 'spec': desktop.SPEC}
                block = dict(status='complete', track='desktop', phase='motion', target='vela',
                             repetition=1, audit={'desktop_observation':data})
                gaps = []
                series.statistics_by_block([block], gaps=gaps)
                expected = {'unchanged_adjacent_observations', 'longest_observed_unchanged_interval_upper_ms'}
                self.assertEqual({gap['metric'] for gap in gaps}, expected if spacing == 500 else set())

    def test_wrong_final_step_unstable_tail_and_missed_deadline(self):
        for fault in ('missed', 'direction', 'unsettled', 'late', 'early', 'release', 'premature'):
            with self.subTest(fault=fault), self.assertRaises(BenchError):
                captures, inputs = frames('drag'), actions('drag')
                if fault == 'missed':
                    for row in captures[-3:]:
                        row['markers'][0]['x'] -= 18
                elif fault == 'direction':
                    for row in captures[-3:]:
                        row['markers'][0].update(x=32, y=194)
                elif fault == 'unsettled':
                    captures[-2]['markers'][0]['x'] -= 18
                elif fault in ('late', 'early'):
                    for key in ('before_monotonic_ns', 'after_monotonic_ns'):
                        inputs[5][key] += 40_000_000 if fault == 'late' else -1
                elif fault == 'release':
                    inputs[-1].update(before_monotonic_ns=1_190_000_000, after_monotonic_ns=1_191_000_000)
                else:
                    captures[2]['markers'][0]['x'] += 18
                desktop_base.action_metrics(captures, inputs, 'drag')

    def test_historical_drag_replay_keeps_press_timing_and_capture_pacing(self):
        captures, inputs = frames('drag'), actions('drag')
        for i, move in enumerate(inputs[2:-1], 2):
            stamp = captures[i]['end_monotonic_ns'] + 1
            move.update(before_monotonic_ns=stamp, after_monotonic_ns=stamp+1)
        legacy = desktop_base.action_metrics(captures, inputs, 'drag', scheduled=False)
        self.assertEqual(legacy['first_observed_response_lower_ms'], 84)
        self.assertEqual(legacy['first_observed_response_upper_ms'], 195)
        with self.assertRaisesRegex(BenchError, 'monotonic schedule'):
            desktop_base.action_metrics(captures, inputs, 'drag')

    def test_motion_continues_while_captures_wait_and_errors_release_the_button(self):
        commands = [event['command'] for event in actions('drag')]
        path = [commands[0], *commands[2:-1]]
        for failure in (None, 'capture', 'inject'):
            sent, reached = [], Event()
            def pulse(command, *, cancelled=None):
                sent.append(command)
                if command == path[2] and failure == 'inject':
                    reached.set()
                    raise BenchError('inject')
                if command == path[-1]:
                    reached.set()
                return {'after_monotonic_ns': time.monotonic_ns()}
            def receive(index):
                if index == 2:
                    if failure == 'capture':
                        raise BenchError('capture')
                    self.assertTrue(reached.wait(3))
            def run():
                desktop_base.capture_samples(receive, [], lambda rows: desktop_base.pointer_motion(pulse, path), True)
            if failure:
                with self.assertRaisesRegex(BenchError, failure):
                    run()
            else:
                run()
                self.assertEqual(sent, commands)
            self.assertEqual(sent[-1], 'up')
            self.assertEqual(sent.count('up'), 1)

    def test_missing_press_receipt_still_releases_and_keeps_the_original_failure(self):
        path = [event['command'] for event in actions('drag') if event['command'].startswith('point ')]
        for fault in ('down', 'capture', 'cancel', 'up'):
            sent = []

            def pulse(command, *, cancelled=None):
                sent.append(command)
                if command == 'up':
                    raise BenchError('up')
                if command == 'down' and fault == 'down':
                    raise BenchError('down')
                return {'after_monotonic_ns': time.monotonic_ns()}

            with self.subTest(fault=fault), patch.object(desktop_base, 'move_deadlines', return_value=()):
                failure = KeyboardInterrupt if fault == 'cancel' else BenchError
                with self.assertRaisesRegex(failure, '^' + fault + '$') as raised:
                    with desktop_base.pointer_motion(pulse, path[:1]):
                        if fault in ('capture', 'cancel'):
                            raise failure(fault)
                self.assertEqual(sent, [path[0], 'down', 'up'])
                if fault != 'up':
                    self.assertEqual(raised.exception.__notes__, ['Pointer release failed: up'])

    def test_delayed_move_receipt_cannot_be_recorded_as_a_release(self):
        keyboard, receipts = Mock(), []
        stream = desktop_base.DesktopInput(keyboard)
        stream.next = Mock(side_effect=[{'action_id': 1}, BenchError('deadline'), {'action_id': 2}])
        def pulse(command):
            return stream.pulse(command, {}, lambda: None, receipts)
        pulse('down')
        with self.assertRaisesRegex(BenchError, 'deadline'):
            pulse('point 1 2')
        self.assertIsNone(pulse('up'))
        with self.assertRaisesRegex(BenchError, 'no confirmed receipt'):
            pulse('down')
        self.assertEqual(receipts, [{'action_id': 1, 'command': 'down'}])
        self.assertEqual(stream.next.call_count, 2)
        self.assertEqual([call.args[0] for call in keyboard.stdin.write.call_args_list],
                         [b'down\n', b'point 1 2\n', b'up\n'])

    def test_capture_failure_during_seat_check_suppresses_pending_move_before_release(self):
        path = [event['command'] for event in actions('drag') if event['command'].startswith('point ')]
        entered, stop, cancelled = Event(), Event(), Event()
        def guard():
            if len(controller.active_injections) == 2 and not entered.is_set():
                entered.set()
                if stop.wait(3):
                    cancelled.set()

        controller = desktop.Controller(None, {'before_input': guard}, MagicMock(), 'vela', None, None,
                                        self.fail, None, {})
        controller.active_injections = []
        controller.keyboard = Mock()
        controller.input_lines = desktop_base.DesktopInput(controller.keyboard)
        controller.input_lines.next = Mock(side_effect=lambda _: {'after_monotonic_ns': time.monotonic_ns()})
        with patch.object(desktop_base, 'Event', return_value=stop), self.assertRaisesRegex(BenchError, 'capture'):
            with desktop_base.pointer_motion(controller.pulse, path):
                self.assertTrue(entered.wait(3))
                raise BenchError('capture')
        self.assertTrue(cancelled.is_set())
        expected = [path[0], 'down', 'up']
        self.assertEqual([row['command'] for row in controller.active_injections], expected)
        self.assertEqual([call.args[0] for call in controller.keyboard.stdin.write.call_args_list],
                         [(command + '\n').encode() for command in expected])


class LoadWindows(unittest.TestCase):
    def actions(self):
        result = [{'id': name, 'kind': kind, 'captures': [{'begin_monotonic_ns': start * 1_000_000_000},
                                                          {'end_monotonic_ns': (start+2) * 1_000_000_000}]}
                  for name, kind, start in [('launcher', 'launcher-open', 1), ('launcher-close', 'launcher-close', 4),
                                            ('drag', 'drag', 7)]]
        moves = actions('drag')
        for move in moves:
            for key in ('before_monotonic_ns', 'after_monotonic_ns'):
                move[key] += 7_000_000_000
        moves[-1].update(before_monotonic_ns=9_001_000_000, after_monotonic_ns=9_002_000_000)
        result[-1]['injections'] = moves
        return result

    def test_capture_tail_cannot_hide_a_producer_stalled_through_the_drag(self):
        for mode in ('explicit', 'implicit'):
            rows = gpu_rows(mode, frames=65)
            rows[0]['desktop_static'] = True
            with self.subTest(mode=mode):
                desktop.load_evidence(rows, mode, self.actions(), 1001)
                # The drag runs from 7.316 to 7.917 s. Jobs before and after
                # it satisfy the broader 7–9 s capture window and 2 s gap cap.
                for row in rows:
                    if row.get('frame', 0) >= 47 or row['event'] == 'producer-summary':
                        for key in row:
                            if key.endswith('monotonic_ns'):
                                row[key] += 1_500_000_000
                with self.assertRaisesRegex(BenchError, 'drag:.*GPU work'):
                    desktop.load_evidence(rows, mode, self.actions(), 1001)
                # Reading an old job late does not establish work during the drag.
                next(r for r in rows if r['event'] == 'gpu-complete' and r['frame'] == 46)[
                    'observed_monotonic_ns'] = 7_500_000_000
                with self.assertRaisesRegex(BenchError, 'drag:.*GPU work'):
                    desktop.load_evidence(rows, mode, self.actions(), 1001)
                legacy = desktop.load_evidence(rows, mode, self.actions(), 1001, method=desktop.SPEC_V7['version'])
                self.assertNotIn('actions', legacy)

    def test_contention_must_overlap_motion_even_with_sparse_counters(self):
        for mode in ('cpu', 'gpu'):
            with self.subTest(mode=mode):
                # Only one pair spans the gesture. 905 ms of work in the
                # 2 s capture window is enough to pass either aggregate gate.
                rows = [r for r in load_rows(mode) if r.get('sequence') != 15]
                for row in rows:
                    if row.get('sequence', 0) >= 16:
                        row['sequence'] -= 1
                        row['chunks' if mode == 'cpu' else 'jobs'] -= 199
                        row[mode + '_time_ns'] -= 895_000_000
                        if mode == 'gpu' and row['sequence'] == 15:
                            row['last_submit_ns'] = 7_995_000_000
                if mode == 'gpu':
                    rows[-1].update(submitted=5801, completed=5801)
                desktop.observed_load_metrics(rows, mode, [7_000_000_000, 9_000_000_000], 1001, capture=True)
                with self.assertRaisesRegex(BenchError, 'drag:.*work'):
                    desktop.load_evidence(rows, mode, self.actions(), 1001)

                # Two samples inside the gesture are unnecessary if the
                # measured work cannot fit entirely before and after it.
                for row in rows:
                    if row.get('sequence', 0) >= 15:
                        row[mode + '_time_ns'] += 500_000_000
                        row['chunks' if mode == 'cpu' else 'jobs'] += 100
                if mode == 'gpu':
                    rows[-1].update(submitted=5901, completed=5901)
                desktop.load_evidence(rows, mode, self.actions(), 1001)

    def test_cpu_work_after_the_drag_can_fit_in_the_clock_read_gap(self):
        actions = self.actions()
        moves = actions[-1]['injections']
        # A single pair spans the drag. The trailing clock read takes 1 us.
        # All work fits before and after the gesture, up to the last ns.
        outside = (moves[2]['after_monotonic_ns'] - 7_000_000_000
                   + 8_000_001_000 - moves[-2]['before_monotonic_ns'])
        rows = [r for r in load_rows() if r.get('sequence') != 15]
        for row in rows:
            if row.get('sequence') == 14:
                # The earlier read could have happened at the very start.
                row['observed_monotonic_ns'] += 500
            if row.get('sequence', 0) >= 16:
                row['sequence'] -= 1
                row['cpu_time_ns'] += outside - 900_000_000
                if row['sequence'] == 15:
                    row['observed_monotonic_ns'] += 1_000
        with self.assertRaisesRegex(BenchError, 'drag:.*CPU work'):
            desktop.load_evidence(rows, 'cpu', actions, 1001)
        for row in rows:
            if row.get('sequence') == 15:
                row['observed_monotonic_ns'] -= 1
        desktop.load_evidence(rows, 'cpu', actions, 1001)
        for row in rows:
            row.pop('observed_monotonic_ns', None)
        desktop.load_evidence(rows, 'cpu', actions, 1001, method=desktop.SPEC_V7['version'])
        with self.assertRaisesRegex(BenchError, 'observed_monotonic_ns'):
            desktop.load_evidence(rows, 'cpu', actions, 1001)

    def test_aggregate_cannot_hide_a_weak_drag_load(self):
        for mode in ('cpu', 'gpu', 'explicit', 'implicit'):
            with self.subTest(mode=mode):
                if mode in ('explicit', 'implicit'):
                    rows = gpu_rows(mode, frames=65)
                    rows[0]['desktop_static'] = True
                    for row in rows:
                        if row['event'] == 'gpu-complete' and row['submitted_monotonic_ns'] >= 7_000_000_000:
                            row['gpu_duration_ms'] = 45
                else:
                    rows = load_rows(mode)
                    key = 'cpu_time_ns' if mode == 'cpu' else 'gpu_time_ns'
                    for row in rows:
                        if key in row and row['sequence'] > 14:
                            row[key] = 14 * 450_000_000 + (row['sequence']-14)*5_000_000
                legacy = desktop.load_evidence(rows, mode, self.actions(), 1001, method=desktop.SPEC_V7['version'])
                self.assertNotIn('actions', legacy)
                with self.assertRaisesRegex(BenchError, 'drag:'):
                    desktop.load_evidence(rows, mode, self.actions(), 1001)

    def test_samples_outside_the_action_cannot_make_up_for_low_interior_work(self):
        for kind in ('cpu', 'gpu'):
            rows = load_rows(kind)
            actions = self.actions()
            actions[-1]['captures'][0]['begin_monotonic_ns'] = 7_450_000_000
            actions[-1]['captures'][-1]['end_monotonic_ns'] = 8_550_000_000
            for row in rows:
                if row.get('sequence', 0) >= 16:
                    missed = min(row['sequence'] - 15, 2)
                    # Preserve valid counter advances. Only 10 ms of work per
                    # 500 ms interval falls inside the action.
                    row['chunks' if kind == 'cpu' else 'jobs'] -= missed * 98
                    row[kind + '_time_ns'] -= missed * 440_000_000
            if kind == 'gpu':
                rows[-1].update(submitted=5804, completed=5804)
            desktop.observed_load_metrics(rows, kind, [7_450_000_000, 8_550_000_000], 1001,
                                          capture=True, method=desktop.SPEC_V7['version'])
            with self.subTest(kind=kind), self.assertRaisesRegex(BenchError, 'drag:'):
                desktop.load_evidence(rows, kind, actions, 1001)

    def test_verified_actions_keep_their_own_sample_windows(self):
        sample = desktop.load_evidence(load_rows('cpu'), 'cpu', self.actions(), 1001)
        self.assertEqual(sample['window_monotonic_ns'], [1_000_000_000, 9_000_000_000])
        self.assertEqual(set(sample['actions']), {'launcher', 'launcher-close', 'drag'})
        self.assertEqual(sample['actions']['drag']['window_monotonic_ns'], [7_000_000_000, 9_000_000_000])
        rows = gpu_rows(frames=65)
        rows[0]['desktop_static'] = True
        sample = desktop.load_evidence(rows, 'explicit', self.actions(), 1001)
        drag = sample['actions']['drag']['metrics']
        self.assertNotIn('submitted', drag)
        self.assertEqual(drag['gpu_duration_ms']['samples'], 13)
