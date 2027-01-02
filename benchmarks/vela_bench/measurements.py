# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Versioned P2 neutral-client measurements. Shell/window scenarios remain separate."""

from concurrent.futures import ThreadPoolExecutor
import json
import statistics
import subprocess
import time
from pathlib import Path

from . import BenchError, contention
from .archive import atomic_json, decode_json, read_json
from .calibration import (
    INPUT_EXIT_GRACE, INPUT_PROBE_GRACE, MEASUREMENT_INPUT_TIMEOUT, UINPUT_DISCOVERY_SECONDS, UINPUT_READY_TIMEOUT,
    Lines, parse_input, run_input, stop_process,
)
from .diagnostics import distribution, parse_probe, stop_instrument, user_command, verify_refresh, verify_timed_commit

VERSION = 'p2-neutral-client-v5'
PHASES = ('responsiveness', 'motion', 'slow-apps')
INPUT_WARMUP, INPUT_SAMPLES = 5, 100
MOTION_WARMUP, MOTION_SAMPLES = 30, 600
# A deliberately unready 150 ms GPU buffer can pace the entire output when
# ready-wait is disabled. Keep every sample, including in that diagnostic
# condition: 630 frames at the accepted 225 ms/job upper bound need 142 s.
SLOW_MOTION_TIMEOUT = 170
PRODUCER_TIMEOUT = 230
PRODUCER_ACQUIRE_EVIDENCE = 'pending-after-client-flush-v1'
GPU_CLOCK_TOLERANCE_NS = contention.CLOCK_TOLERANCE_NS
MOTION_TIMEOUT = 55
MOTION_RUN_TIMEOUT = 65
CONTENTION_START_TIMEOUT = 30
CONTENTION_STOP_TIMEOUT = 8
# Give both probes their full controller deadlines, including setup and stop
# readbacks between them, before allowing the producer to declare a timeout.
CONTENTION_INPUT_BUDGET = (
    UINPUT_READY_TIMEOUT + UINPUT_DISCOVERY_SECONDS + MEASUREMENT_INPUT_TIMEOUT + INPUT_PROBE_GRACE + INPUT_EXIT_GRACE
)
# Reaping two input processes takes at most 12 s. Both services can
# need up to 18 s each for stop and readback. Reserve 12 s for handoffs.
CONTENTION_PROBE_CLEANUP_BUDGET = 60
CONTENTION_TIMEOUT = (CONTENTION_START_TIMEOUT + CONTENTION_INPUT_BUDGET + MOTION_RUN_TIMEOUT
                      + CONTENTION_PROBE_CLEANUP_BUDGET + CONTENTION_STOP_TIMEOUT)
SPEC_V1 = {'version': 'p2-neutral-client-v1', 'input_warmup_actions': INPUT_WARMUP, 'input_actions': INPUT_SAMPLES,
        'motion_warmup_frames': MOTION_WARMUP, 'motion_frames': MOTION_SAMPLES,
        'producer_delay_ms': 150, 'producer_sync_modes': ['explicit', 'implicit'],
        'neutral_buffer_size': [640, 360], 'producer_buffer_size': [1024, 640],
        'producer_controls': 'fresh-no-load-control-before-each-sync-mode',
        'scope': 'native-neutral-client-only', 'shell_response': False, 'window_movement': False,
        'cpu_contention_workload': False, 'gpu_contention_workload': False,
        'gpu_producer_contention_excluded': False}
SPEC_V2=dict(SPEC_V1,version='p2-neutral-client-v2',cpu_contention_workload=True,gpu_contention_workload=True,contention=contention.SPEC)
SPEC_V3 = dict(SPEC_V2, version='p2-neutral-client-v3', motion_window='first-measured-commit-to-latest-measured-feedback')
SPEC_V4 = dict(SPEC_V3, version='p2-neutral-client-v4', producer_acquire_evidence=PRODUCER_ACQUIRE_EVIDENCE,
            contention=dict(contention.SPEC, maximum_idle_ns=contention.MAX_IDLE_NS))
SPEC = dict(SPEC_V4, version=VERSION, physical_input='fixed-refresh-v1', load_windows='input-and-motion-v1')
SPECS = {spec['version']: spec for spec in (SPEC_V1, SPEC_V2, SPEC_V3, SPEC_V4, SPEC)}
ORDERED_VERSIONS = (SPEC_V4['version'], VERSION)
PAIRED_VERSIONS = (SPEC_V2['version'], SPEC_V3['version'], *ORDERED_VERSIONS)


