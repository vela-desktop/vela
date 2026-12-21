# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
import copy
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from vela_bench import BenchError
from vela_bench.archive import atomic_json
from vela_bench.desktop_legacy import SCENE, SPEC, action_metrics, validate_frames
from vela_bench.desktop import audit_observation
from vela_bench import desktop
from vela_bench.campaign import INPUT_COMMANDS, execution_selection
from vela_bench.cli import main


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
                markers[0]['x']+=20*(i-1)
        if kind=='desktop-restore':
            if i<2:
                markers=[]
        rows.append({'event':'capture','index':i,'backend':'ext-image-copy-capture-v1','width':1280,'height':720,
                     'begin_monotonic_ns':(100+i*100)*1_000_000,'end_monotonic_ns':(110+i*100)*1_000_000,
                     'tiles':tiles,'markers':markers})
    return rows


def actions(kind='launcher-open', *, width=1280, height=720):
    if kind=='drag':
        # Scene marker at (32,32), grip at (252,112), nine 18 px steps right.
        path=[f'point {round((252+step*18)*65535/(width-1))} {round(112*65535/(height-1))}' for step in range(10)]
        commands=[path[0],'down',*path[1:],'up']
    else:
        commands={'launcher-open':['launcher'],'desktop-hide':['desktop'],'desktop-restore':['desktop']}[kind]
    return [{'event':'injected','command':c,'before_monotonic_ns':211_000_000+i*100_000_000,
             'after_monotonic_ns':212_000_000+i*100_000_000} for i,c in enumerate(commands)]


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
        data = dict(execution_mode="observe", run_id="a"*32, stage="done", selection_complete=True,
                    qualification={"status": "not-requested"}, plan={}, blocks=[], families={},
                    observations=[dict(id="motion-vela-r1", phase="motion", result={"actions": actions})])
        with patch("vela_bench.campaign.atomic_text") as write:
            render_export(Path("/unused"), data)
        html = write.call_args.args[1]
        self.assertIn("Too few intermediate samples", html)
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
                        dict(spec={'version': 'unknown'})):
            with self.subTest(changes=changes), self.assertRaisesRegex(BenchError, 'observation method'):
                reopen(**changes)

    def test_drag_requires_identified_visible_window_movement_and_fixed_input(self):
        rows=frames('drag')
        events=actions('drag')
        result=action_metrics(rows,events,'drag',intervals=True)
        self.assertGreater(result['distance_pixels'],80)
        self.assertIsNone(result['missed_refreshes'])
        for broken in ('stationary','wrong-window','short-path','wrong-path','invalid-input'):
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
                elif broken=='wrong-path':
                    injected[4]['command']='point 200 100'
                else:
                    injected[-1]['command']='down'
                with self.assertRaises(BenchError):
                    action_metrics(data,injected,'drag',intervals=True)

    def test_failed_marker_analysis_keeps_all_captures_and_injections_in_the_report(self):
        import subprocess
        import sys
        from types import SimpleNamespace
        from vela_bench.desktop_legacy import run_observation
        from vela_bench.host import Layout
        from vela_bench.archive import read_json
        # Pipe/controller fixture: no uinput, GUI, PAM or host service calls.
        # Reproduce the real failure only after the twelve captures complete.
        script = '''import base64,json,struct,sys,time
kind=sys.argv[1]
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
else:
    png=base64.b64encode(b'\\x89PNG\\r\\n\\x1a\\n'+b'\\0'*8+struct.pack('!II',1280,720)).decode()
    for i in range(12):
        stamp=time.monotonic_ns()
        emit({'event':'capture','index':i,'backend':'ext-image-copy-capture-v1','width':1280,'height':720,
              'begin_monotonic_ns':str(stamp),'end_monotonic_ns':str(stamp+1),'tiles':[0]*576,
              'markers':[{'marker':'vela-frame-id-v2','frame':0x715000 if i<2 else 0x715800,
                          'x':32+18*max(0,i-2),'y':32}],'png_base64':png})
        time.sleep(.03)
'''
        class Host:
            def spawn(self, command, errors):
                kind='input' if command[0].endswith('vela-bench-input') else 'capture' if '_capture' in command else 'scene'
                return subprocess.Popen([sys.executable,'-c',script,kind],stdin=subprocess.PIPE,
                                        stdout=subprocess.PIPE,stderr=errors,bufsize=0)
            def run(self, command, **kwargs):
                return SimpleNamespace(returncode=0,stdout='inactive\n',stderr='')
        with tempfile.TemporaryDirectory() as tmp:
            directory=Path(tmp)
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
            import base64
            import struct
            data=copy.deepcopy(rows)
            original=directory/rows[0]['image_file']
            before=original.read_bytes()
            png=b'\x89PNG\r\n\x1a\n'+b'\0'*8+struct.pack('!II',1280,720)
            data[0]['png_base64']=base64.b64encode(png).decode()
            with self.assertRaisesRegex(BenchError,'inline PNG'):
                validate_frames(data,'vela',profile,directory,'control')
            self.assertEqual(original.read_bytes(),before)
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

    def test_complete_launcher_audit_requires_launch_receipt_content_and_return_to_baseline(self):
        import hashlib
        from vela_bench.desktop_legacy import LAUNCHED, VERSION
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
                    image=b'fixture png '+bytes([i])
                    filename=f'vela-desktop-{name}-{i:02d}.png'
                    (directory/filename).write_bytes(image)
                    row.update(image_file=filename,image_sha256=hashlib.sha256(image).hexdigest())
                sample['actions'].append({'id':name,'kind':kind,'captures':rows,'injections':injected,
                                          'metrics':action_metrics(rows,injected,kind)})
            sample['launch_actions']=[{'event':'injected','command':command,'before_monotonic_ns':stamp,
                                      'after_monotonic_ns':stamp+1_000_000} for command,stamp in
                                     zip(('launcher','search','enter','close'),(23_500_000_000,23_600_000_000,23_700_000_000,25_400_000_000))]
            profile={'mode':{'width':1280,'height':720}}
            originals={row['image_file']:copy.deepcopy(row) for action in sample['actions'] for row in action['captures']}
            decoded.side_effect=lambda path,**kwargs:originals[path.name]
            path=directory/'vela-desktop.json'
            atomic_json(path,sample)
            self.assertEqual(audit_observation(directory,'vela',profile,'responsiveness'),sample)
            # A standalone v1 archive has no account field. Nested observations
            # must match the outer account and use its cached pixel decoder.
            with self.assertRaisesRegex(BenchError,'receipt'):
                desktop.legacy.audit_observation(directory,'vela',profile,'responsiveness',
                                                 saved=sample,uid=1002,pixel_reader=lambda path,*args:originals[path.name])
            self.assertEqual(decoded.call_count,180)
            self.assertTrue(all(call.kwargs['detector'] == desktop.LEGACY_DETECTOR
                                for call in decoded.call_args_list))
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
                    audit_observation(directory,'vela',profile,'responsiveness')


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
            'vela-bench-desktop': '--workspace',
            'vela-bench-input': ' '.join(INPUT_COMMANDS),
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
        injected=actions('drag',width=1920,height=1080)
        result={'schema':1,'uid':1001,'method':VERSION,'spec':desktop.SPEC,'phase':'motion','status':'passed','failures':[],
                'uinput_cleanup':'passed','family_complete':False,'actions':[{
                    'id':'window-drag','kind':'drag','captures':rows,'injections':injected,
                    'metrics':action_metrics(rows,injected,'drag')}]}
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
        self.assertIn('Identified movement:',(output/'report.html').read_text())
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

    def test_export_recomputes_family_coverage_from_completed_observations(self):
        from vela_bench.archive import read_json
        from vela_bench.campaign import latest, export_campaign, read_export
        from vela_bench.discovery import file_hash
        self.assertEqual(self.run_campaign(), 0)
        output = export_campaign(self.layout.path('exports'), latest(self.layout), self.layout)
        original = read_export(output)
        manifest = read_json(output / 'manifest.json')
        for phase, claim in [('motion', 'observation-incomplete'), ('slow-apps', 'partial-desktop-observation')]:
            with self.subTest(phase=phase):
                summary = copy.deepcopy(original)
                summary['families'][phase] = claim
                atomic_json(output / 'summary.json', summary)
                manifest['files']['summary.json'] = file_hash(output / 'summary.json')
                atomic_json(output / 'manifest.json', manifest)
                with self.assertRaisesRegex(BenchError, 'observation summary changed'):
                    read_export(output)

    def test_v2_export_binds_method_and_uid_to_hashed_plan(self):
        from vela_bench.campaign import latest,export_campaign,read_export
        from vela_bench.archive import read_json
        self.assertEqual(self.run_campaign(),0)
        output=export_campaign(self.layout.path('exports'),latest(self.layout),self.layout)
        name='motion-vela-r1/vela-desktop.json'
        path=output/name
        original=read_json(path)
        for field,value in [('uid',1002),('method','p3-desktop-observation-v1')]:
            changed=dict(original,**{field:value})
            atomic_json(path,changed)
            manifest=read_json(output/'manifest.json')
            self.rehash_desktop_evidence(output, manifest, name)
            with self.subTest(field=field),self.assertRaisesRegex(BenchError,'UID|method|desktop_uid_binding'):
                read_export(output)

    def test_old_native_capabilities_are_refused_before_takeover(self):
        self.capabilities['vela-bench-scene'] = '--observe --peer native-desktop-scene-v2'
        with self.assertRaisesRegex(BenchError, 'native-desktop-scene-v3'):
            self.run_campaign()
        self.assertEqual(self.calls,[])

    def test_partial_input_command_set_is_refused_before_takeover(self):
        # A legacy version label and longer names like window-menu-plasma
        # cannot stand in for the exact command the requested phase uses.
        commands = [c for c in INPUT_COMMANDS if c != 'window-menu']
        self.capabilities['vela-bench-input'] = 'P3 v2 ' + ' '.join(commands)
        with self.assertRaisesRegex(BenchError, 'window-menu'):
            self.run_campaign(phases=['responsiveness'])
        self.assertEqual(self.calls, [])

    def test_observed_load_requires_acquire_evidence_before_takeover(self):
        self.capabilities['vela-slowgpu'] = '--desktop-load --contention gpu-timestamp-calibration-v1'
        with self.assertRaisesRegex(BenchError, 'acquire evidence'):
            self.run_campaign(phases=['slow-apps'])
        self.assertEqual(self.calls, [])

    def test_normal_schedule_has_six_independent_motion_blocks_and_same_spec(self):
        from vela_bench.campaign import latest
        self.assertEqual(self.run_campaign(fast=False),0)
        data=latest(self.layout)
        self.assertEqual(data['measurement_blocks_executed'],6)
        self.assertTrue(all(b['measurement_spec']==desktop.SPEC for b in data['blocks']))

    def test_missing_scene_is_refused_before_takeover(self):
        self.setup['files'].clear()
        with self.assertRaisesRegex(BenchError,'requires the installed'):
            self.run_campaign()
        self.assertEqual(self.calls,[])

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
