# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""P4 native and toolkit scaling, resource accounting and offline validation."""
import base64
from concurrent.futures import ThreadPoolExecutor, wait
from contextlib import ExitStack
import copy
import hashlib
import math
from pathlib import Path
import re
import select
import subprocess
from threading import Event
import time

from . import BenchError
from .archive import atomic_json, decode_json, read_json
from .calibration import Lines, stop_process
from .conditions import compare_outputs, desired_profile, display_command, normalized_outputs, output_identities
from .diagnostics import user_command, stop_instrument, parse_probe
from .pixels import PNGRowCache, pattern_metrics, pattern_size, image_hash, save_capture
from . import resources, interactions, corpus, energy
from .input_isolation import PARK_COMMAND, POLICY as INPUT_POLICY
from .targets import MEASURED, measured

VERSION = 'p4-pattern-resources-v11'
PHASES = ('scaling','overhead')
SCALES = (1.0,1.25,1.5,1.75,2.0)
STATES = ('opened','snap-left','snap-right','maximized','restored')
# Retain the original v3 specification for archive reads; extend SPEC below.
SPEC_V3 = {'version':'p4-pattern-resources-v3','scales':list(SCALES),'states':list(STATES),'pattern_logical_size':[401,301],
        'capture_backend_fallback':False,'pixel_oracle':'coordinate-pattern-v1',
        'maximum_pattern_edge_overhang_pixels':2,'excluded_corner_radius_logical_pixels':8,
        'pattern_pointer_parking':'bottom-right-output-corner',
        'scaling_shortcuts':{'vela':{'maximize':'Meta+Up','restore':'Meta+Down'},
                             'plasma':{'maximize':'Meta+PageUp','restore':'Meta+PageUp'}},
        'resource_idle_seconds':30,'resource_settle_seconds':10,'resource_sample_interval_seconds':1,
        'active_animation_frames':1800,'hash_chunks':resources.HASH_CHUNKS,
        'capture_during_resource_measurement':False,'energy_required':False,
        'resource_transport_accounting':'exact-controller-child-pid-start-cgroup-command; separate-from-session',
        'scope':'native-wayland-pattern-and-reserved-uid-resources; application-corpus-incomplete'}
SPEC_V4=dict(SPEC_V3,version='p4-pattern-resources-v4',window_interaction=interactions.SPEC)
SPEC_V5=dict(SPEC_V4,version='p4-pattern-resources-v5',corpus=corpus.SPEC,
          scope='native-pattern-controlled-toolkit-corpus-and-uid-resources; families-incomplete')
SPEC_V6=dict(SPEC_V5,version='p4-pattern-resources-v6',pattern_pointer_parking='left-output-edge-midpoint',input_policy=INPUT_POLICY)
RESOURCE_CONDITIONS_V6=('idle','active-animation','window-interaction','local-hash')
RESOURCE_CONDITIONS=(*RESOURCE_CONDITIONS_V6, 'local-application')
SPEC_V7=dict(SPEC_V6, version='p4-pattern-resources-v7', resource_conditions=list(RESOURCE_CONDITIONS), corpus_settle_ms=corpus.SETTLE_MS,
          resource_between_conditions_seconds=2,
          local_application=resources.APPLICATION, shared_service_inventory=resources.SERVICE_SCOPE,
          energy=energy.SPEC,
          scope='native-pattern-controlled-toolkit-corpus-and-session-resources')
SPEC_V8=dict(SPEC_V7, version='p4-pattern-resources-v8', active_resource_sampling='fixed-period-until-completion-then-final-sample')
SPEC_V9=dict(SPEC_V8, version='p4-pattern-resources-v9', idle_resource_sampling='first-periodic-inventory-after-full-window')
SPEC_V10=dict(SPEC_V9, version='p4-pattern-resources-v10', local_application_identity=['toolkit_version', 'font_sha256'],
          active_process_required=True, powercap_wrap_interval='previous-read-start-to-current-read-end',
          scaling_restore_requires_maximized_state=True, after_configure_ms=corpus.AFTER_CONFIGURE_MS)
SPEC=dict(SPEC_V10, version=VERSION, pixel_oracle='coordinate-pattern-v2',
          collector_children='reaped-child-user-and-system-cpu',
          physical_checks=['animation-refresh', 'sampled-power-sources', 'primary-backlight'])
ACTIVE_VERSIONS = (SPEC_V10['version'], VERSION)
SESSION_VERSIONS = (SPEC_V7['version'], SPEC_V8['version'], SPEC_V9['version'], *ACTIVE_VERSIONS)
CORPUS_VERSIONS = (SPEC_V5['version'], SPEC_V6['version'], *SESSION_VERSIONS)


def require_window_instruments(host, layout, phases):
    """Reject previous builds without opening a display or an input device."""
    tools = layout.helper.parent
    pattern = host.run([str(tools / "vela-pattern"), "--describe"], check=False, timeout=10)
    if pattern.returncode or pattern.stdout.strip() != SPEC["pixel_oracle"]:
        raise BenchError("Rebuild vela-pattern with P4 support and refresh setup before takeover")
    commands = {"maximize", "restore", "maximize-toggle"}
    if "scaling" in phases:
        commands.update(("point", "repeatable-parking", "snap-left", "snap-right"))
    help_text = host.run([str(tools / "vela-bench-input"), "--help"], timeout=10).stdout
    if not commands.issubset(help_text.split()):
        raise BenchError("Rebuild vela-bench-input with P4 window commands and refresh setup before takeover")