def records(path):
    raw = Path(path).read_text()
    if len(raw.encode()) > 2 * 1024 * 1024 or not raw.endswith('\n'):
        raise BenchError('Measurement stream is oversized or truncated')
    rows = [decode_json(line) for line in raw.splitlines()]
    if any(not isinstance(row, dict) for row in rows):
        raise BenchError('Invalid measurement record')
    return raw, rows


def native(rows):
    meta = [row for row in rows if row.get('event') == 'probe']
    if len(meta) != 1 or any(meta[0].get(k) != v for k, v in
            {'display_protocol': 'wayland', 'window_protocol': 'xdg-shell', 'buffer_backend': 'wl_shm',
             'buffer_width': 640, 'buffer_height': 360}.items()):
        raise BenchError('Measurement requires the declared native Wayland SHM client')


def input_metrics(rows, injections, *, profile=None, physical_output_required=True, method=VERSION):
    native(rows)
    parse_input(rows, injections, count=INPUT_WARMUP + INPUT_SAMPLES)
    if method == VERSION:
        verify_timed_commit(rows)
    if physical_output_required and method == VERSION:
        verify_refresh(rows, profile)
    inputs = {row['action_id']: row for row in rows if row.get('event') == 'input'}
    commits = {row['input_id']: row for row in rows if row.get('event') == 'commit'}
    feedback = {row['frame']: row for row in rows if row.get('event') == 'presented'}
    if method in ORDERED_VERSIONS:
        for action, next_injection in enumerate(injections[1:], 1):
            if feedback[commits[action]['frame']]['received_monotonic_ns'] > next_injection['before_monotonic_ns']:
                raise BenchError('Input feedback arrived after the next injection started')
    upper, lower, receipt, client, uncertainty = [], [], [], [], []
    for action in range(INPUT_WARMUP + 1, INPUT_WARMUP + INPUT_SAMPLES + 1):
        injection = injections[action - 1]
        shown = feedback[commits[action]['frame']]
        stamp = shown['presentation_ns']
        upper.append(stamp - injection['before_monotonic_ns'])
        lower.append(max(0, stamp - injection['after_monotonic_ns']))
        receipt.append(inputs[action]['received_monotonic_ns'] - injection['before_monotonic_ns'])
        client.append(stamp - inputs[action]['received_monotonic_ns'])
        uncertainty.append(injection['after_monotonic_ns'] - injection['before_monotonic_ns'])
    return {'method': method, 'scope': 'software-input-to-neutral-client-presentation',
            'warmup_actions': INPUT_WARMUP, 'actions': INPUT_SAMPLES, 'failed_actions': 0,
            'injection_to_presentation_upper_ms': distribution(upper),
            'injection_to_presentation_lower_ms': distribution(lower),
            'injection_to_client_receipt_ms': distribution(receipt),
            'client_receipt_to_presentation_ms': distribution(client),
            'injection_interval_ms': distribution(uncertainty),
            'window_monotonic_ns': [injections[INPUT_WARMUP]['before_monotonic_ns'],
                                    feedback[commits[INPUT_WARMUP + INPUT_SAMPLES]['frame']]['received_monotonic_ns']],
            'optical_latency': False, 'p99_available': False}


