# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Fixed P3 actions and coarse output observations; no frame-level motion claims."""
import base64
from concurrent.futures import ThreadPoolExecutor
from contextlib import contextmanager
import hashlib
import os
from pathlib import Path
import re
import struct
import subprocess
from threading import Event
import time

from . import BenchError
from .archive import atomic_json, decode_json, read_json
from .calibration import Lines, stop_process
from .diagnostics import user_command, stop_instrument
from .pixels import image_bytes
from .targets import measured

VERSION = 'p3-desktop-base-v5'
PHASES = ('responsiveness', 'motion')
SCENE, LAUNCHED = 0x715000, 0x715001
MAX_PNG_BYTES = 12 * 1024 * 1024
# Base64 for a maximum-sized PNG plus the capture's JSON and detector data.
MAX_CAPTURE_RECORD_BYTES = ((MAX_PNG_BYTES + 2) // 3) * 4 + 256 * 1024
# Relative to the marker's top-left, not the window: the pointer must remain
# below the identity bits even when the capture contains a software cursor.
DRAG_GRIP = (220, 80)
SPEC_V4 = {'version': 'p3-desktop-base-v4', 'timing': 'sampled-intervals-v1',
        'drag_timing': 'identified-marker-from-button-press', 'capture_samples_per_action': 12, 'capture_interval_ms': 100,
        'launcher_warmup': 1, 'launcher_actions': 5, 'scene_size': [640, 360],
        'input': 'linux-uinput-fixed-desktop-v1', 'capture_scope': 'coarse-output-state-only',
        'fine_grained_motion': False, 'capture_fallback': False, 'changed_tiles_minimum': 12,
        'stable_tiles_maximum': 8, 'tile_grid': [32,18], 'tile_rgb_l1_threshold': 30,
        'drag_minimum_distance_pixels': 80, 'drag_maximum_distance_pixels':162, 'drag_pointer_steps':9}


# Pre-v4 archives used the original timing fields and detector.
LEGACY_SPEC = dict({k: v for k, v in SPEC_V4.items() if k not in ('timing', 'drag_timing')},
                   version='p3-desktop-observation-v1')
POINTER = dict(clock='CLOCK_MONOTONIC', first_move_after_press_ms=100, step_ms=75,
               maximum_lateness_ms=35, endpoint_tolerance_pixels=2, stable_tail_samples=2)
SPEC = dict(SPEC_V4, version=VERSION, drag_timing='identified-marker-from-first-move', pointer=POINTER)


def prepare_scene(layout, record):
    # Caller has stopped the UID and reset its profile. No live target can
    # replace these paths while the root worker creates its fixed fixture.
    parent = layout.home / '.local/share/applications'
    parent.mkdir(parents=True)
    for path in (layout.home / '.local', layout.home / '.local/share', parent):
        os.chown(path, record['uid'], record['gid'])
    path = parent / 'org.vela.BenchmarkScene.desktop'
    executable = str(layout.helper.parent / 'vela-bench-scene')
    if not re.fullmatch(r'/[A-Za-z0-9_./-]+', executable):
        raise BenchError('Unsafe installed scene executable path')
    path.write_text('[Desktop Entry]\nType=Application\nName=velabenchscene\n'
        'Exec=' + executable + ' --launch\nIcon=applications-system\nTerminal=false\nCategories=Utility;\n')
    os.chown(path, record['uid'], record['gid'])


def changed_indices(a, b):
    if any(not isinstance(grid, list) or len(grid) != 576 or any(type(v) is not int or not 0 <= v <= 0xffffff for v in grid)
           for grid in (a, b)):
        raise BenchError('Invalid fixed 32x18 capture fingerprint')
    return {i for i, (x, y) in enumerate(zip(a, b))
            if sum(abs(((x >> shift) & 255) - ((y >> shift) & 255)) for shift in (0, 8, 16)) > SPEC['tile_rgb_l1_threshold']}


def changed(a, b):
    return len(changed_indices(a, b))


def marker(row, identity=SCENE):
    found = [item for item in row['markers'] if item['frame'] == identity]
    if len(found) != 1:
        observed = [item.get('frame') for item in row['markers']]
        raise BenchError(f"Expected one visible identified scene window {identity:#x}; capture {row.get('index', '?')}: observed IDs {observed}")
    return found[0]


def drag_path(origin, width, height):
    # Keep the entire scene on the output, including for a vertical drag.
    x0, y0 = origin['x'] - 16, origin['y'] - 16
    room, dx, dy = max(((x0, -1, 0), (width - x0 - 640, 1, 0),
                        (y0, 0, -1), (height - y0 - 360, 0, 1)))
    distance = min(162, room - 2)
    if distance < 80:
        raise BenchError('Output has insufficient room for the fixed window-drag observation')
    px, py = origin['x'] + DRAG_GRIP[0], origin['y'] + DRAG_GRIP[1]
    return [f'point {round((px + dx * distance * step / 9) * 65535 / (width - 1))} '
            f'{round((py + dy * distance * step / 9) * 65535 / (height - 1))}' for step in range(10)]


def decode_capture(path, raw, digest):
    from .desktop_pixels import evidence
    return evidence(path, raw=raw)


def validate_frames(rows, target, profile, directory, stem, *, partial=False, offset=0, previous_end=-1,
                    allow_inline_png=False, pixel_reader=None, rectangles=False):
    if (not partial and len(rows) != 12) or not 1 <= len(rows) <= 12:
        raise BenchError('Incomplete desktop capture sequence')
    backend = measured(target).capture
    end = previous_end
    for index, row in enumerate(rows,offset):
        if (row.get('event') != 'capture' or row.get('index') != index or row.get('backend') != backend
                or (row.get('width'), row.get('height')) != (profile['mode']['width'], profile['mode']['height'])):
            raise BenchError('Desktop capture route/geometry/sample changed')
        for key in ('begin_monotonic_ns', 'end_monotonic_ns'):
            value = row.get(key)
            if isinstance(value, str) and value.isdigit():
                value = int(value)
            if type(value) is not int or value < 0:
                raise BenchError('Invalid desktop capture clock')
            row[key] = value
        if not end <= row['begin_monotonic_ns'] <= row['end_monotonic_ns']:
            raise BenchError('Reversed or overlapping desktop capture intervals')
        end = row['end_monotonic_ns']
        changed(row.get('tiles'), row.get('tiles'))
        if not isinstance(row.get('markers'), list) or len(row['markers']) > 16:
            raise BenchError('Invalid desktop marker list')
        for value in row['markers']:
            if (not isinstance(value, dict) or value.get('marker') != 'vela-frame-id-v2'
                    or any(type(value.get(k)) is not int for k in ('frame','x','y'))
                    or not 0 <= value['frame'] <= 0xffffffff
                    or not 0 <= value['x'] <= row['width'] - 320 or not 0 <= value['y'] <= row['height'] - 32):
                raise BenchError('Invalid desktop scene marker')
        name = f'{target}-desktop-{stem}-{index:02d}.png'
        if 'png_base64' in row:
            if not allow_inline_png:
                raise BenchError('Unexpected inline PNG in audited desktop capture')
            try:
                png = base64.b64decode(row.pop('png_base64'), validate=True)
            except (ValueError, TypeError) as exc:
                raise BenchError('Invalid desktop PNG encoding') from exc
            if not 24 <= len(png) <= MAX_PNG_BYTES or png[:8] != b'\x89PNG\r\n\x1a\n' or struct.unpack('!II',png[16:24]) != (row['width'],row['height']):
                raise BenchError('Desktop PNG geometry differs from capture')
            (directory / name).write_bytes(png)
            row.update(image_file=name, image_sha256=hashlib.sha256(png).hexdigest())
        if row.get('image_file') != name:
            raise BenchError('Desktop capture image changed')
        # Audit exactly the bytes whose digest was verified. Each file is
        # checked even if another frame has byte-identical image content.
        raw = image_bytes(directory/name)
        digest = hashlib.sha256(raw).hexdigest()
        if digest != row.get('image_sha256'):
            raise BenchError('Desktop capture image changed')
        if pixel_reader is not None:
            pixels = pixel_reader(directory/name, raw, digest)
            keys = ('width', 'height', 'tiles', 'markers') + (('rectangles',) if rectangles else ())
            if any(row.get(key) != pixels[key] for key in keys):
                raise BenchError('Desktop derived metadata differs from original pixels')
    return rows


def sampled_timing(rows, injection, responds, settled):
    return sampled_transition(rows, injection, responds, settled)[0]


def _unavailable_timing():
    return {'first_observed_response_lower_ms': None, 'first_observed_response_upper_ms': None,
            'first_observed_stable_state_lower_ms': None, 'first_observed_stable_state_upper_ms': None}


def sampled_transition(rows, injection, responds, settled):
    """Bound a sampled response and the first stable suffix after that response.

    An unchanged pixel was sampled no earlier than the capture's beginning.
    A changed one was sampled no later than its end. Include uncertainty in
    the injection interval at the corresponding end of each bound.
    """
    before, after = injection['before_monotonic_ns'], injection['after_monotonic_ns']
    post = [row for row in rows if row['begin_monotonic_ns'] >= after]
    if len(post) < 2:
        raise BenchError('Insufficient observations after the desktop stimulus')
    result = _unavailable_timing()
    def bounds(name, index):
        lower = post[index-1]['begin_monotonic_ns'] - after if index else 0
        result['first_observed_'+name+'_lower_ms'] = lower / 1e6
        result['first_observed_'+name+'_upper_ms'] = (post[index]['end_monotonic_ns'] - before) / 1e6
    first = next((i for i, row in enumerate(post) if responds(row)), None)
    if first is not None:
        bounds('response', first)
        for i in range(first, len(post)-1):
            if all(settled(row) for row in post[i:]):
                bounds('stable_state', i)
                return result, post[first:i]
    return result, None


def grid_timing(rows, injection, minimum):
    initial, final = rows[1]['tiles'], rows[-1]['tiles']
    limit = min(SPEC['stable_tiles_maximum'], minimum-1)
    return sampled_timing(rows[2:], injection,
                          lambda row: changed(initial, row['tiles']) >= minimum,
                          lambda row: changed(final, row['tiles']) <= limit)


def check_panel_pair(opened, closed, minimum):
    # A panel smaller than the normal stability tolerance must still be
    # distinguishable from its closed baseline on both sides of Escape.
    limit = min(SPEC['stable_tiles_maximum'], minimum-1)
    if changed(opened[-1]['tiles'], closed[1]['tiles']) > limit:
        raise BenchError('Panel changed or disappeared before Escape')
    if changed(opened[1]['tiles'], closed[-1]['tiles']) > limit:
        raise BenchError('Panel did not return to its closed baseline')


def movement_timing(rows, press, position):
    """Only samples of the identified window while the button is down."""
    initial, final = position(rows[1]), position(rows[-1])
    post = [row for row in rows[2:] if row['begin_monotonic_ns'] >= press['after_monotonic_ns']]
    if len({tuple(position(row)) for row in post}) < 3:
        raise BenchError('Insufficient distinct window geometries after button press')
    result = sampled_timing(post, press, lambda row: position(row) != initial, lambda row: position(row) == final)
    return dict(result, **movement_repeats(post, position))


def movement_repeats(post, position):
    start = 0
    unchanged = longest = 0
    for i in range(1, len(post)):
        if position(post[i-1]) != position(post[i]):
            start = i
        else:
            unchanged += 1
            longest = max(longest, post[i]['end_monotonic_ns'] - post[start]['begin_monotonic_ns'])
    return dict(unchanged_adjacent_observations=unchanged, longest_observed_unchanged_interval_upper_ms=longest/1e6)


def check_pointer_clock(rows, actions):
    # Each step is requested after receiving its corresponding capture.
    # The release is the final callback and is never part of a moving sample.
    if (any(event['before_monotonic_ns'] < rows[index]['end_monotonic_ns']
            for index, event in enumerate(actions[2:], 2))
            or actions[-1]['after_monotonic_ns'] > rows[-1]['end_monotonic_ns'] + 5_000_000_000):
        raise BenchError('Pointer steps do not follow the observed capture sequence')


def move_deadlines(press):
    start = press['after_monotonic_ns'] + POINTER['first_move_after_press_ms'] * 1_000_000
    for step in range(SPEC['drag_pointer_steps']):
        yield start + step * POINTER['step_ms'] * 1_000_000


class DesktopInput(Lines):
    """Keep receipts associated with one ordered stream of commands."""
    def __init__(self, process):
        super().__init__(process)
        self.unconfirmed = False

    def pulse(self, command, record, health, injections, *, cancelled=None):
        if command.startswith('point ') or command in ('down', 'up'):
            record.get('before_input', health)()
        else:
            health()
        # Capture may have failed while checking the seat. The release runs
        # after the movement worker joins, without a cancellation event.
        if cancelled is not None and cancelled.is_set():
            return None
        release_only = self.unconfirmed
        if release_only and command != 'up':
            raise BenchError('Previous input command has no confirmed receipt')
        self.unconfirmed = True
        self.process.stdin.write((command+'\n').encode())
        self.process.stdin.flush()
        if release_only:
            # The next reply could belong to the interrupted press or move.
            # Attempt release without claiming an acknowledgement for it.
            return None
        receipt = self.next(time.monotonic()+5)
        self.unconfirmed = False
        receipt['command'] = command
        if injections is not None:
            injections.append(receipt)
        return receipt


@contextmanager
def pointer_motion(pulse, path, *, accepted=None):
    """Keep the input clock independent of capture/encoding and join before release."""
    pulse(path[0])
    stop = Event()

    def move(press):
        for deadline, command in zip(move_deadlines(press), path[1:], strict=True):
            if stop.wait(max(0, deadline - time.monotonic_ns()) / 1e9):
                return
            pulse(command, cancelled=stop)

    failure = None
    try:
        # The press may already have reached the device when its receipt fails.
        press = pulse('down')
        if accepted:
            accepted()
        with ThreadPoolExecutor(max_workers=1) as pool:
            future = pool.submit(move, press)
            try:
                yield future
                future.result()
            finally:
                stop.set()
    except BaseException as exc:
        failure = exc
        raise
    finally:
        try:
            pulse('up')
        except STOP_ERRORS as release:
            if failure is None:
                raise
            failure.add_note(f'Pointer release failed: {release}')


def observation_error(exc):
    """Include cleanup notes in JSON, which has no exception traceback."""
    return '\n'.join((str(exc), *getattr(exc, '__notes__', ())))


def capture_samples(receive, rows, action, pointer):
    """Collect two baseline images before starting the action."""
    receive(0)
    receive(1)
    if pointer:
        with action(rows) as motion:
            for index in range(2, SPEC['capture_samples_per_action']):
                if motion.done():
                    motion.result()
                receive(index)
    else:
        action(1, rows)
        for index in range(2, SPEC['capture_samples_per_action']):
            receive(index)
            action(index, rows)


def timed_movement(rows, actions, position):
    """V9: measure from the first displacement, with a verified destination."""
    moves, release = actions[2:-1], actions[-1]
    for move, deadline in zip(moves, move_deadlines(actions[1]), strict=True):
        if not deadline <= move['before_monotonic_ns'] <= move['after_monotonic_ns'] <= (
                deadline + POINTER['maximum_lateness_ms'] * 1_000_000):
            raise BenchError('Pointer movement missed its fixed monotonic schedule')
    if not (rows[-1]['end_monotonic_ns'] <= release['before_monotonic_ns']
            <= release['after_monotonic_ns'] <= rows[-1]['end_monotonic_ns'] + 5_000_000_000):
        raise BenchError('Pointer release must follow the captured movement')
    initial, final = position(rows[1]), position(rows[-1])
    for row in rows:
        if row['end_monotonic_ns'] <= moves[0]['before_monotonic_ns'] and position(row) != initial:
            raise BenchError('Window geometry changed before the first pointer movement')
    start, end = (list(map(int, command['command'].split()[1:])) for command in (actions[0], moves[-1]))
    size = rows[1]['width'], rows[1]['height']
    destination = [origin + round((to_point - from_point) * (span - 1) / 65535)
                   for origin, from_point, to_point, span in zip(initial, start, end, size, strict=True)]

    def at_destination(row):
        return all(abs(value - expected) <= POINTER['endpoint_tolerance_pixels']
                   for value, expected in zip(position(row), destination, strict=True))

    if not at_destination(rows[-1]):
        raise BenchError('Window missed the requested pointer destination')
    tail = rows[-POINTER['stable_tail_samples']:]
    if (tail[0]['begin_monotonic_ns'] < moves[-1]['after_monotonic_ns']
            or any(position(row) != final for row in tail)):
        raise BenchError('Missing stable window samples after the final pointer movement')
    first, last = moves[0]['after_monotonic_ns'], moves[-1]['before_monotonic_ns']
    post = [row for row in rows[2:] if row['begin_monotonic_ns'] >= first]
    endpoint_only = all(position(row) == initial or at_destination(row) for row in post)
    # During the first step the display may still show the origin. Require a
    # full step before treating an unchanged capture as evidence of a jump,
    # but retain any earlier visible response for timing.
    interior = first + POINTER['step_ms'] * 1_000_000
    if endpoint_only and any(row['begin_monotonic_ns'] >= interior and row['end_monotonic_ns'] <= last
                             for row in post):
        raise BenchError('Insufficient distinct window geometries during movement')
    if any(row['end_monotonic_ns'] <= last and at_destination(row) for row in rows[2:]):
        raise BenchError('Window reached the destination before the final pointer movement')
    # A capture spanning the gesture still precedes every later capture.
    if any(at_destination(a) and not at_destination(b) for a, b in zip(rows[2:], rows[3:])):
        raise BenchError('Window moved again after reaching the destination')
    if endpoint_only:
        # Override both grid timing bounds in extended observations. Only the
        # destination was verified, so neither delay enters a load comparison.
        return dict(_unavailable_timing(), movement_observation='endpoint-only',
                    unchanged_adjacent_observations=None, longest_observed_unchanged_interval_upper_ms=None)
    timing, transient = sampled_transition(post, moves[0], lambda row: position(row) != initial,
                                           lambda row: position(row) == final)
    if transient is None:
        raise BenchError('Missing stable window response to pointer movement')
    # Stability requires exact agreement. Settling inside the destination
    # can delay that agreement without indicating a pause on the way there.
    transient = [row for row in transient if not at_destination(row)]
    if len(transient) < 2:
        return dict(timing, unchanged_adjacent_observations=None, longest_observed_unchanged_interval_upper_ms=None)
    return dict(timing, **movement_repeats(transient, position))


def check_input_sequence(actions, launch=()):
    """One uninterrupted instrument per base or extended action sequence."""
    sequence, previous = 0, -1

    def consume(receipts):
        nonlocal sequence, previous
        for item in receipts:
            sequence += 1
            start, end = item.get('before_monotonic_ns'), item.get('after_monotonic_ns')
            if (item.get('event') != 'injected' or type(item.get('action_id')) is not int
                    or item['action_id'] != sequence or type(start) is not int or type(end) is not int
                    or not previous <= start <= end):
                raise BenchError('Desktop input sequence missing, reordered or overlapping')
            previous = end

    for action in actions:
        if action['id'] == 'launched':
            consume(launch[:3])
        rows = action['captures']
        if rows[0]['begin_monotonic_ns'] < previous:
            raise BenchError('Desktop action overlaps the preceding capture or input')
        previous = rows[1]['end_monotonic_ns']
        consume(action['injections'])
        previous = max(previous, rows[-1]['end_monotonic_ns'])
        if action['id'] == 'launched':
            consume(launch[3:])


STOP_ERRORS = (BenchError, OSError, ValueError, TimeoutError, subprocess.TimeoutExpired)


def cleanup_steps(*steps):
    """Run all owned stops even when an earlier one times out."""
    failures = []
    for label, stop in steps:
        try:
            stop()
        except STOP_ERRORS as exc:
            failures.append(label + ': ' + str(exc))
    return failures


def finish_capture(observation, stop_child, stop_unit):
    errors = cleanup_steps(('Capture process', stop_child), ('Capture cleanup', stop_unit))
    if errors:
        observation['cleanup_error'] = '; '.join(errors)
        if 'error' not in observation:
            raise BenchError(observation['cleanup_error'])


def quit_keyboard(keyboard):
    if keyboard and keyboard.poll() is None and keyboard.stdin:
        try:
            keyboard.stdin.write(b'quit\n')
            keyboard.stdin.flush()
            keyboard.wait(timeout=2)
        except (OSError,ValueError,subprocess.TimeoutExpired):
            pass  # The caller still stops the process and verifies the device.


def action_metrics(rows, actions, kind, *, intervals=True, scheduled=True):
    if not actions or any(a.get('event') != 'injected' or type(a.get('before_monotonic_ns')) is not int
                          or type(a.get('after_monotonic_ns')) is not int
                          or not 0 <= a['before_monotonic_ns'] <= a['after_monotonic_ns'] for a in actions):
        raise BenchError('Invalid desktop input intervals')
    commands = [a.get('command') for a in actions]
    expected = {'launcher-open':['launcher'], 'desktop-hide':['desktop'], 'desktop-restore':['desktop']}
    if kind in expected and commands != expected[kind]:
        raise BenchError('Desktop action differs from the fixed scenario')
    if kind == 'baseline' and commands not in (['escape'], ['pulse']):
        raise BenchError('Invalid baseline action')
    if kind == 'drag':
        if (len(commands)!=12 or commands[1]!='down' or commands[-1]!='up'
                or any(not isinstance(c,str) or not re.fullmatch(r'point [0-9]{1,5} [0-9]{1,5}',c)
                       or any(int(v)>65535 for v in c.split()[1:]) for c in [commands[0],*commands[2:-1]])):
            raise BenchError('Invalid fixed pointer drag sequence')
        if intervals:
            path = drag_path(marker(rows[1]), rows[1]['width'], rows[1]['height'])
            if commands != [path[0], 'down', *path[1:], 'up']:
                raise BenchError('Base pointer drag trace differs from fixed physical path')
            if not scheduled:
                check_pointer_clock(rows, actions)
    if any(a['after_monotonic_ns']>b['before_monotonic_ns'] for a,b in zip(actions,actions[1:])):
        raise BenchError('Desktop injection ordering changed')
    injection = actions[0]
    if rows[1]['end_monotonic_ns'] > injection['before_monotonic_ns']:
        raise BenchError('No pre-action capture baseline')
    baseline = rows[1]['tiles']
    if changed(rows[0]['tiles'], baseline) > 8:
        raise BenchError('Desktop baseline is not settled')
    post = [r for r in rows[2:] if r['begin_monotonic_ns'] >= injection['after_monotonic_ns']]
    if len(post) < 2:
        raise BenchError('Insufficient post-action observations')
    result = {'scope':'coarse-output-state-only', 'optical_latency':False, 'fine_grained_motion':False,
              'capture_count':len(rows), 'maximum_capture_gap_ms':max(b['end_monotonic_ns']-a['begin_monotonic_ns'] for a,b in zip(rows,rows[1:]))/1e6}
    if kind == 'launcher-open':
        responsive = [r for r in post if changed(baseline,r['tiles']) >= 12]
        if (len(responsive) < 2 or any(changed(baseline,r['tiles']) < 12 for r in post[-2:])
                or changed(post[-2]['tiles'],post[-1]['tiles']) > 8):
            raise BenchError('Launcher absent, ambiguous or not settled in captured output')
        result['changed_tiles'] = changed(baseline, post[-1]['tiles'])
        if not intervals:
            # P3 v1–v3 recorded a zero lower bound and the first changed capture's end.
            result.update(first_observed_response_lower_ms=0,
                          first_observed_response_upper_ms=(responsive[0]['end_monotonic_ns']-injection['before_monotonic_ns'])/1e6)
    elif kind == 'desktop-hide':
        marker(rows[1])
        if any(v['frame']==SCENE for r in post[-2:] for v in r['markers']):
            raise BenchError('Show-desktop did not hide the scene')
    elif kind == 'desktop-restore':
        if any(v['frame']==SCENE for v in rows[1]['markers']):
            raise BenchError('Desktop was not hidden before restore')
        marker(post[-1])
    elif kind == 'drag':
        origin, final = marker(rows[1]), marker(rows[-1])
        distance = ((final['x']-origin['x'])**2+(final['y']-origin['y'])**2)**.5
        positions = [marker(r) for r in post]
        if distance < 80 or (not (intervals and scheduled) and len({(p['x'],p['y']) for p in positions}) < 3):
            raise BenchError('Window drag did not establish identified visible movement')
        result.update(start=origin, final=final, distance_pixels=distance,
                      observed_positions=[{'x':p['x'],'y':p['y']} for p in positions],
                      missed_refreshes=None, frame_by_frame_regularity=None)
    elif kind != 'baseline':
        raise BenchError('Unknown desktop observation case')
    if intervals:
        if kind == 'drag':
            def position(row):
                point = marker(row)
                return point['x'], point['y']
            result.update(timed_movement(rows, actions, position) if scheduled
                          else movement_timing(rows, actions[1], position))
        elif kind == 'launcher-open' or commands == ['escape']:
            result.update(grid_timing(rows, injection, SPEC['changed_tiles_minimum']))
            if result['first_observed_response_upper_ms'] is None:
                raise BenchError('Launcher failed to visibly respond')
    return result


def input_device(ready):
    path = ready.get('sysfs')
    if (ready.get('event') != 'uinput-ready' or ready.get('method') != SPEC['input']
            or ready.get('clock') != 'CLOCK_MONOTONIC' or not isinstance(path, str)
            or not re.fullmatch(r'/sys/devices/virtual/input/input[0-9]{1,10}', path)):
        raise BenchError('Invalid desktop uinput identity')
    return path


def run_observation(host, record, directory, target, layout, profile, phase, health, progress=None, *,
                    on_instrument=None):
    result = {'schema':1,'method':VERSION,'spec':SPEC,'phase':phase,'status':'failed','failures':[],
              'actions':[],'launcher_launch_verified':False,'uinput_cleanup':'failed','family_complete':False}
    keyboard = scene = None
    sysfs = None
    scene_log = directory / f'{target}-desktop-scene.stderr'
    active_injections = None
    def pulse(command, *, cancelled=None):
        return input_lines.pulse(command, record, health, active_injections, cancelled=cancelled)
    def capture(stem, kind, action):
        nonlocal active_injections
        health()
        if progress:
            progress(stem)
        command = user_command(record,layout,'capture',['/usr/bin/python3','-I',str(layout.helper),'_capture',target,profile['primary']],runtime_seconds=60)
        process = None
        rows, injected = [], []
        observation = {'id':stem,'kind':kind,'injections':injected,'captures':rows}
        result['actions'].append(observation)
        with (directory/f'{target}-desktop-{stem}.stderr').open('wb') as errors:
            active_injections = injected
            try:
                process = host.spawn(command,errors)
                lines = Lines(process, max_record_bytes=MAX_CAPTURE_RECORD_BYTES)
                deadline = time.monotonic()+65
                def receive(i):
                    if kind == 'drag':
                        # The motion worker checks input isolation and the VT.
                        # Keep full session checks on the capture thread.
                        health()
                    row=lines.next(deadline)
                    validate_frames([row],target,profile,directory,stem,partial=True,offset=i,
                                    previous_end=rows[-1]['end_monotonic_ns'] if rows else -1,allow_inline_png=True)
                    rows.append(row)
                capture_samples(receive, rows, action, kind == 'drag')
                if process.wait(timeout=5):
                    raise BenchError('Desktop capture failed')
            except BaseException as exc:
                observation['error'] = observation_error(exc)
                raise
            finally:
                active_injections = None
                finish_capture(observation,lambda: stop_process(process),lambda: stop_instrument(host,record,layout,'capture'))
        try:
            validate_frames(rows,target,profile,directory,stem)
            observation['metrics'] = action_metrics(rows,injected,kind)
        except (BenchError,OSError,ValueError,KeyError,TypeError) as exc:
            observation['error'] = observation_error(exc)
            raise
        return rows
    def one(command): return lambda i,rows: pulse(command) if i==1 else None
    try:
        if phase not in PHASES:
            raise BenchError('Unsupported desktop observation phase')
        with scene_log.open('wb') as errors:
            scene = host.spawn(user_command(record,layout,'scene',[str(layout.helper.parent/'vela-bench-scene'),'--scene'],runtime_seconds=180),errors)
            scene_lines = Lines(scene)
            ready = scene_lines.next(time.monotonic()+10)
            if ready != {'event':'scene-ready','protocol':'wayland','width':640,'height':360}:
                raise BenchError('Invalid native scene')
            keyboard = host.spawn([str(layout.helper.parent/'vela-bench-input'),'--desktop'],errors)
            input_lines = DesktopInput(keyboard)
            sysfs = input_device(input_lines.next(time.monotonic()+5))
            if on_instrument is not None:
                on_instrument(sysfs)
            time.sleep(.5)
            if phase == 'responsiveness':
                for index in range(6):
                    opened = capture(f'launcher-{index}', 'launcher-open', one('launcher'))
                    closed = capture(f'close-{index}', 'baseline', one('escape'))
                    check_panel_pair(opened, closed, SPEC['changed_tiles_minimum'])
                    marker(closed[-1])
                # Content verification: search the installed unique fixture
                # through the native launcher and require its distinct surface.
                result['launch_actions']=[pulse('launcher')]
                time.sleep(.3)
                result['launch_actions'].append(pulse('search'))
                time.sleep(1)
                result['launch_actions'].append(pulse('enter'))
                time.sleep(1)
                receipt = host.run(user_command(record,layout,'observation',[str(layout.helper.parent/'vela-bench-scene'),'--receipt']),timeout=30)
                receipt = decode_json(receipt.stdout)
                if (receipt.get('event')!='launcher-app-started' or receipt.get('uid')!=record['uid']
                        or type(receipt.get('pid')) is not int or receipt['pid']<=0 or receipt.get('marker')!=LAUNCHED):
                    raise BenchError('Native launcher did not start the declared fixture')
                launched = capture('launched','baseline',one('pulse'))
                marker(launched[1], LAUNCHED)
                result.update(launcher_launch_verified=True,launch_receipt=receipt)
                result['launch_actions'].append(pulse('close'))
                time.sleep(.3)
                capture('desktop-hide','desktop-hide',one('desktop'))
                capture('desktop-restore','desktop-restore',one('desktop'))
            else:
                def accepted():
                    moved=scene_lines.next(time.monotonic()+5)
                    if moved != {'event':'move-request','accepted':True}:
                        raise BenchError('Scene move request was not accepted')
                def drag(rows):
                    path=drag_path(marker(rows[-1]),profile['mode']['width'],profile['mode']['height'])
                    return pointer_motion(pulse, path, accepted=accepted)
                capture('window-drag','drag',drag)
        check_input_sequence(result['actions'], result.get('launch_actions', ()))
        result['status']='passed'
    except (BenchError,OSError,ValueError,KeyError,TypeError,TimeoutError,subprocess.TimeoutExpired) as exc:
        result['failures'].append(observation_error(exc))
    finally:
        quit_keyboard(keyboard)
        result['failures'].extend(cleanup_steps(('Keyboard stop',lambda: stop_process(keyboard)),
                                                ('Scene stop',lambda: stop_process(scene)),
                                                ('Scene cleanup',lambda: stop_instrument(host,record,layout,'scene'))))
        if sysfs:
            deadline=time.monotonic()+2
            while Path(sysfs).exists() and time.monotonic()<deadline:
                time.sleep(.05)
            result['uinput_cleanup']='failed' if Path(sysfs).exists() else 'passed'
        if result['uinput_cleanup']!='passed':
            result['failures'].append('Desktop input device cleanup not verified')
        if result['failures']:
            result['status']='failed'
        atomic_json(directory/f'{target}-desktop.json',result)
    return result


def audit_observation(directory, target, profile, phase, *, saved=None, uid=None, pixel_reader=None,
                      intervals=True, scheduled=True):
    if phase not in PHASES:
        raise BenchError('Unsupported desktop observation phase')
    if saved is None:
        saved = read_json(directory/f'{target}-desktop.json')
    spec = (SPEC if scheduled else SPEC_V4) if intervals else LEGACY_SPEC
    if (saved.get('status')!='passed' or saved.get('method')!=spec['version'] or saved.get('spec')!=spec
            or saved.get('phase')!=phase or saved.get('failures')!=[] or saved.get('uinput_cleanup')!='passed'
            or saved.get('family_complete') is not False):
        raise BenchError('Desktop observation failed or its fixed workload changed')
    expected = ([(f'{kind}-{i}', 'launcher-open' if kind=='launcher' else 'baseline') for i in range(6) for kind in ('launcher','close')]
                + [('launched','baseline'),('desktop-hide','desktop-hide'),('desktop-restore','desktop-restore')]
                if phase=='responsiveness' else [('window-drag','drag')])
    if [(a.get('id'),a.get('kind')) for a in saved.get('actions',[])] != expected:
        raise BenchError('Missing or unexpected desktop actions')
    previous_end=-1
    for action in saved['actions']:
        validate_frames(action['captures'],target,profile,directory,action['id'],pixel_reader=pixel_reader or decode_capture)
        if intervals and action['kind']=='baseline':
            expected_command = 'pulse' if action['id']=='launched' else 'escape'
            if [r.get('command') for r in action['injections']] != [expected_command]:
                raise BenchError('Desktop baseline stimulus changed')
        if action['captures'][0]['begin_monotonic_ns'] < previous_end:
            raise BenchError('Desktop observation sequences overlap or reverse their clock')
        previous_end=action['captures'][-1]['end_monotonic_ns']
        if action['metrics'] != action_metrics(action['captures'], action['injections'], action['kind'],
                                               intervals=intervals, scheduled=scheduled):
            raise BenchError('Desktop metrics differ from captured evidence')
    if intervals:
        check_input_sequence(saved['actions'], saved.get('launch_actions', ()))
    if phase=='responsiveness':
        if saved.get('launcher_launch_verified') is not True:
            raise BenchError('Unverified launcher content')
        receipt=saved.get('launch_receipt',{})
        if (receipt.get('schema')!=1 or receipt.get('event')!='launcher-app-started'
                or type(receipt.get('uid')) is not int or type(receipt.get('pid')) is not int
                or receipt['uid']<=0 or (intervals and (type(uid) is not int or uid<=0))
                or (uid is not None and receipt['uid']!=uid)
                or receipt['pid']<=0 or receipt.get('marker')!=LAUNCHED):
            raise BenchError('Missing native launcher app receipt')
        for i in range(6):
            opened,closed=saved['actions'][i*2:i*2+2]
            if intervals:
                check_panel_pair(opened['captures'],closed['captures'],SPEC['changed_tiles_minimum'])
            elif changed(opened['captures'][1]['tiles'],closed['captures'][-1]['tiles'])>8:
                raise BenchError('Launcher failed its return-to-baseline control')
            marker(closed['captures'][-1])
        marker(saved['actions'][12]['captures'][1],LAUNCHED)
        launch=saved.get('launch_actions',[])
        if ([a.get('command') for a in launch] != ['launcher','search','enter','close']
                or any(a.get('event')!='injected' or type(a.get('before_monotonic_ns')) is not int
                    or type(a.get('after_monotonic_ns')) is not int
                    or not 0 <= a['before_monotonic_ns'] <= a['after_monotonic_ns'] for a in launch)
                or any(a['after_monotonic_ns']>b['before_monotonic_ns'] for a,b in zip(launch,launch[1:]))
                or launch[2]['after_monotonic_ns']>saved['actions'][12]['captures'][0]['begin_monotonic_ns']
                or launch[3]['before_monotonic_ns']<saved['actions'][12]['captures'][-1]['end_monotonic_ns']):
            raise BenchError('Missing or inconsistent native launcher search/launch actions')
    return saved