def require_local_application(host, layout, setup):
    """Reject missing Qt prerequisites before starting any desktop."""
    from .host import trusted
    path = layout.helper.parent / corpus.CASES['qt-wayland']
    if str(path) not in setup['files']:
        raise BenchError(f'Local application workload requires installed {path.name} before takeover')
    trusted(path)
    description = decode_json(host.run([str(path), '--describe'], timeout=15).stdout)
    if (not isinstance(description, dict) or description.get('local_workload') != resources.APPLICATION['method']
            or description.get('toolkit') != 'Qt' or not isinstance(description.get('toolkit_version'), str)
            or not description['toolkit_version']
            or description.get('font_resolved') != resources.APPLICATION['font']
            or description.get('font_size_px') != resources.APPLICATION['font_size_px']
            or not re.fullmatch('[0-9a-f]{64}', str(description.get('font_sha256')))):
        raise BenchError('Missing fixed Qt workload or font. Rebuild vela-bench-corpus-qt and refresh setup')
    return description


def query_outputs(host,record,layout,target):
    raw=host.run(user_command(record,layout,'display',display_command(layout,target)),timeout=30).stdout
    return normalized_outputs(raw,target)


def apply_outputs(host,record,layout,target,outputs):
    # Private compositor tests have virtual outputs and no physical VT.
    # For a live session re-resolve the mode on the same monitors, including
    # when restoring scale 1 after a failed capture.
    physical = layout.root == Path('/')
    if physical:
        expected = record.get('output_identities')
        actual = query_outputs(host,record,layout,target)
        if not expected or output_identities(actual) != expected:
            raise BenchError('Connected monitor identities changed before scaling')
        primary, = (row for row in outputs if row['enabled'])
        mode = next(m for m in primary['modes'] if m['id'] == primary['current_mode_id'])
        fixed = {key: mode[key] for key in ('width', 'height', 'refresh_mhz')}
        outputs = desired_profile(actual, primary['name'], fixed)['outputs']
        for row in outputs:
            if row['enabled']:
                row['scale'] = primary['scale']
        record['before_input']()
    host.run(user_command(record,layout,'display',display_command(layout,target,outputs)),timeout=30)
    observed=query_outputs(host,record,layout,target)
    if physical and output_identities(observed) != expected:
        raise BenchError('Connected monitor identities changed during scaling')
    compare_outputs(observed,outputs)
    return observed


def scaling_actions(target,state):
    if target not in MEASURED:
        raise BenchError('Unknown scaling desktop')
    maximize,restore=(interactions.command(target,'maximize'),interactions.command(target,'restore'))
    return {'opened':[],'snap-left':['snap-left'],'snap-right':['snap-right'],
            'maximized':[maximize],'restored':[maximize,restore]}[state]


def scaling_transition(row, events, target, parking):
    """Return the last client state before restore, if one was requested."""
    injections = row.get('injections')
    if (not isinstance(injections, list) or not all(isinstance(r, dict) for r in injections)
            or [r.get('command') for r in injections] != scaling_actions(target, row['state'])):
        raise BenchError('Scaling actions were not verified before the captured configure')
    park = row.get('pointer_parking')
    if not isinstance(park, dict) or park.get('command') != parking:
        raise BenchError('Scaling pointer parking changed')
    previous = 0
    for receipt in [park, *injections]:
        before, after = receipt.get('before_monotonic_ns'), receipt.get('after_monotonic_ns')
        if (receipt.get('event') != 'injected' or type(before) is not int or type(after) is not int
                or not previous <= before <= after <= row['capture']['begin_monotonic_ns']
                or before > events[-1]['monotonic_ns']):
            raise BenchError('Scaling action/source ordering changed')
        previous = after
    if park['after_monotonic_ns'] > events[0]['monotonic_ns'] or events[0]['maximized']:
        raise BenchError('Scaling actions require a fresh, non-maximized client')
    if not injections:
        return None
    first = injections[0]['before_monotonic_ns']
    if events[0]['monotonic_ns'] >= first or any(e['maximized'] for e in events if e['monotonic_ns'] < first):
        raise BenchError('Scaling action did not start from a normal window')
    if row['state'] == 'restored':
        # A configure may arrive before the injector finishes releasing keys.
        # It must precede the *start* of the restore shortcut.
        second = injections[1]['before_monotonic_ns']
        prior = next(e for e in reversed(events) if e['monotonic_ns'] < second)
        if prior['monotonic_ns'] < first or not prior['maximized']:
            raise BenchError('Scaling restore lacks an intermediate maximized state')
        return prior
    return None