def motion_metrics(raw, rows, profile, *, physical_output_required=True, method=VERSION):
    native(rows)
    parse_probe(raw, frames=MOTION_WARMUP + MOTION_SAMPLES)
    if method == VERSION:
        verify_timed_commit(rows)
    shown = [row for row in rows if row.get('event') == 'presented' and row['frame'] > MOTION_WARMUP]
    discarded = [row for row in rows if row.get('event') == 'discarded' and row['frame'] > MOTION_WARMUP]
    if len(shown) < 2:
        raise BenchError('Insufficient measured presentation feedback')
    period = 1_000_000_000_000 / profile['mode']['refresh_mhz']
    physical = not any(not row['flags'] & 1 or not row['refresh_ns'] or abs(row['refresh_ns'] - period) > .03 * period for row in shown)
    if physical_output_required:
        verify_refresh(shown, profile)
    ordered = sorted(shown, key=lambda row: row['frame']) if method in ORDERED_VERSIONS else shown
    gaps = [b['presentation_ns'] - a['presentation_ns'] for a, b in zip(ordered, ordered[1:])]
    commits = [r for r in rows if r.get('event') == 'commit' and r['frame'] > MOTION_WARMUP]
    return {'method': method, 'scope': 'neutral-client-active-animation',
            'warmup_frames': MOTION_WARMUP, 'submitted': MOTION_SAMPLES,
            'presented': len(shown), 'discarded': len(discarded),
            'presentation_intervals_ms': distribution(gaps),
            'submission_to_presentation_ms': distribution([r['presentation_ns'] - r['commit_clock_ns'] for r in shown]),
            'gaps_over_1_5_refresh_periods': sum(gap > 1.5 * period for gap in gaps),
            'refresh_period_ns': period, 'missed_kernel_vblanks': None,
            'window_monotonic_ns': [commits[0]['monotonic_ns'],
                max(r['received_monotonic_ns'] for r in shown + discarded) if method in (SPEC_V3['version'], *ORDERED_VERSIONS) else shown[-1]['received_monotonic_ns']],
            'p99_available': False, 'desktop_motion': False, 'physical_output_verified': physical}


def verify_producer_calibration(row):
    """Verify the bounded 150 ms cooperative job recorded by vela-slowgpu."""
    # Native gpu_calibrate freezes at least one iteration per 3 ms dispatch.
    # The CPU wall observation is diagnostic only. It cannot replace GPU time.
    target = SPEC['producer_delay_ms']
    dispatches = round(target / 3)
    if (row.get('event') != 'calibrated' or row.get('clock') != 'gpu-timestamps'
            or type(row.get('dispatches')) is not int or row['dispatches'] != dispatches
            or type(row.get('iterations')) is not int or not dispatches <= row['iterations'] <= 1 << 30
            or type(row.get('samples')) is not int or not 3 <= row['samples'] <= 64
            or type(row.get('gpu_duration_ms')) not in (int, float)
            or not .9 * target <= row['gpu_duration_ms'] <= 1.1 * target
            or type(row.get('wall_duration_ms')) not in (int, float)
            or not 0 < row['wall_duration_ms'] <= PRODUCER_TIMEOUT * 1000):
        raise BenchError('GPU producer calibration differs from the fixed timestamp and dispatch policy')


