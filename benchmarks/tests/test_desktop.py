# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
import copy
from contextlib import contextmanager, nullcontext
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from vela_bench import BenchError
from vela_bench.archive import atomic_json
from vela_bench.desktop_base import (MAX_CAPTURE_RECORD_BYTES, MAX_PNG_BYTES, SCENE, SPEC,
                                     action_metrics, drag_path, validate_frames)
from vela_bench.desktop_base import audit_observation as audit_base_observation
from vela_bench import desktop
from vela_bench.campaign import execution_selection
from vela_bench.cli import main


# The scene, keyboard and capture processes of a base observation, without
# uinput, GUI, PAM or host services. The captures after the first two wait
# for the keyboard's first receipt (argv[2] appears), so they always follow
# the drag's first input, however the controller is scheduled. The wrong
# marker (0x715800 after the first two) still fails the action's analysis.
FAKE_DESKTOP = '''import base64,json,os,struct,sys,time
kind,signal=sys.argv[1:3]
def emit(row): print(json.dumps(row),flush=True)
if kind=='scene':
    emit({'event':'scene-ready','protocol':'wayland','width':640,'height':360})
    emit({'event':'move-request','accepted':True})
    time.sleep(30)
elif kind=='input':
    emit({'event':'uinput-ready','method':'linux-uinput-fixed-desktop-v1','clock':'CLOCK_MONOTONIC',
          'sysfs':'/sys/devices/virtual/input/input999999999'})
    for i,line in enumerate(sys.stdin,1):
        if line=='quit\\n': break
        stamp=time.monotonic_ns()
        emit({'event':'injected','action_id':i,'before_monotonic_ns':stamp,'after_monotonic_ns':stamp+1})
        if i==1: open(signal,'w').close()
else:
    png=base64.b64encode(b'\\x89PNG\\r\\n\\x1a\\n'+b'\\0'*8+struct.pack('!II',1280,720)).decode()
    for i in range(12):
        if i==2:
            deadline=time.monotonic()+10
            while not os.path.exists(signal) and time.monotonic()<deadline: time.sleep(.005)
        stamp=time.monotonic_ns()
        emit({'event':'capture','index':i,'backend':'ext-image-copy-capture-v1','width':1280,'height':720,
              'begin_monotonic_ns':str(stamp),'end_monotonic_ns':str(stamp+1),'tiles':[0]*576,
              'markers':[{'marker':'vela-frame-id-v2','frame':0x715000 if i<2 else 0x715800,
                          'x':32+18*max(0,i-2),'y':32}],'png_base64':png})
        time.sleep(.02)
'''


def frames(kind='launcher-open'):
    rows=[]
    for i in range(12):
        tiles=[0]*576
        markers=[{'marker':'vela-frame-id-v2','frame':SCENE,'x':32,'y':32}]
        if i>=2:
            if kind=='launcher-open':
                tiles[:20]=[0xffffff]*20
            if kind=='desktop-hide':
                markers=[]
            if kind=='drag':
                markers[0]['x'] += (0, 36, 54, 72, 108, 126, 144, 162, 162, 162)[i-2]
        if kind=='desktop-restore':
            if i<2:
                markers=[]
        rows.append({'event':'capture','index':i,'backend':'ext-image-copy-capture-v1','width':1280,'height':720,
                     'begin_monotonic_ns':(100+i*100)*1_000_000,'end_monotonic_ns':(110+i*100)*1_000_000,
                     'tiles':tiles,'markers':markers})
    return rows


def actions(kind='launcher-open', *, width=1280, height=720):
    if kind == 'drag':
        path = drag_path({'x': 32, 'y': 32}, width, height)
        commands = [path[0], 'down', *path[1:], 'up']
        times = [211, 215, *(316 + i*75 for i in range(9)), 1211]
    else:
        commands = {'launcher-open': ['launcher'], 'desktop-hide': ['desktop'], 'desktop-restore': ['desktop']}[kind]
        times = [211]
    return [{'event':'injected','command':c,'before_monotonic_ns':t*1_000_000,
             'after_monotonic_ns':(t+1)*1_000_000} for c,t in zip(commands,times,strict=True)]


