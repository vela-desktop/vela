# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Independent PNG/source rejection tests for the P3 acceptance path."""
import copy
import hashlib
from pathlib import Path
import tempfile
import unittest
from unittest.mock import Mock, patch

from vela_bench import BenchError, desktop, desktop_base
from vela_bench.desktop_pixels import DETECTOR, LEGACY_DETECTOR, evidence
from vela_bench.pixels import PNGRowCache, png_bytes

PROFILE={'mode':{'width':1280,'height':720}}
UID=1001


def picture(rect,identity=desktop.SCENE,duplicate=False):
    width,height=1280,720
    rgb=bytearray(b'\x08\x10\x18'*(width*height))
    def fill(x,y,w,h,color):
        for dy in range(y,y+h):
            rgb[(dy*width+x)*3:(dy*width+x+w)*3]=bytes(color)*w
    x,y,w,h=rect
    fill(x,y,w,h,(32,40,48))
    x+=16
    y+=16
    for left,span,color in ((0,16,(208,32,208)),(16,16,(32,208,32)),(576,16,(32,64,224)),(592,16,(224,128,32))):
        fill(x+left,y,span,32,color)
    for bit in range(32):
        fill(x+32+bit*17,y,17,32,(255,255,255) if identity>>bit&1 else (32,40,48))
    fill(rect[0]+w-24,rect[1]+h-24,16,16,(200,80,120) if identity==desktop.SCENE else (200,120,80))
    if duplicate:
        # Below the marker and right of it, where a window corner can be: a
        # second candidate, so the grip is ambiguous.
        fill(400,300,16,16,(200,80,120))
    return png_bytes(width,height,rgb)


def source(sequence,stamp,w=640,h=360,active=True,identity=desktop.SCENE):
    return {'event':'scene-state','method':desktop.SPEC['scene_method'],'uid':UID,'pid':42,'protocol':'wayland',
            'id':identity,'sequence':sequence,'monotonic_ns':stamp,'width':w,'height':h,'active':active,'maximized':False,'scale':1}


def resize(directory, *, historical=False):
    captures=[]
    stream=[{'event':'scene-ready','protocol':'wayland','width':640,'height':360},source(1,50_000_000)]
    path=desktop.pointer_path([80,80,640,360],PROFILE,'resize')
    commands=[path[0],'down',*path[1:],'up']
    injections=[]
    for i,c in enumerate(commands):
        if historical:
            stamp=211_000_000+i*70_000_000 if i<2 else 111_000_000+i*100_000_000
        else:
            stamp = [211, 281, *(382+j*75 for j in range(9)), 1211][i]*1_000_000
        injections.append({'event':'injected','action_id':i+1,'command':c,'before_monotonic_ns':stamp,'after_monotonic_ns':stamp+1_000_000})
    stream.append({'event':'resize-request','accepted':True,'id':desktop.SCENE,'monotonic_ns':282_000_000})
    for i in range(12):
        growth = max(0,i-2)*13 if historical else (0,0,0,13,27,40,67,80,93,120,120,120)[i]
        w,h=640+growth,360+growth
        rect=[80,80,w,h]
        name=f'vela-desktop-window-resize-{i:02d}.png'
        file=directory/name
        file.write_bytes(picture(rect))
        row=evidence(file)
        row.update(event='capture',index=i,backend='ext-image-copy-capture-v1',image_file=name,image_sha256=hashlib.sha256(file.read_bytes()).hexdigest(),
            begin_monotonic_ns=(100+i*100)*1_000_000,end_monotonic_ns=(110+i*100)*1_000_000)
        captures.append(row)
        if i>=3:
            stream.append(source(len(stream)-1,(95+i*100)*1_000_000,w,h))
    action={'id':'window-resize','kind':'resize','captures':captures,'injections':injections,'source_streams':{'scene':stream}}
    return action