def producer_metrics(rows, mode, window, *, physical_output_required=True, uid=None, method=VERSION):
    if not rows or rows[0].get('event') != 'producer' or rows[-1].get('event') != 'producer-summary':
        raise BenchError('GPU producer stream is incomplete')
    meta, summary = rows[0], rows[-1]
    if uid is not None and (type(uid) is not int or uid <= 0 or meta.get('uid') != uid):
        raise BenchError('GPU producer UID differs from the reserved login session')
    if (meta.get('method') != 'delayed-gpu-acquire-v1' or meta.get('schema') != 1
            or meta.get('sync') != mode or meta.get('requested_delay_ms') != 150
            or meta.get('buffer_width') != 1024 or meta.get('buffer_height') != 640
            or meta.get('contention_excluded') is not False or summary.get('complete') is not True):
        raise BenchError('GPU producer condition differs from the declared workload')
    for key in ('vendor_id', 'device_id', 'drm_major', 'drm_minor', 'queue_family', 'timestamp_valid_bits'):
        if type(meta.get(key)) is not int or meta[key] < 0:
            raise BenchError('Missing GPU/device/timestamp identity')
    if (not 1 <= meta['timestamp_valid_bits'] <= 64 or type(meta.get('timestamp_period_ns')) not in (int, float)
            or not meta['timestamp_period_ns'] > 0):
        raise BenchError('Unsupported GPU timestamp domain')
    commits = [r for r in rows if r.get('event') == 'producer-commit']
    done = [r for r in rows if r.get('event') == 'gpu-complete']
    visible = [r for r in rows if r.get('event') == 'producer-presented']
    discarded = [r for r in rows if r.get('event') == 'producer-discarded']
    if (len(commits) < 5 or len(done) != len(commits) or summary.get('submitted') != len(commits)
            or summary.get('completed') != len(done)
            or len(visible) < 5 or summary.get('presented') != len(visible) or summary.get('discarded') != len(discarded)
            or any(r.get('event') not in ('producer', 'calibrated', 'producer-commit', 'gpu-complete', 'producer-summary', 'producer-presented', 'producer-discarded') for r in rows)
            or len([r for r in rows if r.get('event') == 'producer']) != 1
            or len([r for r in rows if r.get('event') == 'calibrated']) != 1
            or len([r for r in rows if r.get('event') == 'producer-summary']) != 1):
        raise BenchError('GPU producer did not establish continued buffer production')
    if method in ORDERED_VERSIONS and (meta.get('acquire_evidence') != PRODUCER_ACQUIRE_EVIDENCE
            or rows.index(next(r for r in rows if r.get('event') == 'calibrated')) >= rows.index(commits[0])):
        raise BenchError('GPU producer requires calibration before commits and verified acquire evidence at client flush')
    if method in ORDERED_VERSIONS:
        verify_producer_calibration(rows[1])
    for index, (commit, completed) in enumerate(zip(commits, done), 1):
        if (type(commit.get('frame')) is not int or commit['frame'] != index
                or type(completed.get('frame')) is not int or completed['frame'] != index
                or commit.get('fence_pending') is not True
                or any(type(r.get(key)) is not int or r[key] < 0 for r, key in
                       ((commit, 'monotonic_ns'), (completed, 'submitted_monotonic_ns'), (completed, 'observed_monotonic_ns')))
                or not completed['submitted_monotonic_ns'] <= commit['monotonic_ns'] <= completed['observed_monotonic_ns']
                or type(completed.get('gpu_duration_ms')) not in (int, float)
                or not 0 < completed['gpu_duration_ms'] < 5000
                or completed['gpu_duration_ms'] * 1_000_000 > completed['observed_monotonic_ns'] - completed['submitted_monotonic_ns'] + GPU_CLOCK_TOLERANCE_NS):
            raise BenchError('GPU job/fence/clock evidence is invalid')
    stamps = [r['monotonic_ns'] for r in commits]
    feedback_ids = [r.get('frame') for r in visible + discarded]
    if (any(type(frame) is not int or not 1 <= frame <= len(commits) for frame in feedback_ids)
            or len(set(feedback_ids)) != len(feedback_ids)
            or any(type(r.get('received_monotonic_ns')) is not int or r['received_monotonic_ns'] < 0 for r in visible)
            or any(r['received_monotonic_ns'] < commits[r['frame']-1]['monotonic_ns'] for r in visible)
            or any(type(r.get('flags')) is not int or (physical_output_required and not r['flags'] & 1) for r in visible)):
        raise BenchError('GPU producer visibility evidence is invalid')
    visibility = [r['received_monotonic_ns'] for r in visible]
    if (visibility[0] > window[0] or visibility[-1] < window[1] - 2_000_000_000
            or any(b <= a or b-a > 2_000_000_000 for a,b in zip(visibility,visibility[1:]))):
        raise BenchError('GPU producer did not remain visibly updating alongside the neutral client')
    if (any(b <= a or b-a > 2_000_000_000 for a,b in zip(stamps, stamps[1:]))
            or stamps[0] > window[0] or stamps[-1] < window[1] - 2_000_000_000
            or type(summary.get('monotonic_ns')) is not int or summary['monotonic_ns'] < window[1]):
        raise BenchError('GPU producer did not cover the measurement window continuously')
    # Separate job submission from observation. A late read of the GPU
    # counter must not move an earlier job into the stimulus window.
    measured_jobs = done
    if method == VERSION:
        measured_jobs = [job for job, stamp in zip(done, stamps) if window[0] <= stamp < window[1]]
        if not measured_jobs or not any(window[0] <= stamp < window[1] for stamp in visibility):
            raise BenchError('GPU producer has no commit or visible update during the stimulus')
    duration = [r['gpu_duration_ms'] * 1_000_000 for r in measured_jobs]
    measured = distribution(duration)
    if not 75 <= measured['p50'] <= 225:
        raise BenchError('GPU timestamps did not establish the fixed 150 ms workload within 50% tolerance')
    return {'method': 'delayed-gpu-acquire-v1', 'sync': mode, 'device': meta,
            'submitted': len(commits), 'completed': len(done), 'gpu_duration_ms': measured,
            'presented': len(visible), 'discarded': len(discarded), 'visible_updates_verified': True,
            'pending_feedback_at_stop': len(commits) - len(visible) - len(discarded),
            'physical_output_verified': all(r['flags'] & 1 != 0 for r in visible),
            'max_commit_gap_ms': max(b-a for a,b in zip(stamps, stamps[1:])) / 1_000_000,
            'measurement_window_covered': True, 'contention_excluded': False}