def scaling_geometry(state, mode, scale, size, origin=None):
    """Verify the physical work area in both client records and captures."""
    if state not in ('maximized', 'snap-left', 'snap-right'):
        return
    width, height = mode['width'], mode['height']
    left = width/2 if state == 'snap-right' else 0
    right = width/2 if state == 'snap-left' else width
    # Allow a side panel and frame, or a horizontal panel plus title bar.
    # Bound these in logical pixels so larger modes don't admit short tiles.
    dx = min(.1*width, 72*scale + 2)
    dy = min(.4*height, 128*scale + 2)
    w, h = size
    if not right-left-dx <= w <= right-left+2 or not height-dy <= h <= height+2:
        raise BenchError(f'Scaling {state} geometry incomplete')
    if origin is not None:
        x, y = origin
        if (abs(x-left) > dx or abs(x+w-right) > dx or abs(y) > dy or abs(y+h-height) > dy):
            raise BenchError(f'Scaling {state} is not aligned with the expected output edges')


def scaling_metrics(row,directory,profile,target,*,parking=PARK_COMMAND,row_cache=None,oracle=SPEC['pixel_oracle']):
    scale,state=row['scale'],row['state']
    if type(scale) is not float or scale not in SCALES or state not in STATES:
        raise BenchError('Unknown scaling condition')
    name=f'{target}-scale-{round(scale*100)}-{state}.png'
    path=directory/name
    if row.get('image_file') != name or image_hash(path) != row.get('image_sha256'):
        raise BenchError('Scaling capture image changed')
    backend=measured(target).capture
    capture=row['capture']
    if (capture.get('backend')!=backend or capture.get('event')!='capture' or capture.get('index')!=0
            or [capture.get('width'),capture.get('height')]!=[profile['mode']['width'],profile['mode']['height']]
            or any(type(capture.get(k)) is not int for k in ('begin_monotonic_ns','end_monotonic_ns'))
            or not 0 <= capture['begin_monotonic_ns'] <= capture['end_monotonic_ns']):
        raise BenchError('Scaling capture backend or clock changed')
    outputs=row['outputs']
    wanted=copy.deepcopy(profile['outputs'])
    for output in wanted:
        if output['enabled']:
            output['scale']=scale
    compare_outputs(outputs,wanted)
    events = row.get('pattern_events')
    if not isinstance(events, list) or not 1 <= len(events) <= 128 or events[-1] != row.get('pattern'):
        raise BenchError('Pattern summary differs from native configure evidence')
    mode = profile['mode']
    output_size = [mode['width'], mode['height']]
    previous = 0
    for index, event in enumerate(events, 1):
        if (not isinstance(event, dict) or event.get('method') != oracle
                or event.get('sequence') != index or type(event.get('monotonic_ns')) is not int
                or not previous <= event['monotonic_ns'] <= capture['begin_monotonic_ns']
                or type(event.get('maximized')) is not bool):
            raise BenchError('Pattern configure stream identity or ordering changed')
        # A fresh Wayland surface can draw at 1x before its preferred scale arrives.
        pattern_size(event, output_size, 1. if event.get('scale120') == 120 else scale)
        previous = event['monotonic_ns']
    if [events[0].get('logical_width'), events[0].get('logical_height')] != SPEC['pattern_logical_size']:
        raise BenchError('Scaling pattern did not start at its original logical size')
    prior = scaling_transition(row, events, target, parking)
    if prior is not None:
        scaling_geometry('maximized', mode, scale, pattern_size(prior, output_size, scale))
    meta = events[-1]
    logical=[meta.get('logical_width'),meta.get('logical_height')]
    if state in ('opened','restored') and (logical != SPEC['pattern_logical_size'] or meta.get('maximized') is not False):
        raise BenchError('Normal/restored pattern did not retain its original logical size')
    if state=='maximized' and meta.get('maximized') is not True:
        raise BenchError('Pattern did not acknowledge maximization')
    if state.startswith('snap-') and meta.get('maximized') is not False:
        raise BenchError('Pattern did not establish half-output geometry')
    result=pattern_metrics(path,meta,output_size,scale,row_cache=row_cache)
    # Pixel differences are the measured outcome, not an instrument failure.
    # Invalid identity/scale/capture/state still rejects the measurement.
    scaling_geometry(state, mode, scale, result['buffer_size'], result['origin'])
    return result


