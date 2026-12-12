# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Independent PNG/source rejection tests for the P3 acceptance path."""
import copy
import hashlib
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from vela_bench import BenchError,desktop
from vela_bench.desktop_pixels import evidence
from vela_bench.pixels import png_bytes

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


def resize(directory):
    captures=[]
    stream=[{'event':'scene-ready','protocol':'wayland','width':640,'height':360},source(1,50_000_000)]
    path=desktop.pointer_path([80,80,640,360],PROFILE,'resize')
    commands=[path[0],'down',*path[1:],'up']
    injections=[]
    for i,c in enumerate(commands):
        stamp=211_000_000+i*70_000_000
        injections.append({'event':'injected','action_id':i+1,'command':c,'before_monotonic_ns':stamp,'after_monotonic_ns':stamp+1_000_000})
    stream.append({'event':'resize-request','accepted':True,'id':desktop.SCENE,'monotonic_ns':282_000_000})
    for i in range(12):
        growth=max(0,i-2)*13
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


class DesktopV2(unittest.TestCase):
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

    def test_move_and_resize_response_is_the_window_geometry_after_the_press(self):
        with tempfile.TemporaryDirectory() as temporary:
            directory=Path(temporary)
            a=resize(directory)
            actual=desktop.metrics(a,directory,'vela',PROFILE,a['source_streams'],UID)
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
            changed=desktop.metrics(b,directory,'vela',PROFILE,b['source_streams'],UID,check_pixels=False)
            self.assertEqual(changed['first_observed_response_upper_ms'],actual['first_observed_response_upper_ms'])
            # The window grows up to the last capture: no settled size, so
            # no settling bound, whatever the output's tiles do.
            self.assertIsNone(actual['first_observed_stable_state_upper_ms'])
            settled=copy.deepcopy(a)
            for row in settled['captures'][-1:]:
                row['rectangles'][str(desktop.SCENE)]=list(settled['captures'][-2]['rectangles'][str(desktop.SCENE)])
            settled['source_streams']['scene'][-1].update(width=settled['captures'][-2]['rectangles'][str(desktop.SCENE)][2],
                                                         height=settled['captures'][-2]['rectangles'][str(desktop.SCENE)][3])
            value=desktop.metrics(settled,directory,'vela',PROFILE,settled['source_streams'],UID,check_pixels=False)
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
               'markers':[{'frame':desktop.SCENE}], 'rectangles':{}} for i in range(12)]
        for row in rows[3:6]:
            row['tiles'][:20]=[0xffffff]*20
        receipts=[{'event':'injected','action_id':i+1,'command':c,'before_monotonic_ns':stamp,'after_monotonic_ns':stamp+1} for i,(c,stamp) in enumerate([('alt-tab-begin',110_000_000),('alt-tab-end',510_000_000)])]
        a={'id':'alt-tab','kind':'alt-tab','captures':rows,'injections':receipts}
        ready={'event':'scene-ready','protocol':'wayland','width':640,'height':360}
        streams={'scene':[ready,source(1,1,active=False),source(2,520_000_000)],
                 'peer':[ready,source(1,1,identity=desktop.PEER),source(2,520_000_000,active=False,identity=desktop.PEER)]}
        with patch.object(desktop,'validate_frames',side_effect=lambda rows,*a:rows):
            desktop.metrics(a,Path('/unused'),'vela',PROFILE,streams,UID,check_pixels=False)
            # If captures 2..5 stay unchanged and only capture 6+ changes after Alt is released, reject.
            delayed = copy.deepcopy(a)
            for row in delayed['captures'][2:6]:
                row['tiles'] = [0] * 576
            for row in delayed['captures'][6:]:
                row['tiles'][:20] = [0xffffff] * 20
            with self.assertRaisesRegex(BenchError, 'while Alt was held'):
                desktop.metrics(delayed, Path('/unused'), 'vela', PROFILE, streams, UID, check_pixels=False)
            streams['peer'][-1]['active']=True
            with self.assertRaisesRegex(BenchError,'focus'):
                desktop.metrics(a,Path('/unused'),'vela',PROFILE,streams,UID,check_pixels=False)

    def test_workspace_identity_and_topology_cannot_be_inferred_from_a_changed_picture(self):
        value={'schema':1,'event':'workspace-state','target':'plasma','uid':UID,'count':2,'current_index':0,'ids':['a','b'],'names':['Desktop 1','Vela benchmark fixture'],'begin_monotonic_ns':'100'}
        desktop.workspace_audit(value,'plasma',UID)
        for key,replacement in [('uid',1),('ids',['a','a']),('count',3),('current_index',2),('begin_monotonic_ns','none')]:
            broken=dict(value,**{key:replacement})
            with self.subTest(key=key),self.assertRaises(BenchError):
                desktop.workspace_audit(broken,'plasma',UID)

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
            for legacy in ('p3-desktop-observation-v1','p3-desktop-observation-v2'):
                atomic_json(directory/'vela-desktop.json',dict(value,method=legacy))
                with self.subTest(method=legacy),self.assertRaisesRegex(BenchError,'specification changed'):
                    desktop.audit_observation(directory,'vela',PROFILE,'slow-apps')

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
            c._active_injections = None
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
            c.input_lines = SimpleNamespace(next=next_input)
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
            self.assertTrue(any('Producer cleanup:' in f for f in c.result['failures']), c.result['failures'])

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