def run_motion(host, record, directory, target, layout, profile, label):
    prefix = directory / f'{target}-measure-{label}-motion'
    slow = label in ('explicit', 'implicit')
    timeout = SLOW_MOTION_TIMEOUT if slow else MOTION_TIMEOUT
    command = user_command(record, layout, 'measurement', [str(layout.probe), '--frames',
        str(MOTION_WARMUP + MOTION_SAMPLES), '--timeout', str(timeout)], runtime_seconds=180 if slow else 60)
    outcome = {'status': 'failed', 'scenario': label + '-motion'}
    try:
        result = host.run(command, check=False, timeout=185 if slow else MOTION_RUN_TIMEOUT)
        prefix.with_suffix('.jsonl').write_text(result.stdout)
        prefix.with_suffix('.stderr').write_text(result.stderr)
        if result.returncode:
            raise BenchError(f'Animation client exited {result.returncode}')
        raw, rows = records(prefix.with_suffix('.jsonl'))
        outcome.update(status='passed', metrics=motion_metrics(raw, rows, profile))
    except (BenchError, OSError, ValueError) as exc:
        outcome['error'] = str(exc)
    finally:
        stop_instrument(host, record, layout, 'measurement')
        atomic_json(prefix.with_suffix('.json'), outcome)
    return outcome


def input_result(directory, target, label, profile, *, method=VERSION):
    prefix = directory / (target + '-measure-' + label + 'input')
    saved = read_json(prefix.with_suffix('.json'))
    if saved.get('status') != 'passed' or saved.get('uinput_cleanup') != 'passed':
        raise BenchError('Input measurement or uinput cleanup failed')
    _, rows = records(prefix.with_suffix('.jsonl'))
    return input_metrics(rows, read_json(prefix.with_suffix('.injections.json')), profile=profile, method=method)


def paired_metrics(control, loaded):
    previous = -1
    for sample in (control, loaded):
        for scope in ('input', 'motion'):
            start, end = sample[scope]['window_monotonic_ns']
            if (type(start) is not int or type(end) is not int or not previous <= start < end):
                raise BenchError('Paired input/motion/control windows overlap or are reversed')
            previous = end
    return {'input_p50_upper_delta_ms': loaded['input']['injection_to_presentation_upper_ms']['p50'] - control['input']['injection_to_presentation_upper_ms']['p50'],
            'input_p95_upper_delta_ms': loaded['input']['injection_to_presentation_upper_ms']['p95'] - control['input']['injection_to_presentation_upper_ms']['p95'],
            'animation_p95_interval_delta_ms': loaded['motion']['presentation_intervals_ms']['p95'] - control['motion']['presentation_intervals_ms']['p95'],
            'animation_gap_count_delta': loaded['motion']['gaps_over_1_5_refresh_periods'] - control['motion']['gaps_over_1_5_refresh_periods'],
            'scope': 'same-block-neutral-client-paired-control', 'causal_isolation_from_gpu_contention': False}


def load_metrics(rows, kind, sample, uid, *, method=VERSION):
    """Validate the combined recording and each independently timed stimulus."""
    start, end = [sample[k]['window_monotonic_ns'] for k in ('input', 'motion')]
    def check(window):
        if kind in ('cpu', 'gpu'):
            return contention.metrics(rows, kind, window, uid, verify_progress=method in ORDERED_VERSIONS,
                                      interior=method == VERSION)
        return producer_metrics(rows, kind, window, uid=uid, method=method)
    result = check([start[0], end[1]])
    if method == VERSION:
        for window in (start, end):
            check(window)
    return result