def run_scaling(host,record,directory,target,layout,profile,health,progress,result):
    keyboard=scene=None
    sysfs=None
    result['scale1_restored']=False
    try:
        with (directory/f'{target}-scaling.stderr').open('wb') as errors:
            keyboard=host.spawn([str(layout.helper.parent/'vela-bench-input'),'--desktop'],errors)
            lines=Lines(keyboard)
            ready=lines.next(time.monotonic()+5)
            sysfs=ready.get('sysfs','')
            if (ready.get('event')!='uinput-ready' or ready.get('method')!='linux-uinput-fixed-desktop-v1'
                    or ready.get('clock')!='CLOCK_MONOTONIC' or not re.fullmatch(r'/sys/devices/virtual/input/input[0-9]+',sysfs)):
                raise BenchError('Invalid scaling input device')
            time.sleep(.5)
            for scale in SCALES:
                wanted=copy.deepcopy(profile['outputs'])
                for output in wanted:
                    if output['enabled']:
                        output['scale']=scale
                health()
                observed=apply_outputs(host,record,layout,target,wanted)
                record.get('before_input', health)()
                keyboard.stdin.write((PARK_COMMAND+'\n').encode())
                keyboard.stdin.flush()
                parked=lines.next(time.monotonic()+5)
                parked['command']=PARK_COMMAND
                for state in STATES:
                    health()
                    label=f'{round(scale*100)}-{state}'
                    if progress:
                        progress('pattern/'+label)
                    scene=host.spawn(user_command(record,layout,'scene',
                        [str(layout.helper.parent/'vela-pattern'),'--benchmark','401','301'],runtime_seconds=60),errors)
                    scene_lines=Lines(scene)
                    meta=scene_lines.next(time.monotonic()+10)
                    injections=[]
                    time.sleep(.6)
                    actions=scaling_actions(target,state)
                    for action in actions:
                        health()
                        if 'before_input' in record:
                            record['before_input']()
                        keyboard.stdin.write((action+'\n').encode())
                        keyboard.stdin.flush()
                        injection=lines.next(time.monotonic()+5)
                        injection['command']=action
                        injections.append(injection)
                        time.sleep(.7)
                    # Drain already delivered configure/scale events, retaining
                    # all source records. A read barrier is not a timing metric.
                    drain_deadline=time.monotonic()+2
                    while scene_lines.pending or select.select([scene.stdout],[],[],.15)[0]:
                        if time.monotonic()>drain_deadline or len(scene_lines.records)>=128:
                            raise BenchError('Pattern configure stream did not settle')
                        meta=scene_lines.next(time.monotonic()+5)
                    command=user_command(record,layout,'capture',['/usr/bin/python3','-I',str(layout.helper),
                        '_capture',target,profile['primary'],'--one'],runtime_seconds=25)
                    captured=host.run(command,timeout=30)
                    row=decode_json(captured.stdout)
                    png=base64.b64decode(row.pop('png_base64'),validate=True)
                    for k in ('begin_monotonic_ns','end_monotonic_ns'):
                        row[k]=int(row[k])
                    name=f'{target}-scale-{label}.png'
                    save_capture(directory/name, png)
                    observation={'scale':scale,'state':state,'outputs':observed,'pattern':meta,
                        'pattern_events':scene_lines.records,'injections':injections,'pointer_parking':parked,'capture':row,
                        'image_file':name,'image_sha256':hashlib.sha256(png).hexdigest()}
                    result['scenarios'][label]=observation
                    try:
                        observation['metrics']=scaling_metrics(observation,directory,profile,target)
                    except (BenchError,ValueError,KeyError) as exc:
                        observation['error']=str(exc)
                        raise BenchError(f'Scaling {label}: {exc}') from exc
                    stop_process(scene)
                    scene=None
                    stop_instrument(host,record,layout,'scene')
            corpus.run(host,record,directory,target,layout,profile,health,progress,result,keyboard,lines,errors)
    finally:
        # A failed client or service stop must not prevent input release
        # or the attempt to restore and verify the original display profile.
        def restore_profile():
            apply_outputs(host, record, layout, target, profile['outputs'])
            result['scale1_restored'] = True

        def verify_removal():
            if sysfs:
                deadline = time.monotonic() + 2
                while Path(sysfs).exists() and time.monotonic() < deadline:
                    time.sleep(.05)
                if Path(sysfs).exists():
                    raise BenchError('Scaling input device was not removed')

        with ExitStack() as cleanup:
            cleanup.callback(restore_profile)
            cleanup.callback(verify_removal)
            cleanup.callback(stop_process, keyboard)
            cleanup.callback(stop_instrument, host, record, layout, 'scene')
            cleanup.callback(stop_process, scene)


def resource_animation_timeout(profile):
    refresh = (profile or {}).get('mode', {}).get('refresh_mhz')
    if type(refresh) is not int or refresh <= 0:
        raise BenchError('Animation workload needs a verified refresh rate')
    seconds = math.ceil(SPEC['active_animation_frames'] * 1000 / refresh) + 20
    if seconds > 110:
        raise BenchError('Animation workload exceeds the fixed 120-second instrument budget at this refresh')
    return seconds


def timed_work(operation, *args):
    """Timestamp return in the worker, even during a controller inventory."""
    output = operation(*args)
    return output, time.monotonic_ns()


def sample_active_work(future, health, sample):
    """Wake on completion instead of charging up to one idle second to fixed work."""
    interval = SPEC['resource_sample_interval_seconds']
    start = time.monotonic()
    deadline = start + 125
    tick = start + interval
    last_begin = None
    while not future.done():
        now = time.monotonic()
        if now >= deadline:
            raise BenchError('Resource workload deadline')
        # A long inventory must not create extra back-to-back samples.
        if tick <= now:
            tick += (1 + math.floor((now - tick) / interval)) * interval
        if wait((future,), timeout=min(tick, deadline) - now).done:
            break
        if time.monotonic() >= deadline:
            raise BenchError('Resource workload deadline')
        health()
        if not future.done():
            last_begin = sample()
        tick += interval
    result, completion = future.result()
    # A worker may have finished during the health check or inventory.
    # A snapshot already started after completion is itself the final one.
    if last_begin is None or last_begin < completion:
        sample()
    health()
    return result, completion