class FakeWorkspaces:
    """A desktop's workspaces behind the Controller calls workspace_actions makes."""
    FIXTURE = 'Vela benchmark fixture'

    def __init__(self, count=1, fail=None):
        self.names, self.current, self.fail, self.calls = ['Desktop 1', *['Other'] * (count - 1)], 0, fail, []
        self.ids, self.next_id = [str(i + 1) for i in range(count)], count + 1

    def add(self, name):
        self.names.append(name)
        self.ids.append(str(self.next_id))
        self.next_id += 1

    def state(self):
        return {'schema': 1, 'event': 'workspace-state', 'target': 'vela', 'uid': UID, 'count': len(self.names),
                'current_index': self.current, 'ids': list(self.ids), 'names': list(self.names),
                'begin_monotonic_ns': '1'}

    def workspace(self, operation='state', *arguments):
        self.calls.append(' '.join((operation, *arguments)))
        if self.fail == operation:
            if operation == 'create':
                self.add('Unnamed')  # created, never named
            raise BenchError(operation + ' failed')
        if operation == 'create' and len(self.names) == 1:
            self.add(self.FIXTURE)
        elif operation == 'remove':
            if self.names[1:] != [self.FIXTURE] or self.ids[1:] != list(arguments) or self.current:
                raise BenchError('refusing to remove a workspace not created by the fixture')
            self.names.pop()
            self.ids.pop()
        return self.state()

    def start(self):
        pass

    def pulse(self, command):
        self.calls.append(command)
        self.current = 0 if command == 'workspace-previous' else self.current

    def simple(self, name, kind, commands):
        self.calls.append(name)
        if self.fail == name:
            self.current = 1  # stopped on the fixture workspace
            raise BenchError(name + ' failed')
        self.current = 1 if kind == 'workspace-out' else 0


class WorkspaceFixture(unittest.TestCase):
    def run_actions(self, desktop_state):
        result = {'failures': []}
        with patch('vela_bench.desktop.time.sleep'):
            desktop.workspace_actions(desktop_state, 'vela', result)
        return result

    def test_adds_switches_and_removes_only_its_own_workspace(self):
        fake = FakeWorkspaces()
        result = self.run_actions(fake)
        self.assertEqual(fake.calls, ['state', 'create', 'workspace-out', 'workspace-back', 'state', 'remove 2'])
        self.assertEqual(result['workspace_restored']['names'], ['Desktop 1'])
        fake = FakeWorkspaces(count=2)
        result = self.run_actions(fake)
        self.assertFalse(any(call.startswith('remove') for call in fake.calls))
        self.assertEqual(result['workspace_restored']['names'], ['Desktop 1', 'Other'])

    def test_a_failed_switch_still_returns_and_removes_the_fixture(self):
        fake = FakeWorkspaces(fail='workspace-back')
        with self.assertRaisesRegex(BenchError, 'workspace-back failed'):
            self.run_actions(fake)
        self.assertEqual(fake.calls[-4:], ['state', 'workspace-previous', 'state', 'remove 2'])
        self.assertEqual(fake.names, ['Desktop 1'])

    def test_a_failed_creation_is_cleaned_up_without_hiding_its_error(self):
        # The workspace appeared but the creation never reported it (the
        # adapter rolls back what it acknowledged): with no id of ours,
        # nothing is removed, and that is reported next to the creation
        # error, which still stops P3.
        fake = FakeWorkspaces(fail='create')
        result = {'failures': []}
        with patch('vela_bench.desktop.time.sleep'), self.assertRaisesRegex(BenchError, 'create failed'):
            desktop.workspace_actions(fake, 'vela', result)
        self.assertFalse(any(call.startswith('remove') for call in fake.calls))
        self.assertEqual(fake.names, ['Desktop 1', 'Unnamed'])
        self.assertEqual(result['failures'], ['Workspace cleanup: Workspace fixture ownership unknown; nothing removed'])

    def test_a_replacement_with_the_fixture_name_is_never_removed(self):
        # Ours goes and another takes its place and name before cleanup: the
        # removal names our id, which the replacement does not have.
        fake = FakeWorkspaces()
        original = fake.simple
        def simple(name, kind, commands):
            original(name, kind, commands)
            if name == 'workspace-back':
                fake.names.pop()
                fake.ids.pop()
                fake.add(fake.FIXTURE)
        fake.simple = simple
        with self.assertRaisesRegex(BenchError, 'Workspace cleanup: refusing'):
            self.run_actions(fake)
        self.assertEqual(fake.calls[-1], 'remove 2')
        self.assertEqual((fake.names, fake.ids), (['Desktop 1', fake.FIXTURE], ['1', '3']))

    def test_a_cleanup_failure_alone_fails_the_observation(self):
        fake = FakeWorkspaces()
        fake.FIXTURE = 'Renamed meanwhile'
        fake.workspace = (lambda original: lambda operation='state', *arguments: (
            original(operation, *arguments) if operation != 'remove'
            else (_ for _ in ()).throw(BenchError('removal failed'))))(fake.workspace)
        with self.assertRaisesRegex(BenchError, 'Workspace cleanup: removal failed'):
            self.run_actions(fake)

    def test_a_failed_switch_on_two_workspaces_reports_unrestored_cleanup(self):
        fake = FakeWorkspaces(count=2, fail='workspace-back')
        fake.pulse = lambda command: fake.calls.append(command)  # shortcut does not move back to index 0
        result = {'failures': []}
        with patch('vela_bench.desktop.time.sleep'), self.assertRaisesRegex(BenchError, 'workspace-back failed'):
            desktop.workspace_actions(fake, 'vela', result)
        self.assertNotIn('workspace_restored', result)
        self.assertTrue(any('Workspace cleanup:' in f for f in result['failures']), result['failures'])

    def test_a_desktop_not_on_workspace_one_is_refused_untouched(self):
        fake = FakeWorkspaces(count=2)
        fake.current = 1
        with self.assertRaisesRegex(BenchError, 'workspace one'):
            self.run_actions(fake)
        self.assertEqual(fake.calls, ['state'])