def run_contention(host,record,directory,target,layout,kind,measure,control,health,progress):
    prefix=directory/f'{target}-contention-{kind}'
    command = [str(layout.helper.parent / 'vela-bench-cpuload')] if kind == 'cpu' else [
        str(layout.helper.parent / 'vela-slowgpu'), '--contention'
    ]
    command += ['--json', '--until-stdin-eof', '--timeout', str(CONTENTION_TIMEOUT + 10)]
    process=None
    lines=None
    with prefix.with_suffix('.stderr').open('wb') as errors:
        try:
            with ThreadPoolExecutor(max_workers=1) as pool:
                try:
                    if progress:
                        progress(kind+'-contention-start')
                    health()
                    process=host.spawn(user_command(record,layout,'producer',command,runtime_seconds=240),errors)
                    lines=Lines(process)
                    ready_deadline = time.monotonic() + CONTENTION_START_TIMEOUT
                    lines.next(ready_deadline)
                    while not contention.ready(lines.records,kind,record['uid']):
                        lines.next(ready_deadline)
                    deadline = time.monotonic() + CONTENTION_TIMEOUT - CONTENTION_START_TIMEOUT
                    def drain():
                        while lines.next(deadline).get('event')!=kind+'-load-summary':
                            pass
                    future=pool.submit(drain)
                    try:
                        sample=measure(kind+'-')
                    finally:
                        process.stdin.close()
                        process.stdin=None
                    future.result(timeout=CONTENTION_STOP_TIMEOUT)
                    if process.wait(timeout=5):
                        raise BenchError('Contention helper failed')
                    sample['contention'] = load_metrics(lines.records, kind, sample, record['uid'])
                    sample['degradation']=paired_metrics(control,sample)
                    health()
                    return sample
                finally:
                    try:
                        stop_instrument(host, record, layout, 'producer')
                    finally:
                        stop_process(process)
        finally:
            # The executor has joined the reader before taking its final snapshot.
            if lines:
                prefix.with_suffix('.jsonl').write_text(''.join(json.dumps(row)+'\n' for row in lines.records))


def run_workload(host, record, directory, target, layout, profile, phase, health, progress=None):
    if phase not in PHASES:
        raise BenchError('Measurement phase is not implemented')
    result = {'schema': 1, 'method': VERSION, 'phase': phase, 'spec': SPEC, 'status': 'failed',
              'scenarios': {}, 'failures': [], 'family_complete': False}
    def measure(label, do_input=True, do_motion=True):
        sample = {}
        if do_input:
            if progress:
                progress((label or 'neutral-') + 'input')
            health()
            run_input(host, record, directory, target, layout, health, measurement_name='measure-' + label + 'input')
            sample['input'] = input_result(directory, target, label, profile)
        if do_motion:
            if progress:
                progress((label or 'neutral-') + 'motion')
            health()
            outcome = run_motion(host, record, directory, target, layout, profile, label.rstrip('-') or 'neutral')
            if outcome['status'] != 'passed':
                raise BenchError(outcome.get('error', 'Motion measurement failed'))
            sample['motion'] = outcome['metrics']
        health()
        return sample
    try:
        if phase == 'responsiveness':
            result['scenarios']['neutral'] = measure('', do_motion=False)
        elif phase == 'motion':
            result['scenarios']['neutral'] = measure('', do_input=False)
        else:
            for mode in ('explicit', 'implicit'):
                control_name = mode + '-control'
                result['scenarios'][control_name] = measure(control_name + '-')
                prefix = directory / f'{target}-producer-{mode}'
                process = None
                with prefix.with_suffix('.stderr').open('wb') as errors, ThreadPoolExecutor(max_workers=1) as pool:
                    lines = None
                    try:
                        if progress:
                            progress(mode + '-producer-start')
                        command = user_command(record, layout, 'producer', [str(layout.helper.parent / 'vela-slowgpu'),
                            '150', '--json', '--until-stdin-eof', '--timeout', str(PRODUCER_TIMEOUT),
                            *(['--implicit'] if mode == 'implicit' else [])], runtime_seconds=240)
                        process = host.spawn(command, errors)
                        lines = Lines(process)
                        deadline = time.monotonic() + 235
                        while lines.next(deadline).get('event') != 'producer-presented':
                            pass
                        def drain():
                            while lines.next(deadline).get('event') != 'producer-summary':
                                pass
                        future = pool.submit(drain)
                        try:
                            sample = measure(mode + '-')
                        finally:
                            # Request orderly completion even if a probe fails;
                            # the reader must not wait for the producer's full
                            # watchdog just to leave the executor context.
                            process.stdin.close()
                        future.result(timeout=12)
                        if process.wait(timeout=5):
                            raise BenchError('GPU producer exited unsuccessfully')
                        sample['producer'] = load_metrics(lines.records, mode, sample, record['uid'])
                        if mode == 'implicit':
                            explicit = result['scenarios']['explicit']['producer']['device']
                            if any(sample['producer']['device'][key] != explicit[key] for key in ('vendor_id','device_id','drm_major','drm_minor')):
                                raise BenchError('GPU producer changed device between synchronization modes')
                        sample['degradation'] = paired_metrics(result['scenarios'][control_name], sample)
                        result['scenarios'][mode] = sample
                    finally:
                        stop_process(process)
                        stop_instrument(host, record, layout, 'producer')
                        if lines:
                            prefix.with_suffix('.jsonl').write_text(''.join(json.dumps(row) + '\n' for row in lines.records))
            result['contention_uid']=record['uid']
            for kind in ('cpu','gpu'):
                prefix=directory/f'{target}-contention-{kind}'
                control_name=kind+'-control'
                result['scenarios'][control_name]=measure(control_name+'-')
                sample=run_contention(host,record,directory,target,layout,kind,measure,
                    result['scenarios'][control_name],health,progress)
                if kind=='gpu':
                    gpu=sample['contention']['source']
                    producer=result['scenarios']['explicit']['producer']['device']
                    if any(gpu[key]!=producer[key] for key in ('vendor_id','device_id','drm_major','drm_minor')):
                        raise BenchError('GPU contention changed device from the acquire-fence producer')
                result['scenarios'][kind]=sample
        result['status'] = 'passed'
    except (BenchError, OSError, ValueError, KeyError, TypeError, subprocess.TimeoutExpired) as exc:
        result['failures'].append(str(exc))
        if 'prefix' in locals() and prefix.with_suffix('.stderr').is_file():
            detail = prefix.with_suffix('.stderr').read_text(errors='replace')[-8192:].strip()
            if detail:
                result['failures'].append(detail)
    finally:
        atomic_json(directory / f'{target}-measurements.json', result)
    return result