def resource_condition(host,record,directory,target,layout,label,health,progress,profile=None,*,private_slice=None,
                       conditions=None):
    if label not in RESOURCE_CONDITIONS:
        raise BenchError('Unknown fixed resource condition')
    if progress:
        progress('resources/'+label)
    animation_timeout = resource_animation_timeout(profile) if label == 'active-animation' else None
    rows=[]
    energy_samples=[]
    cpu_before=time.monotonic_ns()
    process=keyboard=None
    transport=None
    sysfs=None
    input_cleanup='not-started'
    completion = None
    cancelled = Event()

    def before_input():
        if cancelled.is_set():
            raise BenchError('Resource input cancelled')
        check = record.get('before_input')
        if check:
            check()
        if cancelled.is_set():
            raise BenchError('Resource input cancelled')

    def verify_removal():
        nonlocal input_cleanup
        if keyboard is None:
            return
        input_cleanup = 'unverified'
        if sysfs:
            deadline = time.monotonic() + 2
            while Path(sysfs).exists() and time.monotonic() < deadline:
                time.sleep(.05)
            if Path(sysfs).exists():
                input_cleanup = 'failed'
                raise BenchError('Window interaction input device was not removed')
            input_cleanup = 'passed'

    def inventory():
        rows.append(resources.snapshot(record['uid'], transport=transport, private_slice=private_slice))
        energy_samples.append(energy.sample(private=private_slice is not None))
        if conditions is not None:
            conditions.check(energy_samples[-1])
        return rows[-1]['begin_monotonic_ns']

    def sample():
        health()
        inventory()

    with (directory/f'{target}-resources-{label}.stderr').open('wb') as errors, ThreadPoolExecutor(max_workers=1) as pool:
        try:
            sample()
            if label=='idle':
                # Count from after the initial energy reading. If an inventory
                # straddles the boundary, wait for the next regular sample.
                start = energy_samples[0]['end_monotonic_ns']
                end = start + SPEC['resource_idle_seconds'] * 1_000_000_000
                while rows[-1]['begin_monotonic_ns'] < end:
                    time.sleep(SPEC['resource_sample_interval_seconds'])
                    if time.monotonic_ns() >= start + 125_000_000_000:
                        raise BenchError('Resource workload deadline')
                    sample()
                raw=''
            else:
                command=([str(layout.probe),'--frames',str(SPEC['active_animation_frames']),'--timeout',str(animation_timeout)] if label=='active-animation'
                         else [str(layout.helper.parent/'vela-pattern'),'--benchmark','401','301'] if label=='window-interaction'
                         else [str(layout.helper.parent/'vela-bench-corpus-qt'),'--local-workload'] if label=='local-application'
                         else ['/usr/bin/python3','-I',str(layout.helper),'_resource-workload'])
                if label=='window-interaction':
                    keyboard=host.spawn([str(layout.helper.parent/'vela-bench-input'),'--desktop'],errors)
                    key_lines=Lines(keyboard)
                    ready=key_lines.next(time.monotonic()+5)
                    candidate=ready.get('sysfs','')
                    if (ready.get('event')!='uinput-ready' or ready.get('method')!='linux-uinput-fixed-desktop-v1'
                            or ready.get('clock')!='CLOCK_MONOTONIC'
                            or not re.fullmatch(r'/sys/devices/virtual/input/input[0-9]+',candidate)):
                        raise BenchError('Invalid window interaction input device')
                    sysfs=candidate
                    time.sleep(.5)
                request=user_command(record,layout,'measurement',command,runtime_seconds=120)
                process=host.spawn(request,errors)
                # Private controllers and transports are both charged to the
                # same test slice. Only the reserved-UID path has an exception.
                if private_slice is None:
                    transport=resources.transport_identity(process,request)
                future=(pool.submit(timed_work,interactions.run,process,keyboard,target,profile,ready,key_lines,
                                    directory/f'{target}-window-interaction-failure.json',before_input)
                        if label=='window-interaction' else pool.submit(timed_work,process.communicate))
                # Close CPU and energy accounting before serializing client output.
                (output, _), completion = sample_active_work(future, health, inventory)
                if len(output) <= 8*1024*1024:
                    (directory/f'{target}-resources-{label}.work.jsonl').write_bytes(output)
                if (process.returncode or len(output)>8*1024*1024
                        or (label=='window-interaction' and process.poll() is not None)):
                    raise BenchError('Resource workload failed or output limit exceeded')
                raw=output.decode()
        finally:
            # Sampling can fail while the interaction worker is still running.
            cancelled.set()
            cleanup_end = None
            try:
                with ExitStack() as cleanup:
                    cleanup.callback(stop_instrument, host, record, layout, 'measurement')
                    cleanup.callback(stop_process, process)
                    cleanup.callback(verify_removal)
                    cleanup.callback(stop_process, keyboard)
                cleanup_end = time.monotonic_ns()
            finally:
                atomic_json(directory/f'{target}-resources-{label}.json',{'uid':record['uid'],'samples':rows,
                    'energy_samples':energy_samples,'controller_transport':transport,'controller_begin_monotonic_ns':cpu_before,
                    'controller_cleanup_end_monotonic_ns':cleanup_end,
                    **({'worker_completion_monotonic_ns':completion} if label!='idle' else {}),
                    **({'interaction_input_cleanup':input_cleanup} if label=='window-interaction' else {})})
    return resource_metrics(rows,record['uid'],label,raw,transport,target=target,profile=profile,
                            private_slice=private_slice,energy_samples=energy_samples,completion=completion)