class DesktopEvidence(unittest.TestCase):
    def test_detector_policy_is_explicit_even_with_a_shared_png_cache(self):
        from desktop_analyze_parity import HEIGHT, WIDTH, Picture, narrow_decoy

        cache = PNGRowCache()
        extra = Picture().scene(100, 120, 640, 360)
        extra.fill(20, 20, 16, 16, (200, 80, 120))
        cases = [
            (Picture().scene(100, 120, 640, 360, drift=(3, -2, 1)), [100, 120, 640, 360], 1),
            (extra, [100, 120, 640, 360], 1),
            (narrow_decoy(), [200, 50, 400, 300], 0),
        ]
        for scene, rect, old_count in cases:
            raw = png_bytes(WIDTH, HEIGHT, scene.rgb)
            old = evidence(None, raw=raw, row_cache=cache, detector=LEGACY_DETECTOR)
            current = evidence(None, raw=raw, row_cache=cache, detector=DETECTOR)
            self.assertEqual(len(old['markers']), old_count)
            self.assertEqual(old['rectangles'], {})
            self.assertEqual(current['rectangles'], {str(desktop.SCENE): rect})
            self.assertEqual(current['tiles'], old['tiles'])
        with self.assertRaisesRegex(BenchError, 'Unknown desktop pixel detector'):
            evidence(None, detector='unversioned')

    def test_binary_marker_tolerance_includes_low_green_bytes_and_excludes_outside_values(self):
        from vela_bench.pixels import png_rgb
        with tempfile.TemporaryDirectory() as temporary:
            path=Path(temporary)/'image.png'
            path.write_bytes(picture([80,80,640,360]))
            width,height,rgb=png_rgb(path)
            at=(96*width+96)*3
            for color,accepted in (((188,12,188),True),((228,52,228),True),
                                   ((187,32,208),False),((229,32,208),False),
                                   ((208,11,208),False),((208,53,208),False)):
                rgb[at:at+3]=bytes(color)
                with self.subTest(color=color), patch('vela_bench.desktop_pixels.png_rgb',return_value=(width,height,rgb)):
                    self.assertEqual(bool(evidence(path)['markers']),accepted)

    def test_detector_reads_encoded_identity_footer_geometry_and_rgb_grid(self):
        with tempfile.TemporaryDirectory() as temporary:
            path=Path(temporary)/'image.png'
            path.write_bytes(picture([80,80,640,360]))
            value=evidence(path)
            self.assertEqual(value['rectangles'],{str(desktop.SCENE):[80,80,640,360]})
            self.assertEqual(value['markers'],[{'x':96,'y':96,'frame':desktop.SCENE,'marker':'vela-frame-id-v2'}])
            self.assertEqual(len(value['tiles']),576)
            path.write_bytes(picture([80,80,640,360],duplicate=True))
            self.assertEqual(evidence(path)['rectangles'],{})

    def test_real_png_resize_rejects_rehashed_forged_metadata_and_wrong_sources_or_input(self):
        with tempfile.TemporaryDirectory() as temporary:
            directory=Path(temporary)
            a=resize(directory)
            actual=desktop.metrics(a,directory,'vela',PROFILE,a['source_streams'],UID)
            self.assertGreater(actual['distance_pixels'],80)
            self.assertIsNone(actual['missed_refreshes'])
            for broken in ('pixels','source-uid','source-pid','source-sequence','request','path','input-clock','backend','size'):
                b=copy.deepcopy(a)
                if broken=='pixels':
                    b['captures'][-1]['rectangles'][str(desktop.SCENE)][2]+=1
                elif broken=='source-uid':
                    b['source_streams']['scene'][1]['uid']=99
                elif broken=='source-pid':
                    b['source_streams']['scene'][-1]['pid']=43
                elif broken=='source-sequence':
                    b['source_streams']['scene'][-1]['sequence']+=1
                elif broken=='request':
                    b['source_streams']['scene'][2]['accepted']=False
                elif broken=='path':
                    b['injections'][4]['command']='point 1 1'
                elif broken=='input-clock':
                    b['injections'][0]['before_monotonic_ns']=1
                elif broken=='backend':
                    b['captures'][0]['backend']='portal'
                else:
                    b['source_streams']['scene'][-1]['width']-=10
                with self.subTest(broken=broken),self.assertRaises(BenchError):
                    desktop.metrics(b,directory,'vela',PROFILE,b['source_streams'],UID)

    def test_v7_move_and_resize_response_remains_relative_to_press(self):
        with tempfile.TemporaryDirectory() as temporary:
            directory=Path(temporary)
            a=resize(directory, historical=True)
            def measure(action, **options):
                return desktop.metrics(action, directory, 'vela', PROFILE, action['source_streams'], UID,
                                       method=desktop.SPEC_V7['version'], **options)
            actual=measure(a)
            with self.assertRaisesRegex(BenchError, 'monotonic schedule'):
                desktop.metrics(a,directory,'vela',PROFILE,a['source_streams'],UID)
            press=a['injections'][1]
            # The first capture begun after the press is unchanged; the next
            # shows the grown window: bounds from the press, not the point.
            self.assertEqual(actual['first_observed_response_upper_ms'],
                             (a['captures'][3]['end_monotonic_ns']-press['before_monotonic_ns'])/1e6)
            self.assertEqual(actual['first_observed_response_lower_ms'],
                             (a['captures'][2]['begin_monotonic_ns']-press['after_monotonic_ns'])/1e6)
            # A background change over the whole output, before the window
            # moves, is no response of the window.
            b=copy.deepcopy(a)
            b['captures'][2]['tiles']=[0xffffff]*len(b['captures'][2]['tiles'])
            changed=measure(b,check_pixels=False)
            self.assertEqual(changed['first_observed_response_upper_ms'],actual['first_observed_response_upper_ms'])
            # The window grows up to the last capture: no settled size, so
            # no settling bound, whatever the output's tiles do.
            self.assertIsNone(actual['first_observed_stable_state_upper_ms'])
            settled=copy.deepcopy(a)
            for row in settled['captures'][-1:]:
                row['rectangles'][str(desktop.SCENE)]=list(settled['captures'][-2]['rectangles'][str(desktop.SCENE)])
            settled['source_streams']['scene'][-1].update(width=settled['captures'][-2]['rectangles'][str(desktop.SCENE)][2],
                                                         height=settled['captures'][-2]['rectangles'][str(desktop.SCENE)][3])
            value=measure(settled,check_pixels=False)
            self.assertEqual(value['first_observed_stable_state_upper_ms'],
                             (settled['captures'][-2]['end_monotonic_ns']-press['before_monotonic_ns'])/1e6)

    def test_coarse_stability_is_fingerprint_evidence_and_missing_response_has_no_number(self):
        rows=[{'tiles':[0]*576,'begin_monotonic_ns':i*100_000_000,'end_monotonic_ns':i*100_000_000+1} for i in range(12)]
        receipts=[{'event':'injected','action_id':1,'command':'launcher','before_monotonic_ns':110_000_000,'after_monotonic_ns':111_000_000}]
        result=desktop.visual_timing(rows,receipts)
        self.assertIsNone(result['first_observed_response_upper_ms'])
        self.assertIsNone(result['first_observed_stable_state_upper_ms'])
        self.assertFalse(result['fine_grained_motion'])
        for row in rows[3:]:
            row['tiles'][:5]=[0xffffff]*5
        menu=desktop.visual_timing(rows,receipts,minimum=4)
        self.assertIsNotNone(menu['first_observed_response_upper_ms'])
        self.assertGreaterEqual(menu['first_observed_stable_state_upper_ms'],menu['first_observed_response_upper_ms'])
        self.assertIsNone(desktop.visual_timing(rows,receipts)['first_observed_response_upper_ms'])

    def test_response_and_settling_are_bounded_on_both_sides(self):
        # Captures every 100 ms, each 10 ms long; the stimulus at 110 ms.
        rows=[{'tiles':[0]*576,'begin_monotonic_ns':i*100_000_000,'end_monotonic_ns':i*100_000_000+10_000_000}
              for i in range(12)]
        receipts=[{'event':'injected','action_id':1,'command':'launcher','before_monotonic_ns':110_000_000,'after_monotonic_ns':111_000_000}]
        for row in rows[5:]:
            row['tiles'][:20]=[0xffffff]*20  # visible from capture 5 on
        for row in rows[5:7]:
            row['tiles'][20:40]=[0x808080]*20  # still moving in 5 and 6
        result=desktop.visual_timing(rows,receipts)
        # Capture 4 (begin 400 ms) did not show it yet; capture 5 (end 510 ms) did.
        # Injection interval is [110, 111] ms: lower subtracts after (111), upper subtracts before (110).
        self.assertEqual((result['first_observed_response_lower_ms'],result['first_observed_response_upper_ms']),(289,400))
        # Capture 6 (begin 600 ms) was not settled yet; capture 7 (end 710 ms) was.
        self.assertEqual((result['first_observed_stable_state_lower_ms'],result['first_observed_stable_state_upper_ms']),(489,600))
        # Zero-width receipt preserves the same bounds.
        zero_receipts=[dict(receipts[0],after_monotonic_ns=110_000_000)]
        zero_result=desktop.visual_timing(rows,zero_receipts)
        self.assertEqual((zero_result['first_observed_response_lower_ms'],zero_result['first_observed_response_upper_ms']),(290,400))
        self.assertEqual((zero_result['first_observed_stable_state_lower_ms'],zero_result['first_observed_stable_state_upper_ms']),(490,600))
        # Shown already in the first capture after the stimulus: nothing bounds it from below but the stimulus.
        for row in rows[2:5]:
            row['tiles'][:20]=[0xffffff]*20
        self.assertEqual(desktop.visual_timing(rows,receipts)['first_observed_response_lower_ms'],0)

    def test_load_effects_are_interval_differences(self):
        def metrics(response,stable,gap,pause):
            return {'first_observed_response_lower_ms':response[0] if response else None,
                    'first_observed_response_upper_ms':response[1] if response else None,
                    'first_observed_stable_state_lower_ms':stable[0] if stable else None,
                    'first_observed_stable_state_upper_ms':stable[1] if stable else None,
                    'maximum_capture_gap_ms':gap,'longest_observed_unchanged_interval_upper_ms':pause}
        actions=[]
        for mode in desktop.SPEC['loads']:
            for condition,values in (('control',((0,100),(100,200),120,0)),('loaded',((100,200),None,180,300))):
                for name in ('launcher','launcher-close','drag'):
                    actions.append({'id':f'{mode}-{condition}-{name}','metrics':metrics(*values)})
        effects=desktop.paired_effects(actions)
        self.assertEqual(set(effects),set(desktop.SPEC['loads']))
        launcher=effects['gpu']['launcher']
        self.assertEqual(launcher['first_observed_response_ms'],
                         {'control':[0,100],'loaded':[100,200],'loaded_minus_control_bounds':[0,200]})
        # No settled loaded state: no difference either, rather than a guess.
        self.assertIsNone(launcher['first_observed_stable_state_ms']['loaded_minus_control_bounds'])
        self.assertEqual(launcher['maximum_capture_gap_ms'],{'control':120,'loaded':180,'loaded_minus_control':60})
        self.assertNotIn('longest_observed_unchanged_interval_upper_ms',launcher)
        self.assertEqual(effects['cpu']['drag']['longest_observed_unchanged_interval_upper_ms'],{'control':0,'loaded':300})

    def test_held_alt_tab_requires_two_identified_native_focus_sources(self):
        rows=[{'tiles':[0]*576,'begin_monotonic_ns':i*100_000_000,'end_monotonic_ns':i*100_000_000+1,
               'markers':[{'frame':desktop.PEER if i<6 else desktop.SCENE}], 'rectangles':{}} for i in range(12)]
        for row in rows[3:6]:
            row['tiles'][:20]=[0xffffff]*20
        receipts=[{'event':'injected','action_id':i+1,'command':c,'before_monotonic_ns':stamp,'after_monotonic_ns':stamp+1} for i,(c,stamp) in enumerate([('alt-tab-begin',110_000_000),('alt-tab-end',510_000_000)])]
        a={'id':'alt-tab','kind':'alt-tab','captures':rows,'injections':receipts}
        ready={'event':'scene-ready','protocol':'wayland','width':640,'height':360}
        streams={'scene':[ready,source(1,1,active=False),source(2,520_000_000)],
                 'peer':[ready,source(1,1,identity=desktop.PEER),source(2,520_000_000,active=False,identity=desktop.PEER)]}
        with patch.object(desktop,'validate_frames',side_effect=lambda rows,*a:rows):
            with self.assertRaisesRegex(BenchError,'independent scene'):
                desktop.metrics(a,Path('/unused'),'vela',PROFILE,streams,UID,check_pixels=False)
            for event in streams['peer'][1:]:
                event['pid']=43
            desktop.metrics(a,Path('/unused'),'vela',PROFILE,streams,UID,check_pixels=False)
            only_after=copy.deepcopy(a)
            for row in only_after['captures'][2:]:
                row['tiles']=[0]*576 if row['begin_monotonic_ns']<510_000_000 else [0xffffff]*576
            with self.assertRaisesRegex(BenchError,'while Alt was held'):
                desktop.metrics(only_after,Path('/unused'),'vela',PROFILE,streams,UID,check_pixels=False)
            streams['peer'][-1]['active']=True
            with self.assertRaisesRegex(BenchError,'focus'):
                desktop.metrics(a,Path('/unused'),'vela',PROFILE,streams,UID,check_pixels=False)

    def test_workspace_identity_and_topology_cannot_be_inferred_from_a_changed_picture(self):
        value={'schema':1,'event':'workspace-state','target':'plasma','stable_ids':True,'uid':UID,'count':2,'current_index':0,'ids':['a','b'],'names':['Desktop 1','Vela benchmark fixture'],'begin_monotonic_ns':'100'}
        desktop.workspace_audit(value,'plasma',UID)
        for key,replacement in [('uid',1),('ids',['a','a']),('count',3),('current_index',2),('begin_monotonic_ns','none')]:
            broken=dict(value,**{key:replacement})
            with self.subTest(key=key),self.assertRaises(BenchError):
                desktop.workspace_audit(broken,'plasma',UID)

    def test_invalid_scene_clock_does_not_prevent_shutdown(self):
        for value in (None, False, -1, 1.5, '1.2'):
            with self.subTest(value=value):
                c = desktop.Controller.__new__(desktop.Controller)
                c.host = c.record = c.layout = None
                process = object()
                lines = Mock(pending=True, records=[])
                lines.process.poll.return_value = None
                lines.next.side_effect = [{'event': 'scene-state', 'monotonic_ns': value}]
                c.lines = {'scene': lines}
                c.processes = {'scene': process}
                c.streams = {}
                with patch.object(desktop, 'stop_instrument') as stop, patch.object(desktop, 'stop_process') as terminate:
                    with self.assertRaisesRegex(BenchError, 'clock'):
                        c.stop('scene')
                stop.assert_called_once_with(None, None, None, 'scene')
                terminate.assert_called_once_with(process)
                self.assertFalse(c.processes)

    def test_source_failure_still_stops_every_owned_scene_and_keyboard(self):
        import io
        class FakeKeyboard:
            def __init__(self):
                self.stdin=io.BytesIO()
                self.waited=False
            def poll(self): return None
            def wait(self, timeout=None):
                self.waited=True
                return 0
        c=desktop.Controller.__new__(desktop.Controller)
        c.host=c.record=c.layout=None
        c.processes={'scene':object(),'peer':object()}
        c.lines={}
        c.streams={}
        c.result={}
        c.keyboard=FakeKeyboard()
        c.sysfs=None
        c.errors=io.BytesIO()
        with patch.object(c,'collect',side_effect=BenchError('scene exited')),patch.object(desktop,'stop_instrument') as stop,patch.object(desktop,'stop_process') as terminate:
            with self.assertRaisesRegex(BenchError,'scene exited'):
                c.close()
        self.assertEqual(c.keyboard.stdin.getvalue(),b'quit\n')
        self.assertTrue(c.keyboard.waited)
        self.assertEqual([call.args[-1] for call in stop.call_args_list],['scene','observation'])
        self.assertEqual(terminate.call_count,3)
        self.assertEqual(c.processes,{})
        self.assertTrue(c.errors.closed)

    def test_a_keyboard_that_outlives_kill_still_reads_back_the_device(self):
        import io
        import subprocess
        c=desktop.Controller.__new__(desktop.Controller)
        c.processes={}
        c.lines={}
        c.streams={}
        c.result={'uinput_cleanup':'failed'}
        c.keyboard=None
        c.errors=io.BytesIO()
        with tempfile.TemporaryDirectory() as temporary:
            c.sysfs=str(Path(temporary)/'input999')  # gone: the device was removed
            timeout=subprocess.TimeoutExpired(['vela-bench-input'],3)
            with patch.object(c,'collect'),patch.object(desktop,'stop_process',side_effect=timeout):
                with self.assertRaisesRegex(BenchError,'Keyboard stop'):
                    c.close()
        # The readback ran and passed, and did not clear the stop error.
        self.assertEqual(c.result['uinput_cleanup'],'passed')
        self.assertTrue(c.errors.closed)

    def test_missing_matrix_and_legacy_identity_cannot_pass_new_spec(self):
        from vela_bench.archive import atomic_json
        with tempfile.TemporaryDirectory() as temporary:
            directory=Path(temporary)
            value={'method':desktop.VERSION,'spec':desktop.SPEC,'status':'passed','phase':'slow-apps','failures':[],
                   'uinput_cleanup':'passed','family_complete':False,'uid':UID,'source_streams':{},'actions':[]}
            atomic_json(directory/'vela-desktop.json',value)
            with self.assertRaisesRegex(BenchError,'matrix'):
                desktop.audit_observation(directory,'vela',PROFILE,'slow-apps')
            # The method alone, matrix aside: a legacy one fails the
            # specification check before the matrix is looked at.
            for legacy in (f'p3-desktop-observation-v{i}' for i in range(1,7)):
                atomic_json(directory/'vela-desktop.json',dict(value,method=legacy))
                with self.subTest(method=legacy),self.assertRaisesRegex(BenchError,'specification changed'):
                    desktop.audit_observation(directory,'vela',PROFILE,'slow-apps')
            old = desktop.SPECS['p3-desktop-observation-v1']
            atomic_json(directory/'vela-desktop.json', dict(value, method=old['version'], spec=old))
            with self.assertRaisesRegex(BenchError, 'Unsupported desktop observation phase'):
                desktop.audit_observation(directory, 'vela', PROFILE, 'slow-apps')

    def test_rgb_marker_scan_survives_an_unaligned_preceding_candidate(self):
        from vela_bench.pixels import png_rgb
        with tempfile.TemporaryDirectory() as temporary:
            path=Path(temporary)/'capture.png'
            path.write_bytes(picture([80,80,640,360]))
            width,height,rgb=png_rgb(path)
            at=(96*width+95)*3
            rgb[at:at+3]=bytes((0,208,32))
            path.write_bytes(png_bytes(width,height,rgb))
            self.assertEqual(len(evidence(path)['markers']),1)

    def test_capture_retains_earlier_receipt_when_second_pulse_fails(self):
        import io
        import subprocess
        import sys
        from types import SimpleNamespace
        from vela_bench.host import Layout
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            c = desktop.Controller.__new__(desktop.Controller)
            c.record = {'uid': UID, 'gid': UID}
            c.directory = directory
            c.target = 'vela'
            c.layout = Layout(directory)
            c.profile = dict(PROFILE, primary='HEADLESS-1')
            c.health = lambda: None
            c.progress = None
            c.result = {'actions': [], 'failures': []}
            c.processes = {}
            c.lines = {}
            c.streams = {}
            c.keyboard = SimpleNamespace(stdin=io.BytesIO())
            c.active_injections = None
            c.errors = io.BytesIO()
            pulses = iter([
                {'event': 'injected', 'action_id': 1, 'before_monotonic_ns': 250, 'after_monotonic_ns': 251},
                BenchError('Instrument output deadline'),
            ])
            def next_input(deadline):
                item = next(pulses)
                if isinstance(item, BaseException):
                    raise item
                return item
            c.input_lines = desktop_base.DesktopInput(c.keyboard)
            c.input_lines.next = next_input
            cap_script = '''import json
for i in range(12):
    print(json.dumps({"event":"capture","index":i,"backend":"ext-image-copy-capture-v1","width":1280,"height":720,
                      "begin_monotonic_ns":100+i*100,"end_monotonic_ns":110+i*100,"tiles":[0]*576,"markers":[],
                      "rectangles":{"7426048":[80,80,640,360]}}), flush=True)
'''
            c.host = SimpleNamespace(
                spawn=lambda cmd, err: subprocess.Popen([sys.executable, '-c', cap_script],
                                                        stdout=subprocess.PIPE, stderr=err, bufsize=0),
                run=lambda *a, **k: SimpleNamespace(returncode=0, stdout='inactive\n', stderr=''),
            )
            with patch.object(desktop, 'validate_frames', side_effect=lambda rows, *a, **k: rows):
                with self.assertRaisesRegex(BenchError, 'deadline'):
                    c.pointer('window-drag', 'drag')
            self.assertEqual(len(c.result['actions']), 1)
            self.assertEqual(len(c.result['actions'][0]['injections']), 1)
            self.assertTrue(c.result['actions'][0]['injections'][0]['command'].startswith('point '))
            # A cleanup that fails as well is recorded next to the error that
            # stopped the capture, never in its place.
            from vela_bench.host import HostOperationError
            def run(command, **kwargs):
                if any('vela-benchmark-capture.service' in str(part) for part in command):
                    raise HostOperationError(command, 1, '', 'show timed out')
                return SimpleNamespace(returncode=0, stdout='inactive\n', stderr='')
            c.host.run = run
            c.result['actions'].clear()
            c.input_lines = desktop_base.DesktopInput(c.keyboard)
            c.input_lines.next = next_input
            pulses = iter([
                {'event': 'injected', 'action_id': 1, 'before_monotonic_ns': 250, 'after_monotonic_ns': 251},
                BenchError('Instrument output deadline'),
            ])
            with patch.object(desktop, 'validate_frames', side_effect=lambda rows, *a, **k: rows):
                with self.assertRaisesRegex(BenchError, 'deadline'):
                    c.pointer('window-drag', 'drag')
            action = c.result['actions'][0]
            self.assertIn('deadline', action['error'])
            self.assertIn('show timed out', action['cleanup_error'])

    def test_loaded_preserves_producer_jsonl_when_unit_cleanup_fails(self):
        import json
        import subprocess
        import sys
        from types import SimpleNamespace
        from vela_bench.host import HostOperationError, Layout
        producer_script = '''import json,sys
print(json.dumps({"event":"producer-presented","frame":1}), flush=True)
sys.stdin.read()
print(json.dumps({"event":"producer-summary","frames":1}), flush=True)
'''
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            c = desktop.Controller.__new__(desktop.Controller)
            c.record = {'uid': UID, 'gid': UID}
            c.directory = directory
            c.target = 'vela'
            c.layout = Layout(directory)
            c.profile = PROFILE
            c.result = {'actions': [], 'loads': {}, 'failures': []}
            c.start = lambda *a, **k: None
            c.host = SimpleNamespace(
                spawn=lambda cmd, err: subprocess.Popen([sys.executable, '-c', producer_script],
                                                        stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                                        stderr=err, bufsize=0),
            )
            with patch.object(desktop, 'ui_actions', side_effect=BenchError('ui failed')), \
                    patch.object(desktop, 'stop_instrument', side_effect=HostOperationError(['systemctl'], 1, '', 'timeout')):
                with self.assertRaisesRegex(BenchError, 'ui failed'):
                    desktop.loaded(c, 'explicit')
            jsonl = directory / 'vela-desktop-load-explicit.jsonl'
            self.assertTrue(jsonl.is_file())
            rows = [json.loads(line) for line in jsonl.read_text().splitlines()]
            self.assertEqual(rows[0]['event'], 'producer-presented')
            self.assertTrue(any('Producer unit:' in f for f in c.result['failures']), c.result['failures'])

    def test_compact_marker_keeps_all_32_identity_bits_in_a_half_width_scene(self):
        width,height=512,360
        rgb=bytearray(bytes((32,40,48))*width*height)
        def fill(x,y,w,h,color):
            for line in range(y,y+h):
                rgb[(line*width+x)*3:(line*width+x+w)*3]=bytes(color)*w
        for x,color in ((16,(208,32,208)),(32,(32,208,32)),(304,(32,64,224)),(320,(224,128,32))):
            fill(x,16,16,32,color)
        for bit in range(32):
            fill(48+bit*8,16,8,32,(255,255,255) if desktop.SCENE>>bit&1 else (32,40,48))
        fill(width-24,height-24,16,16,(200,80,120))
        with tempfile.TemporaryDirectory() as temporary:
            path=Path(temporary)/'capture.png'
            path.write_bytes(png_bytes(width,height,rgb))
            result=evidence(path)
        self.assertEqual(result['rectangles'],{str(desktop.SCENE):[0,0,512,360]})