def audit_measurements(directory, target, profile, phase):
    saved = read_json(directory / f'{target}-measurements.json')
    method=saved.get('method')
    spec = SPECS.get(method)
    if not spec or saved.get('status') != 'passed' or saved.get('spec') != spec or saved.get('phase') != phase or saved.get('failures') != []:
        raise BenchError('Measurement workload failed or its specification changed')
    names = ['neutral'] if phase != 'slow-apps' else ['explicit-control', 'explicit', 'implicit-control', 'implicit']
    if phase=='slow-apps' and method!=SPEC_V1['version']:
        names+=['cpu-control','cpu','gpu-control','gpu']
    actual = {}
    for name in names:
        label = '' if name == 'neutral' else name + '-'
        row = {}
        if phase != 'motion':
            row['input'] = input_result(directory, target, label, profile, method=method)
        if phase != 'responsiveness':
            prefix = directory / f'{target}-measure-{name}-motion'
            outcome = read_json(prefix.with_suffix('.json'))
            raw, rows = records(prefix.with_suffix('.jsonl'))
            row['motion'] = motion_metrics(raw, rows, profile,method=method)
            if outcome.get('status') != 'passed' or outcome.get('metrics') != row['motion']:
                raise BenchError('Motion summary differs from raw evidence')
        if name in ('explicit', 'implicit'):
            _, rows = records(directory / f'{target}-producer-{name}.jsonl')
            session = read_json(directory/f'{target}-session.json')
            uid = session.get('session', {}).get('User', '')
            if not isinstance(uid, str) or not uid.isdigit() or int(uid) <= 0:
                raise BenchError('Missing reserved producer session UID')
            row['producer'] = load_metrics(rows, name, row, int(uid), method=method)
            row['degradation'] = paired_metrics(actual[name + '-control'], row)
            if name == 'implicit':
                explicit = actual['explicit']['producer']['device']
                if any(row['producer']['device'][key] != explicit[key] for key in ('vendor_id','device_id','drm_major','drm_minor')):
                    raise BenchError('GPU device differs between synchronization conditions')
        if name in ('cpu','gpu'):
            _,load=records(directory/f'{target}-contention-{name}.jsonl')
            session=read_json(directory/f'{target}-session.json')
            uid=session.get('session',{}).get('User','')
            if not isinstance(uid,str) or not uid.isdigit() or int(uid)<=0 or saved.get('contention_uid')!=int(uid):
                raise BenchError('Contention UID differs from the reserved login session')
            row['contention']=load_metrics(load, name, row, int(uid), method=method)
            row['degradation']=paired_metrics(actual[name+'-control'],row)
            if name=='gpu':
                gpu=row['contention']['source']
                producer=actual['explicit']['producer']['device']
                if any(gpu[key]!=producer[key] for key in ('vendor_id','device_id','drm_major','drm_minor')):
                    raise BenchError('GPU contention device differs from acquire-fence producer')
        actual[name] = row
    if saved.get('scenarios') != actual or saved.get('family_complete') is not False:
        raise BenchError('Measurement summary differs from raw evidence or overstates coverage')
    return saved