def resource_metrics(rows,uid,label,raw,transport=None,*,target=None,profile=None,private_slice=None,energy_samples=None,
                     completion=None,method=VERSION):
    metrics=resources.metrics(rows,uid,transport,private_slice=private_slice)
    if method == VERSION and 'collector_children_cpu_seconds' not in metrics:
        raise BenchError('Missing collector child CPU accounting')
    if energy_samples is not None:
        metrics['energy'] = energy.metrics(energy_samples, rows)
    workloads = [{(p['pid'], p['start_ticks'], p['cgroup']) for p in row['processes']
                  if p['classification'] == 'benchmark-workload'} for row in rows]
    if method in ACTIVE_VERSIONS and private_slice is None and any(
            'vela-benchmark-measurement.service' not in group.split('/')
            for identities in workloads for _, _, group in identities):
        raise BenchError('Unexpected workload service during resource measurement')
    if private_slice is not None and label != 'idle' and not any(workloads):
        raise BenchError('No measurement service observed in the private resource slice')
    if label=='idle':
        if raw or metrics['elapsed_seconds']<SPEC['resource_idle_seconds']:
            raise BenchError('Resource idle window incomplete')
        if transport is not None or any(workloads):
            raise BenchError('Unexpected benchmark workload during idle sampling')
        if method in (SPEC_V9['version'], *ACTIVE_VERSIONS) and energy_samples is not None:
            interval = SPEC['resource_sample_interval_seconds'] * 1_000_000_000
            if any(row['begin_monotonic_ns'] < previous['end_monotonic_ns'] + interval
                   for row, previous in zip(rows[1:], energy_samples)):
                raise BenchError('Idle inventory taken before the sampling interval elapsed')
            deadline = energy_samples[0]['end_monotonic_ns'] + SPEC['resource_idle_seconds'] * 1_000_000_000
            if rows[-2]['begin_monotonic_ns'] >= deadline:
                raise BenchError('Unexpected extra idle inventory after the full window')
            if rows[-1]['begin_monotonic_ns'] < deadline:
                raise BenchError('Final idle inventory started before the end of the window')
    elif label=='active-animation':
        work=parse_probe(raw,frames=SPEC['active_animation_frames'],delay=0)
        metrics['workload']={'method':'native-client-fixed-animation','submitted':work['frames'],'presented':work['presented'],
                             'discarded':work['discarded']}
    elif label=='local-hash':
        work=decode_json(raw)
        if (work.get('event')!='local-work-complete' or work.get('method')!='fixed-sha256-corpus-v1'
                or work.get('chunks')!=resources.HASH_CHUNKS or work.get('bytes')!=len(resources.HASH_DATA)*resources.HASH_CHUNKS
                or work.get('digest')!=hashlib.sha256(resources.HASH_DATA).hexdigest()):
            raise BenchError('Local resource workload did not complete its fixed work')
        metrics['workload']=work
    elif label=='window-interaction':
        oracle = SPEC if method == VERSION else SPEC_V10
        metrics['workload']=interactions.audit(raw,target,profile,oracle=oracle['pixel_oracle'])
        if private_slice is not None:
            metrics['workload']['input_helper_cost'] = 'fixture included in private slice CPU and PSS'
    elif label=='local-application':
        metrics['workload'] = resources.application_metrics([decode_json(line) for line in raw.splitlines()], uid, rows)
    else:
        raise BenchError('Unknown resource condition')
    if label!='idle':
        # Presentation summaries do not carry a monotonic stamp; their last
        # feedback does. Keep this bound independent of process exit timing.
        if label=='active-animation':
            stamps=[decode_json(line) for line in raw.splitlines()]
            if method == VERSION:
                from .diagnostics import verify_refresh, verify_timed_commit
                verify_timed_commit(stamps)
                if private_slice is None:
                    verify_refresh(stamps, profile)
            begin=next(r['monotonic_ns'] for r in stamps if r.get('event')=='commit')
            end=max(r.get('received_monotonic_ns',0) for r in stamps)
        else:
            times = decode_json(raw) if label == 'window-interaction' else metrics['workload']
            begin=times.get('begin_monotonic_ns')
            end=times.get('end_monotonic_ns')
        if (type(begin) is not int or type(end) is not int or not rows[0]['cpu_end_monotonic_ns']<=begin<=end<=rows[-1]['cpu_begin_monotonic_ns']):
            raise BenchError('Resource samples do not cover the completed workload')
        if method in ACTIVE_VERSIONS:
            # Ignore inventories straddling launch or exit. The interaction
            # scene must also survive through the final CPU and PSS sample.
            active = [ids for row, ids in zip(rows[1:-1], workloads[1:-1])
                      if begin <= row['begin_monotonic_ns'] and row['end_monotonic_ns'] <= end]
            if workloads[0] or not active or not (live := set.intersection(*active)):
                raise BenchError('Missing or inconsistent workload process during the active interval')
            if label == 'window-interaction' and live.isdisjoint(workloads[-1]):
                raise BenchError('Window workload exited before the final resource sample')
        if completion is not None:
            if (type(completion) is not int or energy_samples is None or
                    not energy_samples[0]['end_monotonic_ns'] <= begin <= end <= completion or
                    not rows[-2]['begin_monotonic_ns'] < completion <= rows[-1]['begin_monotonic_ns']):
                raise BenchError('Resource completion must follow work and precede the final inventory')
            metrics.update(
                work_end_to_cpu_sample_ms=(rows[-1]['cpu_end_monotonic_ns'] - end) / 1e6,
                worker_end_to_inventory_ms=(rows[-1]['begin_monotonic_ns'] - completion) / 1e6,
                workload_samples_during_run=sum(bool(ids) for ids in workloads[1:-1]))
    return metrics