class DesktopObservation(unittest.TestCase):
    def test_observe_report_distinguishes_unavailable_panel_motion_from_zero(self):
        from vela_bench.campaign import render_export
        actions = []
        for name, count in (("panel-open", None), ("panel-close", 0)):
            metrics = {"maximum_capture_gap_ms": 133, "unchanged_adjacent_observations": count,
                       "longest_observed_unchanged_interval_upper_ms": count,
                       "first_observed_response_lower_ms": 1, "first_observed_response_upper_ms": 81}
            actions.append(dict(id=name, kind="launcher-open" if count is None else "launcher-close",
                                metrics=metrics, captures=[{"image_file": "sample.png"}]))
        actions.append(dict(id="window-drag", kind="drag", captures=[{"image_file": "sample.png"}],
                            metrics={"distance_pixels": 162, "movement_observation": "endpoint-only",
                                     "longest_observed_unchanged_interval_upper_ms": None}))
        data = dict(execution_mode="observe", run_id="a"*32, stage="done", selection_complete=True,
                    qualification={"status": "not-requested"}, plan={}, blocks=[], families={},
                    observations=[dict(id="motion-vela-r1", phase="motion", result={"actions": actions})])
        with patch("vela_bench.campaign.atomic_text") as write:
            render_export(Path("/unused"), data)
        html = write.call_args.args[1]
        self.assertIn("Too few intermediate samples", html)
        self.assertIn("Destination verified · trajectory unobserved · 162.0 physical pixels", html)
        self.assertNotIn("Identified movement", html)
        self.assertEqual(html.count("Unchanged adjacent observations 0"), 1)
        self.assertEqual(html.count("Longest observed pause upper bound 0.0 ms"), 1)
        self.assertEqual(html.count("Maximum capture gap 133.0 ms"), 2)

    def test_response_is_only_a_capture_upper_bound_and_static_or_unsettled_ui_is_refused(self):
        rows=frames()
        events=actions()
        result=action_metrics(rows,events,'launcher-open')
        self.assertEqual(result['first_observed_response_lower_ms'],0)
        self.assertEqual(result['first_observed_response_upper_ms'],99)
        self.assertFalse(result['fine_grained_motion'])
        for broken in ('unchanged','tiny','unsettled','closed-again','no-baseline','wrong-action'):
            with self.subTest(broken=broken):
                data=copy.deepcopy(rows)
                injected=copy.deepcopy(events)
                if broken=='unchanged':
                    for row in data:
                        row['tiles']=[0]*576
                elif broken=='tiny':
                    for row in data[2:]:
                        row['tiles']=[0xffffff]*2+[0]*574
                elif broken=='unsettled':
                    data[-1]['tiles']=[0]*576
                elif broken=='closed-again':
                    for row in data[-2:]:
                        row['tiles']=[0]*576
                elif broken=='no-baseline':
                    injected[0]['before_monotonic_ns']=1
                else:
                    injected[0]['command']='pulse'
                with self.assertRaises(BenchError):
                    action_metrics(data,injected,'launcher-open')

    def test_unstarted_observation_export_requires_one_known_method_across_targets(self):
        from vela_bench.campaign import observation_families, read_export
        from vela_bench.discovery import file_hash
        from vela_bench.model import fingerprint
        output = Path(self.enterContext(tempfile.TemporaryDirectory()))
        current = {'targets': {'vela': {}, 'plasma': {}}}
        plan = execution_selection(current, ['vela', 'plasma'], case='observe', fast=True, seed=0,
                                   phases=['motion'], exercise=False)
        plan.update(run_id='a' * 32, context=current)
        schedule = plan['execution']

        def reopen(spec=desktop.SPEC, *, schedule_revision=None, **first_changes):
            # Rehash the checkpoint so only the method bindings can catch a
            # mixed schedule. No result or pilot receipt exists before launch.
            plan['scenario_revision'] = spec['version']
            schedule['scenario_revision'] = schedule_revision or spec['version']
            for block in schedule['blocks']:
                block.update(workload=spec['version'], measurement_spec=spec)
            schedule['blocks'][0].update(first_changes)
            schedule.pop('fingerprint')
            schedule['fingerprint'] = fingerprint(schedule)
            plan['blocks'] = [dict(b, fault=None) for b in schedule['blocks']]
            data = dict(kind=plan['kind'], run_id=plan['run_id'], plan=plan, stage='running', revision=1,
                        execution_id=None, execution_mode='observe', full_suite_complete=False,
                        performance_comparison_available=False, selection_complete=False,
                        blocks=[dict(b, status='not-run') for b in plan['blocks']], observations=[],
                        measurement_blocks_executed=0, families=observation_families(plan, []))
            atomic_json(output / 'campaign-plan.json', plan)
            atomic_json(output / 'campaign-manifest.json', dict(stage='running', plan_fingerprint=fingerprint(plan)))
            atomic_json(output / 'summary.json', data)
            files = {name: file_hash(output / name) for name in ('campaign-plan.json', 'campaign-manifest.json', 'summary.json')}
            atomic_json(output / 'manifest.json', dict(kind='execution-campaign-export', schema=1,
                                                      run_id=plan['run_id'], files=files))
            return read_export(output)

        for revision, spec in desktop.SPECS.items():
            with self.subTest(revision=revision):
                self.assertEqual(reopen(spec)['plan'], plan)
        old = desktop.SPEC_V6
        for changes in (dict(workload=old['version'], measurement_spec=old), dict(workload=old['version']),
                        dict(measurement_spec=old), dict(schedule_revision=old['version']),
                        dict(measurement_executed=False), dict(spec={'version': 'unknown'})):
            with self.subTest(changes=changes), self.assertRaisesRegex(BenchError, 'observation method'):
                reopen(**changes)

    def test_drag_requires_identified_visible_window_movement_and_fixed_input(self):
        rows=frames('drag')
        events=actions('drag')
        result=action_metrics(rows,events,'drag')
        self.assertGreater(result['distance_pixels'],80)
        self.assertIsNone(result['missed_refreshes'])
        for broken in ('stationary','wrong-window','short-path','invalid-input','altered-point'):
            with self.subTest(broken=broken):
                data=copy.deepcopy(rows)
                injected=copy.deepcopy(events)
                if broken=='stationary':
                    for row in data:
                        row['markers'][0]['x']=32
                elif broken=='wrong-window':
                    data[-1]['markers'][0]['frame']=123
                elif broken=='short-path':
                    data[-1]['markers'][0]['x']=33
                elif broken=='altered-point':
                    injected[4]['command']='point 1 1'
                else:
                    injected[-1]['command']='down'
                with self.assertRaises(BenchError):
                    action_metrics(data,injected,'drag')

    def test_base_launcher_lower_bound_subtracts_injection_end(self):
        rows = frames('launcher-open')
        for row in rows[2:5]:
            row['tiles'] = [0] * 576  # visible from capture 5 (begin 600 ms, end 610 ms)
        events = actions('launcher-open')  # before=211 ms, after=212 ms
        result = action_metrics(rows, events, 'launcher-open')
        # Capture 4 (begin 500 ms) was unchanged; capture 5 (end 610 ms) changed.
        self.assertEqual(result['first_observed_response_lower_ms'], 500 - 212)
        self.assertEqual(result['first_observed_response_upper_ms'], 610 - 211)
        events[0]['after_monotonic_ns'] = events[0]['before_monotonic_ns']
        zero = action_metrics(rows, events, 'launcher-open')
        self.assertEqual(zero['first_observed_response_lower_ms'], 500 - 211)
        self.assertEqual(zero['first_observed_response_upper_ms'], 610 - 211)

    def test_lines_reader_supports_large_records_and_enforces_limit(self):
        import json
        import os
        from types import SimpleNamespace
        from vela_bench.calibration import Lines
        # A 12 MiB PNG base64-encodes to 16 MiB; verify the shared budget has room for metadata.
        self.assertGreater(MAX_CAPTURE_RECORD_BYTES, ((MAX_PNG_BYTES + 2) // 3) * 4 + 65536)
        r_fd, w_fd = os.pipe()
        payload = json.dumps({'event': 'capture', 'blob': 'A' * 200_000}).encode() + b'\n'
        try:
            proc = SimpleNamespace(stdout=os.fdopen(r_fd, 'rb', buffering=0))
            with os.fdopen(w_fd, 'wb', buffering=0) as writer:
                # Write in chunks from a helper thread so the pipe doesn't block.
                import threading
                t = threading.Thread(target=lambda: (writer.write(payload), writer.close()))
                t.start()
                lines = Lines(proc, max_record_bytes=len(payload))
                row = lines.next(1e12)
                t.join(timeout=5)
            self.assertEqual(len(row['blob']), 200_000)
        finally:
            proc.stdout.close()
        r_fd, w_fd = os.pipe()
        try:
            proc = SimpleNamespace(stdout=os.fdopen(r_fd, 'rb', buffering=0))
            with os.fdopen(w_fd, 'wb', buffering=0) as writer:
                writer.write(b'{"a":"' + b'x' * 200 + b'"}\n')
            lines = Lines(proc, max_record_bytes=64)
            with self.assertRaisesRegex(BenchError, 'Oversized'):
                lines.next(1e12)
        finally:
            proc.stdout.close()

    def test_base_cleanup_error_still_verifies_uinput_and_preserves_action_evidence(self):
        import subprocess
        import sys
        from types import SimpleNamespace
        from vela_bench.desktop_base import run_observation
        from vela_bench.host import HostOperationError, Layout
        from vela_bench.archive import read_json
        script = FAKE_DESKTOP
        class Host:
            def spawn(self, command, errors):
                kind = 'input' if command[0].endswith('vela-bench-input') else 'capture' if '_capture' in command else 'scene'
                return subprocess.Popen([sys.executable, '-c', script, kind, str(signal)], stdin=subprocess.PIPE,
                                        stdout=subprocess.PIPE, stderr=errors, bufsize=0)
            def run(self, command, **kwargs):
                if any('vela-benchmark-scene.service' in str(part) for part in command):
                    raise HostOperationError(command, 1, '', 'show timed out')
                return SimpleNamespace(returncode=0, stdout='inactive\n', stderr='')
        with tempfile.TemporaryDirectory() as tmp:
            directory = Path(tmp)
            signal = directory / 'first-receipt'
            result = run_observation(Host(), {'uid': 1001, 'gid': 1001}, directory, 'vela', Layout(directory),
                                     {'primary': 'HEADLESS-1', 'mode': {'width': 1280, 'height': 720}}, 'motion', lambda: None)
            self.assertEqual(result['status'], 'failed')
            self.assertEqual(result['uinput_cleanup'], 'passed')
            self.assertEqual(len(result['actions']), 1)
            self.assertEqual(len(result['actions'][0]['captures']), 12)
            self.assertTrue(any('0x715000' in f for f in result['failures']), result['failures'])
            self.assertTrue(any('Scene cleanup:' in f for f in result['failures']), result['failures'])
            self.assertEqual(read_json(directory / 'vela-desktop.json'), result)

    def test_failed_marker_analysis_keeps_all_captures_and_injections_in_the_report(self):
        import subprocess
        import sys
        from types import SimpleNamespace
        from vela_bench.desktop_base import run_observation
        from vela_bench.host import Layout
        from vela_bench.archive import read_json
        # Pipe/controller fixture: no uinput, GUI, PAM or host service calls.
        # Reproduce the real failure only after the twelve captures complete.
        script = FAKE_DESKTOP
        class Host:
            def spawn(self, command, errors):
                kind='input' if command[0].endswith('vela-bench-input') else 'capture' if '_capture' in command else 'scene'
                return subprocess.Popen([sys.executable,'-c',script,kind,str(signal)],stdin=subprocess.PIPE,
                                        stdout=subprocess.PIPE,stderr=errors,bufsize=0)
            def run(self, command, **kwargs):
                return SimpleNamespace(returncode=0,stdout='inactive\n',stderr='')
        with tempfile.TemporaryDirectory() as tmp:
            directory=Path(tmp)
            signal=directory/'first-receipt'
            result=run_observation(Host(),{'uid':1001,'gid':1001},directory,'vela',Layout(directory),
                                   {'primary':'HEADLESS-1','mode':{'width':1280,'height':720}},'motion',lambda:None)
            self.assertEqual(result['status'],'failed')
            self.assertEqual(result['uinput_cleanup'],'passed')
            self.assertIn('0x715000',result['failures'][0])
            self.assertEqual(len(result['actions']),1)
            evidence=result['actions'][0]
            self.assertEqual(len(evidence['captures']),12)
            self.assertEqual(len(evidence['injections']),12)
            self.assertIn('observed IDs',evidence['error'])
            self.assertNotIn('metrics',evidence)
            self.assertEqual(read_json(directory/'vela-desktop.json'),result)
            self.assertEqual(len(list(directory.glob('vela-desktop-window-drag-*.png'))),12)

    def run_fake_base(self, directory, *, failing_unit=None, exit_code=0, stop=None, phase=None,
                      health=None, before_input=None):
        import subprocess
        import sys
        from types import SimpleNamespace
        from vela_bench.desktop_base import run_observation
        from vela_bench.host import HostOperationError, Layout
        signal = directory / 'first-receipt'
        class Host:
            def spawn(self, command, errors):
                kind = 'input' if command[0].endswith('vela-bench-input') else 'capture' if '_capture' in command else 'scene'
                script = FAKE_DESKTOP + (f'\nsys.exit({exit_code})\n' if kind == 'capture' else '')
                return subprocess.Popen([sys.executable, '-c', script, kind, str(signal)], stdin=subprocess.PIPE,
                                        stdout=subprocess.PIPE, stderr=errors, bufsize=0)
            def run(self, command, **kwargs):
                if failing_unit and any(failing_unit in str(part) for part in command):
                    raise HostOperationError(command, 1, '', 'show timed out')
                return SimpleNamespace(returncode=0, stdout='inactive\n', stderr='')
        observe = desktop.run_observation if phase else run_observation
        record = {'uid': 1001, 'gid': 1001}
        if before_input:
            record['before_input'] = before_input
        with patch('vela_bench.desktop_base.stop_process', side_effect=stop) if stop else nullcontext():
            return observe(Host(), record, directory, 'vela', Layout(directory),
                           {'primary': 'HEADLESS-1', 'mode': {'width': 1280, 'height': 720}}, phase or 'motion',
                           health or (lambda: None))

    def test_base_drag_session_loss_cancels_worker_move_and_releases_button(self):
        from threading import Event, current_thread
        worker_check, stop = Event(), Event()
        capture_thread = current_thread()
        pressed = False
        def before_input():
            nonlocal pressed
            if current_thread() is capture_thread:
                pressed = True
            else:
                worker_check.set()
                stop.wait(3)

        def health():
            if pressed:
                self.assertTrue(worker_check.wait(3))
                raise BenchError('session lost during drag')

        with tempfile.TemporaryDirectory() as tmp, patch('vela_bench.desktop_base.Event', return_value=stop):
            result = self.run_fake_base(Path(tmp), health=health, before_input=before_input)
        self.assertIn('session lost during drag', result['failures'])
        self.assertEqual([r['command'] for r in result['actions'][0]['injections']],
                         [actions('drag')[0]['command'], 'down', 'up'])

    def test_invalid_input_identity_preserves_failed_observation(self):
        from vela_bench.archive import read_json
        broken = FAKE_DESKTOP.replace("'/sys/devices/virtual/input/input999999999'", "[1]")
        for phase in ('motion', 'slow-apps'):
            with self.subTest(phase=phase), tempfile.TemporaryDirectory() as tmp, patch(__name__ + '.FAKE_DESKTOP', broken):
                result = self.run_fake_base(Path(tmp), phase=phase)
                self.assertEqual(result['status'], 'failed')
                self.assertEqual(result['uinput_cleanup'], 'failed')
                self.assertIn('Invalid desktop uinput identity', result['failures'][0])
                self.assertEqual(read_json(Path(tmp) / 'vela-desktop.json'), result)

    def test_capture_cleanup_failure_keeps_the_trace_and_fails_alone(self):
        with tempfile.TemporaryDirectory() as tmp:
            result = self.run_fake_base(Path(tmp), failing_unit='vela-benchmark-capture.service')
        self.assertEqual(result['status'], 'failed')
        self.assertTrue(result['failures'][0].startswith('Capture cleanup:'), result['failures'])
        action, = result['actions']
        self.assertEqual((len(action['captures']), len(action['injections'])), (12, 12))
        self.assertIn('show timed out', action['cleanup_error'])
        self.assertNotIn('error', action)

    def test_capture_cleanup_failure_never_replaces_the_capture_error(self):
        with tempfile.TemporaryDirectory() as tmp:
            result = self.run_fake_base(Path(tmp), failing_unit='vela-benchmark-capture.service', exit_code=1)
        self.assertEqual(result['failures'][0], 'Desktop capture failed')
        action, = result['actions']
        self.assertEqual(action['error'], 'Desktop capture failed')
        self.assertIn('show timed out', action['cleanup_error'])
        self.assertEqual(len(action['captures']), 12)

    def test_base_and_extended_drag_save_both_capture_and_release_errors(self):
        from vela_bench import desktop_base
        from vela_bench.archive import read_json

        script = FAKE_DESKTOP.replace("'markers':", "'rectangles':{str(0x715000):[16,16,640,360]},'markers':")
        pulse = desktop_base.DesktopInput.pulse
        for phase in (None, 'slow-apps'):
            pressed = False

            def inject(stream, command, *args, **kwargs):
                nonlocal pressed
                if command == 'up':
                    raise BenchError('release unavailable')
                receipt = pulse(stream, command, *args, **kwargs)
                if command == 'down':
                    pressed = True
                return receipt

            def health():
                if pressed:
                    raise BenchError('capture interrupted')

            with (self.subTest(phase=phase), tempfile.TemporaryDirectory() as tmp,
                  patch(__name__ + '.FAKE_DESKTOP', script), patch.object(desktop.Controller, 'start'),
                  patch.object(desktop.Controller, 'simple'), patch.object(desktop_base.DesktopInput, 'pulse', inject)):
                self.run_fake_base(Path(tmp), health=health, phase=phase)
                saved = read_json(Path(tmp) / 'vela-desktop.json')
                self.assertEqual(saved['status'], 'failed')
                self.assertEqual(saved['uinput_cleanup'], 'passed')
                expected = ['capture interrupted', 'Pointer release failed: release unavailable']
                self.assertEqual(saved['actions'][0]['error'].splitlines(), expected)
                self.assertEqual(saved['failures'][0].splitlines(), expected)

    def test_a_child_that_outlives_kill_does_not_stop_the_rest_of_cleanup(self):
        import subprocess
        from vela_bench.archive import read_json
        from vela_bench.calibration import stop_process
        stopped = []
        def stop(process):
            stop_process(process)
            if process is not None:
                stopped.append(process.args[3])
                if process.args[3] == 'input':
                    raise subprocess.TimeoutExpired(process.args, 3)
        with tempfile.TemporaryDirectory() as tmp:
            directory = Path(tmp)
            result = self.run_fake_base(directory, stop=stop)
            self.assertEqual(read_json(directory / 'vela-desktop.json'), result)
        self.assertIn('scene', stopped)
        self.assertTrue(any(f.startswith('Keyboard stop:') for f in result['failures']), result['failures'])
        self.assertEqual(result['uinput_cleanup'], 'passed')
        self.assertEqual(result['status'], 'failed')

    def test_show_desktop_and_restore_require_opposite_verified_states(self):
        for kind in ('desktop-hide','desktop-restore'):
            rows=frames(kind)
            action_metrics(rows,actions(kind),kind)
            rows[-1]['markers']=frames()[0]['markers'] if kind=='desktop-hide' else []
            with self.assertRaises(BenchError):
                action_metrics(rows,actions(kind),kind)

    def test_capture_route_geometry_hash_and_marker_validation(self):
        with tempfile.TemporaryDirectory() as tmp:
            directory=Path(tmp)
            rows=frames()
            for i,row in enumerate(rows):
                import hashlib
                name=f'vela-desktop-control-{i:02d}.png'
                image=b'fixture png '+bytes([i])
                (directory/name).write_bytes(image)
                row.update(image_file=name,image_sha256=hashlib.sha256(image).hexdigest())
            profile={'mode':{'width':1280,'height':720}}
            validate_frames(rows,'vela',profile,directory,'control')
            # Audit mode must reject inline png_base64 and never overwrite files on disk.
            tampered = copy.deepcopy(rows)
            import base64
            import struct
            replacement_png = b'\x89PNG\r\n\x1a\n' + b'\0' * 8 + struct.pack('!II', 1280, 720)
            tampered[0]['png_base64'] = base64.b64encode(replacement_png).decode()
            with self.assertRaisesRegex(BenchError, 'inline PNG'):
                validate_frames(tampered, 'vela', profile, directory, 'control')
            self.assertEqual((directory / 'vela-desktop-control-00.png').read_bytes(), b'fixture png \x00')
            for broken in ('route','geometry','hash','clock','marker'):
                data=copy.deepcopy(rows)
                if broken=='route':
                    data[2]['backend']='portal-fallback'
                elif broken=='geometry':
                    data[2]['width']=1920
                elif broken=='hash':
                    data[2]['image_sha256']='wrong'
                elif broken=='clock':
                    data[2]['begin_monotonic_ns']=0
                else:
                    data[2]['markers'][0]['x']=-1
                with self.subTest(broken=broken), self.assertRaises(BenchError):
                    validate_frames(data,'vela',profile,directory,'control')

    def test_observation_plan_preserves_blocks_and_budgets_between_modes(self):
        current={'targets':{'vela':{},'plasma':{}}}
        fast=execution_selection(current,['vela','plasma'],case='observe',fast=True,seed=0,phases=None,exercise=False)
        normal=execution_selection(current,['vela','plasma'],case='observe',fast=False,seed=0,phases=None,exercise=False)
        self.assertEqual((len(fast['blocks']),len(normal['blocks'])),(6,18))
        for block in fast['blocks']+normal['blocks']:
            self.assertEqual(block['measurement_spec'],desktop.SPEC)
            self.assertTrue(block['measurement_executed'])
        for phase in ('scaling','overhead','check'):
            with self.subTest(phase=phase),self.assertRaises(BenchError):
                execution_selection(current,['vela'],case='observe',fast=True,seed=0,phases=[phase],exercise=False)

    def test_observe_cli_dispatches_only_fixed_phases_without_exercise(self):
        with patch('vela_bench.cli.run_calibration_campaign',return_value=0) as run:
            self.assertEqual(main(['observe','--target','vela','--fast']),0)
        self.assertEqual(run.call_args.args[2],'observe')
        self.assertEqual(run.call_args.kwargs['phases'],['responsiveness','motion','slow-apps'])
        self.assertNotIn('exercise',run.call_args.kwargs)

    def test_live_observe_uses_the_same_discovered_target_as_dry_run(self):
        with patch('vela_bench.cli.discover',return_value={'targets':{'vela':{},'gnome':{}}}), \
                patch('vela_bench.cli.run_calibration_campaign',return_value=0) as run:
            self.assertEqual(main(['observe','--yes']),0)
        self.assertEqual(run.call_args.args[1],['vela'])

    @contextmanager
    def launcher_archive(self):
        import hashlib
        from vela_bench.desktop_base import LAUNCHED, VERSION
        with tempfile.TemporaryDirectory() as tmp, patch('vela_bench.desktop_pixels.evidence') as decoded:
            directory=Path(tmp)
            sample={'schema':1,'method':VERSION,'spec':SPEC,'phase':'responsiveness','status':'passed','failures':[],
                    'uinput_cleanup':'passed','family_complete':False,'launcher_launch_verified':True,
                    'launch_receipt':{'schema':1,'event':'launcher-app-started','uid':1001,'pid':42,'marker':LAUNCHED},'actions':[]}
            cases=[(f'{kind}-{i}','launcher-open' if kind=='launcher' else 'baseline') for i in range(6) for kind in ('launcher','close')]
            cases += [('launched','baseline'),('desktop-hide','desktop-hide'),('desktop-restore','desktop-restore')]
            for sequence,(name,kind) in enumerate(cases):
                rows=frames(kind)
                if kind=='baseline':
                    for row in rows:
                        if name=='launched':
                            row['markers'][0]['frame']=LAUNCHED
                        elif row['index']<2:
                            row['tiles'][:20]=[0xffffff]*20
                    injected=actions()
                    injected[0]['command']='pulse' if name=='launched' else 'escape'
                else:
                    injected=actions(kind)
                for injection in injected:
                    for key in ('before_monotonic_ns','after_monotonic_ns'):
                        injection[key]+=sequence*2_000_000_000
                for i,row in enumerate(rows):
                    for key in ('begin_monotonic_ns','end_monotonic_ns'):
                        row[key]+=sequence*2_000_000_000
                    image=b'fixture png '+bytes([sequence,i])
                    filename=f'vela-desktop-{name}-{i:02d}.png'
                    (directory/filename).write_bytes(image)
                    row.update(image_file=filename,image_sha256=hashlib.sha256(image).hexdigest())
                sample['actions'].append({'id':name,'kind':kind,'captures':rows,'injections':injected,
                                          'metrics':action_metrics(rows,injected,kind)})
            sample['launch_actions']=[{'event':'injected','command':command,'before_monotonic_ns':stamp,
                                      'after_monotonic_ns':stamp+1_000_000} for command,stamp in
                                     zip(('launcher','search','enter','close'),(23_500_000_000,23_600_000_000,23_700_000_000,25_400_000_000))]
            receipts = [item for action in sample['actions'] for item in action['injections']]
            receipts[12:12] = sample['launch_actions'][:3]
            receipts.insert(16, sample['launch_actions'][3])
            for index, item in enumerate(receipts, 1):
                item['action_id'] = index
            profile={'mode':{'width':1280,'height':720}}
            originals={row['image_file']:copy.deepcopy(row) for action in sample['actions'] for row in action['captures']}
            decoded.side_effect=lambda path, **kwargs:originals[path.name]
            with patch.object(desktop, 'evidence', decoded):
                yield directory, profile, sample

    def test_v1_launcher_replay_requires_original_response_bounds_without_stable_intervals(self):
        from vela_bench.desktop_base import LEGACY_SPEC
        with self.launcher_archive() as (directory, profile, sample):
            sample.update(method=LEGACY_SPEC['version'], spec=LEGACY_SPEC)
            # Freeze the v1 writer's metrics independently of the current auditor.
            for action in sample['actions']:
                metrics = dict(scope='coarse-output-state-only', optical_latency=False, fine_grained_motion=False,
                               capture_count=12, maximum_capture_gap_ms=110.0)
                if action['kind'] == 'launcher-open':
                    metrics.update(changed_tiles=20, first_observed_response_lower_ms=0,
                                   first_observed_response_upper_ms=99.0)
                action['metrics'] = metrics
            path = directory / 'vela-desktop.json'
            atomic_json(path, sample)
            self.assertEqual(desktop.audit_observation(directory, 'vela', profile, 'responsiveness'), sample)
            del sample['actions'][0]['metrics']['first_observed_response_upper_ms']
            atomic_json(path, sample)
            with self.assertRaisesRegex(BenchError, 'metrics differ'):
                desktop.audit_observation(directory, 'vela', profile, 'responsiveness')

    def test_complete_launcher_audit_requires_launch_receipt_content_and_return_to_baseline(self):
        with self.launcher_archive() as (directory, profile, sample):
            path=directory/'vela-desktop.json'
            atomic_json(path,sample)
            self.assertEqual(audit_base_observation(directory,'vela',profile,'responsiveness',uid=1001),sample)
            # The receipt belongs to the benchmark account the campaign
            # reserved, not to any positive UID.
            with self.assertRaisesRegex(BenchError,'launcher app receipt'):
                audit_base_observation(directory,'vela',profile,'responsiveness',uid=1002)
            with self.assertRaisesRegex(BenchError,'specification changed'):
                desktop.audit_observation(directory,'vela',profile,'responsiveness')
            for broken in ('receipt','search','visible-content','clock'):
                data=copy.deepcopy(sample)
                if broken=='receipt':
                    data.pop('launch_receipt')
                elif broken=='search':
                    data['launch_actions'][1]['command']='pulse'
                elif broken=='visible-content':
                    data['actions'][12]['captures'][1]['markers'][0]['frame']=SCENE
                else:
                    data['actions'][3]['captures'][0]['begin_monotonic_ns']=1
                atomic_json(path,data)
                with self.subTest(broken=broken),self.assertRaises(BenchError):
                    audit_base_observation(directory,'vela',profile,'responsiveness',uid=1001)


class ObservationCampaign(unittest.TestCase):
    """Production schedule/checkpoint/export and raw audits; hardware is a fixture."""
    def setUp(self):
        from test_campaign import CalibrationCampaign
        CalibrationCampaign.setUp(self)
        self.fail_plasma=False
        scene=str(self.layout.helper.parent/'vela-bench-scene')
        self.setup['files'][scene]='fixture-hash'
        self.context['uid']=1001
        patch('vela_bench.campaign.require_uinput').start()
        self.options=[]
        from types import SimpleNamespace
        self.capabilities = {
            'vela-bench-scene': '--observe --peer native-desktop-scene-v3',
            'vela-bench-desktop': '--workspace vela state | --workspace plasma state|create|remove ID',
            'vela-bench-input': ' '.join(desktop.INPUT_COMMANDS),
            'vela-slowgpu': '--desktop-load --contention gpu-timestamp-calibration-v1 pending-after-client-flush-v1',
        }
        self.host = SimpleNamespace(run=lambda args, **k: SimpleNamespace(stdout=self.capabilities[Path(args[0]).name]))
        for name in ('vela-bench-desktop','vela-bench-input','vela-slowgpu','vela-bench-cpuload'):
            self.setup['files'][str(self.layout.helper.parent/name)]='fixture-hash'
        patch('vela_bench.desktop.audit_observation',side_effect=self.audit_fixture).start()
        patch('vela_bench.campaign.audit_pilot',return_value={'status':'passed','checks':{'restored':True}}).start()

    def fake_begin(self, host, targets, **options):
        from test_campaign import CalibrationCampaign
        from vela_bench.archive import read_json
        from vela_bench.campaign import block_request
        if getattr(self,'interrupt_plasma',False) and targets==['plasma']:
            return 130
        CalibrationCampaign.fake_begin(self,host,targets,**options)
        self.options.append(options)
        directory=self.layout.base/'pilots'/options['run_id']
        target=targets[0]
        request=block_request(self.layout,options['campaign_run_id'],options['campaign_block_id'],target)
        state=read_json(directory/'state.json')
        state['campaign_block']=request
        atomic_json(directory/'state.json',state)
        rows=frames('drag')
        for i,row in enumerate(rows):
            import hashlib
            row.update(width=1920,height=1080,backend='ext-image-copy-capture-v1' if target=='vela' else 'kwin-screenshot2-v1')
            image=b'fixture png '+bytes([i])
            name=f'{target}-desktop-window-drag-{i:02d}.png'
            (directory/name).write_bytes(image)
            row.update(image_file=name,image_sha256=hashlib.sha256(image).hexdigest())
        from vela_bench.desktop import VERSION
        drag_events = actions('drag', width=1920, height=1080)
        result={'schema':1,'uid':1001,'method':VERSION,'spec':desktop.SPEC,'phase':'motion','status':'passed','failures':[],
                'uinput_cleanup':'passed','family_complete':False,'actions':[{
                    'id':'window-drag','kind':'drag','captures':rows,'injections':drag_events,
                    'metrics':action_metrics(rows,drag_events,'drag')}]}
        atomic_json(directory/f'{target}-desktop.json',result)
        atomic_json(directory/'block-workload.json',dict(request,status='passed'))
        return 0

    def audit_fixture(self,directory,target,profile,phase):
        from vela_bench.archive import read_json
        result=read_json(Path(directory)/f'{target}-desktop.json')
        for action in result['actions']:
            value=action_metrics(action['captures'],action['injections'],action['kind'])
            if action['metrics']!=value:
                raise BenchError('Fixture metrics differ')
        return result

    def run_campaign(self,**options):
        import contextlib
        import io
        from vela_bench.campaign import execute
        with contextlib.redirect_stdout(io.StringIO()):
            return execute(self.host,assume_yes=True,layout=self.layout,case='observe',
                           **dict({'phases':['motion'],'fast':True},**options))

    def rehash_desktop_evidence(self, directory, manifest, name):
        from vela_bench.archive import read_json
        from vela_bench.discovery import file_hash
        block_id, evidence = name.split("/")
        complete_name = f"attempts/{block_id}-complete.json"
        complete = read_json(directory / complete_name)
        digest = file_hash(directory / name)
        complete["evidence"][evidence] = digest
        atomic_json(directory / complete_name, complete)
        manifest["files"][name] = digest
        manifest["files"][complete_name] = file_hash(directory / complete_name)
        atomic_json(directory / "manifest.json", manifest)

    def test_export_reaudits_observed_positions_and_keeps_coverage_partial(self):
        from vela_bench.campaign import latest,export_campaign,read_export
        self.assertEqual(self.run_campaign(),0)
        data=latest(self.layout)
        self.assertEqual(data['execution_mode'],'observe')
        self.assertEqual(data['measurement_blocks_executed'],2)
        self.assertEqual(data['families']['motion'],'partial-desktop-observation')
        self.assertFalse(data['performance_comparison_available'])
        output=export_campaign(self.layout.path('exports'),data,self.layout)
        self.assertEqual(read_export(output),data)
        report_html=(output/'report.html').read_text()
        self.assertIn('First observed response:',report_html)
        self.assertEqual(report_html.count('162.0 physical pixels'), 2)
        self.assertNotIn('physical pixels; 162.0 physical pixels',report_html)
        self.assertTrue(all(o['calibrate'] and o['controlled'] for o in self.options))
        # Rehash the edited derived file: a fresh hash cannot substitute for
        # recomputing geometry from the recorded captures.
        from vela_bench.archive import read_json
        name='motion-vela-r1/vela-desktop.json'
        sample=read_json(output/name)
        sample['actions'][0]['metrics']['distance_pixels']=99999
        atomic_json(output/name,sample)
        manifest=read_json(output/'manifest.json')
        self.rehash_desktop_evidence(output, manifest, name)
        with self.assertRaisesRegex(BenchError,'[Mm]etrics differ'):
            read_export(output)

    def test_export_rejects_tampered_observation_families(self):
        from vela_bench.archive import read_json
        from vela_bench.campaign import latest, export_campaign, read_export
        from vela_bench.discovery import file_hash
        self.assertEqual(self.run_campaign(), 0)
        data = latest(self.layout)
        output = export_campaign(self.layout.path('exports'), data, self.layout)
        summary = read_json(output / 'summary.json')
        summary['families']['motion'] = 'observation-incomplete'
        atomic_json(output / 'summary.json', summary)
        manifest = read_json(output / 'manifest.json')
        manifest['files']['summary.json'] = file_hash(output / 'summary.json')
        atomic_json(output / 'manifest.json', manifest)
        with self.assertRaisesRegex(BenchError, 'summary changed'):
            read_export(output)

    def test_export_without_checkpoint_is_refused(self):
        from vela_bench.archive import read_json
        from vela_bench.campaign import latest, export_campaign, read_export
        from vela_bench.discovery import file_hash
        self.assertEqual(self.run_campaign(), 0)
        output = export_campaign(self.layout.path('exports'), latest(self.layout), self.layout)
        # Strip both checkpoint markers, as an older format would lack them,
        # and change a scheduled row that only the plan comparison checks.
        summary = read_json(output / 'summary.json')
        summary.pop('revision')
        summary['blocks'][0]['profile'] = 'changed'
        atomic_json(output / 'summary.json', summary)
        manifest = read_json(output / 'manifest.json')
        manifest['files'].pop('campaign-manifest.json')
        manifest['files']['summary.json'] = file_hash(output / 'summary.json')
        atomic_json(output / 'manifest.json', manifest)
        with self.assertRaisesRegex(BenchError, 'no verified checkpoint'):
            read_export(output)

        # An interrupted observation still has to verify its schedule
        # even if the outer summary no longer labels it as an observation.
        summary.pop('execution_mode')
        atomic_json(output / 'summary.json', summary)
        manifest['files']['summary.json'] = file_hash(output / 'summary.json')
        atomic_json(output / 'manifest.json', manifest)
        with self.assertRaisesRegex(BenchError, 'no verified checkpoint'):
            read_export(output)

    def test_export_binds_method_and_uid_to_hashed_plan(self):
        from vela_bench.campaign import latest,export_campaign,read_export
        from vela_bench.archive import read_json
        self.assertEqual(self.run_campaign(),0)
        output=export_campaign(self.layout.path('exports'),latest(self.layout),self.layout)
        name='motion-vela-r1/vela-desktop.json'
        path=output/name
        original=read_json(path)
        for field,value in [('uid',1002),('method','p3-desktop-observation-v1'),('method','p3-desktop-observation-v2')]:
            changed=dict(original,**{field:value})
            atomic_json(path,changed)
            manifest=read_json(output/'manifest.json')
            self.rehash_desktop_evidence(output, manifest, name)
            with self.subTest(field=field,value=value),self.assertRaisesRegex(BenchError,'UID|method|desktop_uid_binding'):
                read_export(output)

    def test_old_native_capabilities_are_refused_before_takeover(self):
        self.capabilities['vela-bench-scene'] = '--observe --peer native-desktop-scene-v2'
        with self.assertRaisesRegex(BenchError, 'native-desktop-scene-v3'):
            self.run_campaign()
        self.assertEqual(self.calls,[])

    def test_partial_input_command_set_is_refused_before_takeover(self):
        # A legacy version label and longer names like window-menu-plasma
        # cannot stand in for the exact command the requested phase uses.
        commands = [c for c in desktop.INPUT_COMMANDS if c != 'window-menu']
        self.capabilities['vela-bench-input'] = 'P3 v2 ' + ' '.join(commands)
        with self.assertRaisesRegex(BenchError, 'window-menu'):
            self.run_campaign(phases=['responsiveness'])
        self.assertEqual(self.calls, [])

    def test_observed_load_requires_acquire_evidence_before_takeover(self):
        self.capabilities['vela-slowgpu'] = '--desktop-load --contention gpu-timestamp-calibration-v1'
        with self.assertRaisesRegex(BenchError, 'acquire evidence'):
            self.run_campaign(phases=['slow-apps'])
        self.assertEqual(self.calls, [])

    def test_old_workspace_adapter_is_refused_before_takeover(self):
        self.capabilities['vela-bench-desktop'] = '--workspace TARGET state|create|remove ID'
        with self.assertRaisesRegex(BenchError, 'workspace'):
            self.run_campaign()
        self.assertEqual(self.calls, [])

    def test_motion_suite_requires_both_workspace_backends_before_takeover(self):
        from vela_bench.campaign import require_selection_instruments
        selection = {'kind': 'execution-campaign', 'case': 'suite', 'execution': {'phases': ['motion']}}
        for backend in ('vela', 'plasma'):
            self.capabilities['vela-bench-desktop'] = f'--idle-inhibit --workspace {backend} state'
            with self.subTest(backend=backend), self.assertRaisesRegex(BenchError, 'workspace'):
                require_selection_instruments(self.host, self.layout, self.setup, self.context, selection)
        self.capabilities['vela-bench-desktop'] = '--idle-inhibit --workspace vela state | --workspace plasma state'
        require_selection_instruments(self.host, self.layout, self.setup, self.context, selection)

    def test_observation_requires_calibration_instruments_before_takeover(self):
        del self.setup['files'][str(self.layout.helper.parent / 'vela-screen-dump')]
        with self.assertRaisesRegex(BenchError, 'P0 instruments'):
            self.run_campaign()
        self.assertEqual(self.calls, [])

    def test_normal_schedule_has_six_independent_motion_blocks_and_same_spec(self):
        from vela_bench.campaign import latest
        self.assertEqual(self.run_campaign(fast=False),0)
        data=latest(self.layout)
        self.assertEqual(data['measurement_blocks_executed'],6)
        self.assertTrue(all(b['measurement_spec']==desktop.SPEC for b in data['blocks']))

    def test_missing_scene_is_refused_before_takeover(self):
        self.setup['files'].pop(str(self.layout.helper.parent / 'vela-bench-scene'), None)
        with self.assertRaisesRegex(BenchError, 'requires the installed vela-bench-scene'):
            self.run_campaign()
        self.assertEqual(self.calls, [])

    def test_resume_keeps_completed_observation_bytes_and_reruns_only_interrupted_block(self):
        from vela_bench.campaign import latest
        self.interrupt_plasma=True
        self.assertEqual(self.run_campaign(),130)
        first=latest(self.layout)
        marker=self.layout.base/'campaigns'/first['run_id']/'blocks/motion-vela-r1/complete.json'
        before=marker.read_bytes()
        self.interrupt_plasma=False
        self.assertEqual(self.run_campaign(resume=first['run_id']),0)
        self.assertEqual(marker.read_bytes(),before)
        self.assertEqual(latest(self.layout)['measurement_blocks_executed'],2)

if __name__=='__main__':
    unittest.main()