def aggregate(blocks):
    """Keep independent block summaries separate; never pool actions as repetitions."""
    groups = {}
    for block in blocks:
        data = block.get('audit', {}).get('measurements')
        if block.get('status') != 'complete' or not data:
            continue
        for scenario, sample in data['scenarios'].items():
            key = (block['phase'], block['target'], scenario)
            group = groups.setdefault(key, {'phase': key[0], 'target': key[1], 'scenario': key[2], 'blocks': []})
            group['blocks'].append({'repetition': block['repetition'], **sample})
    result = list(groups.values())
    for group in result:
        group['independent_blocks'] = len(group['blocks'])
        group['aggregation'] = 'median-and-range-of-independent-block-statistics; no pooled quantiles or significance claim'
        group['block_statistics'] = {}
        for metric,unit in (('cpu_percent_one_logical_cpu','% of one logical CPU'),
                            ('cpu_seconds','s'),('pss_mib_median','MiB'),('session_pss_mib_median','MiB')):
            values=[b['resources'][metric] for b in group['blocks'] if 'resources' in b]
            if values:
                group['block_statistics']['resources/'+metric]={'median':statistics.median(values),'min':min(values),'max':max(values),'unit':unit}
        values=[b['metrics']['different_pixels'] for b in group['blocks'] if 'metrics' in b and 'different_pixels' in b['metrics']]
        if values:
            group['block_statistics']['pattern/different_pixels']={'median':statistics.median(values),'min':min(values),'max':max(values),'unit':'pixels'}
        values=[b['metrics']['offscreen_pixels'] for b in group['blocks'] if 'metrics' in b and 'offscreen_pixels' in b['metrics']]
        if values:
            group['block_statistics'][('corpus' if group['scenario'].startswith('corpus-') else 'pattern')+'/offscreen_pixels']={'median':statistics.median(values),'min':min(values),'max':max(values),'unit':'pixels'}
        values=[b['metrics']['span_error_pixels'] for b in group['blocks'] if 'metrics' in b and 'span_error_pixels' in b['metrics']]
        if values:
            group['block_statistics']['corpus/span_error_pixels']={'median':statistics.median(values),'min':min(values),'max':max(values),'unit':'physical pixels'}
        for metric in ('cpu_seconds','mean_worker_cpu_fraction','gpu_timestamp_seconds','timestamp_span_fraction','mean_job_ms'):
            values=[b['contention'][metric] for b in group['blocks'] if metric in b.get('contention',{})]
            if values:
                group['block_statistics']['contention/'+metric]={'median':statistics.median(values),'min':min(values),'max':max(values),
                    'unit':'ms' if metric.endswith('_ms') else 's' if metric.endswith('seconds') else 'fraction'}
        for scope, metric in (('input', 'injection_to_presentation_upper_ms'), ('motion', 'presentation_intervals_ms')):
            for quantile in ('p50', 'p95'):
                values = [b[scope][metric][quantile] for b in group['blocks'] if scope in b]
                if values:
                    group['block_statistics'][scope + '/' + quantile] = {'median': statistics.median(values), 'min': min(values), 'max': max(values), 'unit': 'ms'}
        for metric in ('input_p50_upper_delta_ms', 'input_p95_upper_delta_ms', 'animation_p95_interval_delta_ms', 'animation_gap_count_delta'):
            values = [b['degradation'][metric] for b in group['blocks'] if 'degradation' in b]
            if values:
                group['block_statistics']['paired/' + metric] = {'median': statistics.median(values), 'min': min(values),
                    'max': max(values), 'unit': 'count' if metric.endswith('count_delta') else 'ms'}
    return result