def run_workload(host,record,directory,target,layout,profile,phase,health,progress=None,*,private_slice=None):
    result={'schema':1,'method':VERSION,'spec':SPEC,'phase':phase,'status':'failed','scenarios':{},'failures':[],'family_complete':False}
    try:
        if phase=='scaling':
            run_scaling(host,record,directory,target,layout,profile,health,progress,result)
        elif phase=='overhead':
            health()
            conditions = None
            if private_slice is not None:
                resources.accounting_cgroup(record['uid'], private_slice)
                result.update(private_slice=private_slice, physical_acceptance=False)
            else:
                conditions = record.get('sampled_conditions') or energy.SampledConditions(record['measurement_conditions'])
            services = resources.system_inventory()
            atomic_json(directory / f'{target}-resources-system.json', services)
            result['settling_begin_monotonic_ns']=time.monotonic_ns()
            result['shared_system_services'] = resources.audit_system_inventory(services, result['settling_begin_monotonic_ns'])
            time.sleep(SPEC['resource_settle_seconds'])
            health()
            result['settling_end_monotonic_ns']=time.monotonic_ns()
            result['condition_settling'] = {}
            for label in RESOURCE_CONDITIONS:
                if result['scenarios']:
                    # The previous resource_condition has closed its client
                    # and verified the measurement service is no longer active.
                    begin = time.monotonic_ns()
                    time.sleep(SPEC['resource_between_conditions_seconds'])
                    result['condition_settling'][label] = {
                        'begin_monotonic_ns': begin, 'end_monotonic_ns': time.monotonic_ns()}
                    health()
                result['scenarios'][label]={'resources':resource_condition(host,record,directory,target,layout,label,
                                                   health,progress,profile,private_slice=private_slice,conditions=conditions)}
        else:
            raise BenchError('Unknown P4 phase')
        result['status']='passed'
    except (BenchError,OSError,ValueError,KeyError,TypeError,subprocess.TimeoutExpired) as exc:
        result['failures'].append(str(exc))
    finally:
        atomic_json(directory/f'{target}-measurements.json',result)
    return result


def audit_condition_timing(source, label, previous_end, intervals):
    """Bind the unmeasured pause to cleanup and the next controller start."""
    if label != 'idle':
        interval = intervals[label]
        if not isinstance(interval, dict):
            raise BenchError('Missing resource settling interval')
        begin, end = interval.get('begin_monotonic_ns'), interval.get('end_monotonic_ns')
        minimum = SPEC['resource_between_conditions_seconds'] * 1_000_000_000
        if (type(begin) is not int or type(end) is not int
                or not previous_end <= begin <= end - minimum):
            raise BenchError(f'Invalid resource settling interval before {label}')
        previous_end = end
    start = source.get('controller_begin_monotonic_ns')
    cleanup = source.get('controller_cleanup_end_monotonic_ns')
    if (type(start) is not int or type(cleanup) is not int
            or not previous_end <= start <= source['samples'][0]['begin_monotonic_ns']
            or cleanup < source['energy_samples'][-1]['end_monotonic_ns']):
        raise BenchError(f'Resource timing overlaps settling or cleanup for {label}')
    return cleanup


def audit_measurements(directory,target,profile,phase,*,private_slice=None,sampled=None):
    directory=Path(directory)
    saved=read_json(directory/f'{target}-measurements.json')
    legacy=saved.get('method')==SPEC_V3['version']
    specs={spec['version']:spec for spec in (SPEC_V3,SPEC_V4,SPEC_V5,SPEC_V6,SPEC_V7,SPEC_V8,SPEC_V9,SPEC_V10,SPEC)}
    full_resources = saved.get('method') in SESSION_VERSIONS
    if (saved.get('private_slice') != private_slice or private_slice is not None and
            (phase != 'overhead' or not full_resources or saved.get('physical_acceptance') is not False)):
        raise BenchError('Private resource evidence requires a separate slice audit')
    if (saved.get('schema')!=1 or saved.get('method') not in specs
            or saved.get('spec')!=specs.get(saved.get('method')) or saved.get('phase')!=phase
            or saved.get('status')!='passed' or saved.get('failures')!=[] or saved.get('family_complete') is not False):
        raise BenchError('P4 workload failed or specification changed')
    if phase=='scaling':
        expected=[f'{round(scale*100)}-{state}' for scale in SCALES for state in STATES]
        parking=PARK_COMMAND if full_resources or saved['method']==SPEC_V6['version'] else 'point 65535 65535'
        # Successive captures share most rows. Every image is still opened, hashed
        # and fully checked. The live path decodes without this cache.
        row_cache = PNGRowCache()
        corpus_cases = []
        if saved['method'] in CORPUS_VERSIONS:
            corpus_cases = corpus.audit(saved, directory, profile, target, parking=parking, settling=full_resources,
                after_configure_ms=saved['spec'].get('after_configure_ms', corpus.SETTLE_MS['quiet']), row_cache=row_cache)
        if sorted(saved['scenarios'])!=sorted(expected+corpus_cases) or saved.get('scale1_restored') is not True:
            raise BenchError('Incomplete scaling matrix or scale restoration')
        previous_end=-1
        for name in expected:
            row=saved['scenarios'][name]
            if name!=f"{round(row['scale']*100)}-{row['state']}" or row.get('metrics')!=scaling_metrics(
                    row, directory, profile, target, parking=parking, row_cache=row_cache, oracle=saved['spec']['pixel_oracle']):
                raise BenchError('Scaling summary differs from original pixels')
            if row['pattern_events'][0]['monotonic_ns']<previous_end:
                raise BenchError('Scaling evidence order changed')
            previous_end=row['capture']['end_monotonic_ns']
        if corpus_cases and min(saved['scenarios'][name]['source_events'][0]['monotonic_ns'] for name in corpus_cases)<previous_end:
            raise BenchError('Corpus evidence precedes native pattern completion')
    elif phase=='overhead':
        labels=(('idle','active-animation','local-hash') if legacy else
                RESOURCE_CONDITIONS if full_resources else RESOURCE_CONDITIONS_V6)
        if set(saved['scenarios'])!=set(labels):
            raise BenchError('Incomplete resource matrix')
        began,ended=saved.get('settling_begin_monotonic_ns'),saved.get('settling_end_monotonic_ns')
        if type(began) is not int or type(ended) is not int or not 0<=began<=ended-SPEC['resource_settle_seconds']*1_000_000_000:
            raise BenchError('Resource startup settling interval unavailable')
        if full_resources:
            intervals = saved.get('condition_settling')
            if not isinstance(intervals, dict) or set(intervals) != set(labels[1:]):
                raise BenchError('Incomplete resource settling intervals')
            services = read_json(directory / f'{target}-resources-system.json')
            if resources.audit_system_inventory(services, began) != saved.get('shared_system_services'):
                raise BenchError('Shared system inventory differs from raw evidence')
        session=read_json(directory/f'{target}-session.json')
        if session.get('private_slice') != private_slice:
            raise BenchError('Session resource accounting boundary changed')
        uid=session.get('session',{}).get('User','')
        if not isinstance(uid,str) or not uid.isdigit() or int(uid)<=0:
            raise BenchError('Missing reserved session UID')
        previous_end=ended
        conditions = None
        if saved['method'] == VERSION and private_slice is None:
            state = read_json(directory/'state.json')
            snapshot = state['conditions_snapshot']
            if not isinstance(snapshot, dict) or snapshot.get('profile') != profile:
                raise BenchError('Resource conditions differ from the physical session')
            conditions = sampled or energy.SampledConditions(snapshot)
            # A source unreadable at the greeter may have a known state only
            # in a bracketing readback. Every known value must agree.
            if snapshot.get('source') == 'declared-wayland-greeter':
                suffixes = ('conditions', 'conditions-before', 'conditions-after') if 'suite_identity' in state else ('conditions',)
                for suffix in suffixes:
                    conditions.check_sources(read_json(directory/f'{target}-{suffix}.json')['power_sources'])
        for label in labels:
            sample=saved['scenarios'][label]
            source=read_json(directory/f'{target}-resources-{label}.json')
            if (source['uid']!=int(uid) or not source.get('samples')
                    or source['samples'][0]['begin_monotonic_ns']<previous_end):
                raise BenchError('Resource inventory differs from the measured session or settling interval')
            raw='' if label=='idle' else (directory/f'{target}-resources-{label}.work.jsonl').read_text()
            if label=='window-interaction' and source.get('interaction_input_cleanup')!='passed':
                raise BenchError('Window interaction input cleanup was not verified')
            if private_slice is not None:
                if session.get('controller_no_new_privileges') is not True or any(
                        resources.private_desktop(row, target, session.get('controller_pid')) != session.get('desktop_processes')
                        for row in source['samples']):
                    raise BenchError('Private desktop identity changed during resource measurement')
            energy_samples = None
            if full_resources:
                energy_samples = source.get('energy_samples')
                if not isinstance(energy_samples, list):
                    raise BenchError('Missing energy samples for the resource condition')
            completion = source.get('worker_completion_monotonic_ns')
            if saved['method'] in (SPEC_V8['version'], SPEC_V9['version'], *ACTIVE_VERSIONS) and label != 'idle':
                if type(completion) is not int:
                    raise BenchError('Missing resource completion observation')
            elif 'worker_completion_monotonic_ns' in source:
                raise BenchError('Unexpected resource completion observation')
            if sample!={'resources':resource_metrics(source['samples'],source['uid'],label,raw,
                                                    source.get('controller_transport'),target=target,profile=profile,
                                                    private_slice=private_slice,energy_samples=energy_samples,
                                                    completion=completion,method=saved['method'])}:
                raise BenchError('Resource summary differs from raw process/cgroup evidence')
            if conditions is not None:
                for reading in energy_samples:
                    conditions.check(reading)
            previous_end = (audit_condition_timing(source, label, previous_end, intervals)
                            if full_resources else source['samples'][-1]['end_monotonic_ns'])
    else:
        raise BenchError('Unknown P4 phase')
    return saved
