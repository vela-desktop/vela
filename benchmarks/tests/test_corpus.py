# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
import base64
import copy
import hashlib
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import Mock, patch

from vela_bench import BenchError, corpus, platform_workloads
from vela_bench.pixels import image_hash, png_bytes, png_rgb


def inventory(available=True):
    result={}
    for case,tool in corpus.CASES.items():
        if not available:
            result[case]={'tool':tool,'status':'unsupported','reason':'not-installed'}
            continue
        desc={'schema':1,'method':corpus.METHOD,'content_sha256':corpus.CONTENT_HASH,'font_requested':'DejaVu Sans',
              'font_size_px':16,'font_resolved':'DejaVu Sans','font_sha256':'b'*64,'font_file':'/fixed/font.ttf',
              'toolkit':'GTK' if case=='gtk-wayland' else 'Qt','toolkit_version':'1.0',
              'cases':[c for c,t in corpus.CASES.items() if t==tool]}
        if case=='browser-wayland':
            desc.update(engine_version='1.0',chromium_version='100.0')
        result[case]={'tool':tool,'status':'available','binary_sha256':'a'*64,'description':desc}
    return result


def source(case='qt-wayland'):
    event = dict(inventory()[case]['description'],event='corpus-state',case=case,uid=1001,pid=42,protocol='wayland',backend='wayland',
                 canvas_width=100,canvas_height=80,maximized=False,reported_scale=1,sequence=1,monotonic_ns=20)
    if case != 'gtk-wayland':
        event['font_actual_family'] = 'DejaVu Sans'
    return event


def image(case='qt-wayland',scale=1.,duplicate=False,*,size=(100,80),origin=(40,40)):
    w,h=400,300
    rgb=bytearray(b'\xff\xff\xff'*(w*h))
    cw,ch=size
    for corner,color in enumerate(corpus.palette(case)):
        left=origin[0]+round((cw-24 if corner%2 else 8)*scale)
        top=origin[1]+round((ch-24 if corner//2 else 8)*scale)
        for y in range(top,top+round(16*scale)):
            for x in range(left,left+round(16*scale)):
                rgb[(y*w+x)*3:(y*w+x)*3+3]=color
    if duplicate:
        color=corpus.palette(case)[0]
        for y in range(230,246):
            for x in range(320,336):
                rgb[(y*w+x)*3:(y*w+x)*3+3]=color
    return w,h,rgb


class Corpus(unittest.TestCase):
    def run_opened(self, directory):
        # Exercise one actual generation path with a private synthetic capture.
        tools = inventory(False)
        tools['qt-wayland'] = inventory()['qt-wayland']
        record = {'uid': 1001, 'corpus_inventory': tools}
        w, h, rgb = image()
        profile = {'primary': 'HEADLESS-1', 'outputs': [], 'mode': {'width': w, 'height': h}}
        host, keys = Mock(), Mock()
        host.run.return_value.stdout = json.dumps({
            'event': 'capture', 'backend': 'ext-image-copy-capture-v1', 'index': 0, 'width': w, 'height': h,
            'begin_monotonic_ns': 900_000_000, 'end_monotonic_ns': 900_000_001,
            'png_base64': base64.b64encode(png_bytes(w, h, rgb)).decode()})
        keys.next.return_value = {'event': 'injected', 'before_monotonic_ns': 10, 'after_monotonic_ns': 11}
        result = {'scenarios': {}}
        with (patch.object(platform_workloads, 'SCALES', (1.,)), patch.object(platform_workloads, 'STATES', ('opened',)),
              patch.object(platform_workloads, 'apply_outputs', return_value=[]),
              patch.object(corpus, 'Lines') as lines, patch.object(corpus, 'settle'),
              patch.object(corpus, 'user_command'), patch.object(corpus, 'stop_process'),
              patch.object(corpus, 'stop_instrument')):
            lines.return_value.records = [source()]
            lines.return_value.next.return_value = lines.return_value.records[0]
            corpus.run(host, record, directory, 'vela', Mock(helper=directory/'launcher.py'), profile,
                       Mock(), None, result, Mock(), keys, None)
        return result['scenarios']['corpus-qt-wayland-100-opened'], profile

    def test_creation_and_audit_each_decode_one_verified_original_and_crop(self):
        directory = Path(self.enterContext(tempfile.TemporaryDirectory()))
        with patch.object(corpus, 'png_rgb', wraps=png_rgb) as decode:
            row, profile = self.run_opened(directory)
            for stage in ('creation', 'audit'):
                if stage == 'audit':
                    self.assertEqual(corpus.row_metrics(row, directory, profile, 'vela',
                                                        inventory()['qt-wayland'], 1001), row['metrics'])
                with self.subTest(stage=stage):
                    self.assertEqual(decode.call_count, 2)
                    for call, kind in zip(decode.call_args_list, ('image', 'crop'), strict=True):
                        self.assertEqual(call.args[0], directory/row[kind+'_file'])
                        self.assertEqual(hashlib.sha256(call.kwargs['raw']).hexdigest(), row[kind+'_sha256'])
                decode.reset_mock()
        for kind in ('image', 'crop'):
            path = directory/row[kind+'_file']
            original = path.read_bytes()
            path.write_bytes(original + b'!')
            with self.subTest(kind=kind), self.assertRaisesRegex(BenchError, 'evidence changed'):
                corpus.row_metrics(row, directory, profile, 'vela', inventory()['qt-wayland'], 1001)
            self.assertEqual(path.read_bytes(), original + b'!')
            path.write_bytes(original)

    def test_creation_checks_crop_after_writing(self):
        def damaged(path, data, *, crop=False):
            path.write_bytes(data[:-1] if crop else data)

        def failed(path, data, *, crop=False):
            if crop:
                raise OSError('crop write failed')
            path.write_bytes(data)

        with tempfile.TemporaryDirectory() as tmp:
            with (patch.object(corpus, 'save_capture', side_effect=damaged),
                  self.assertRaisesRegex(BenchError, 'evidence changed')):
                self.run_opened(Path(tmp))
            with (patch.object(corpus, 'save_capture', side_effect=failed),
                  self.assertRaisesRegex(OSError, 'crop write failed')):
                self.run_opened(Path(tmp))
            with (patch.object(corpus, 'png_bytes', return_value=png_bytes(1, 1, b'abc')),
                  self.assertRaisesRegex(BenchError, 'crop resampled')):
                self.run_opened(Path(tmp))

    def test_settling_precedes_each_action_and_final_capture(self):
        row = {"source_events": [{"monotonic_ns": 10_000_000}, {"monotonic_ns": 830_000_000}],
               "injections": [{"before_monotonic_ns": 810_000_000, "after_monotonic_ns": 811_000_000}],
               "capture": {"begin_monotonic_ns": 1_711_000_000}}
        corpus.audit_settling(row)
        with self.assertRaisesRegex(BenchError, "overlap"):
            corpus.audit_settling(dict(row, injections=[dict(row["injections"][0], before_monotonic_ns=260_000_000)]))
        with self.assertRaisesRegex(BenchError, "overlap"):
            corpus.audit_settling(dict(row, capture={"begin_monotonic_ns": 1_710_999_999}))
        row["source_events"].append({"monotonic_ns": 1_411_000_000})
        corpus.audit_settling(row, after_configure_ms=200)
        with self.assertRaisesRegex(BenchError, "quiet"):
            corpus.audit_settling(row)

    def test_original_and_crop_roundtrip_without_resampling(self):
        with tempfile.TemporaryDirectory() as tmp:
            path=Path(tmp)/'capture.png'
            w,h,rgb=image()
            path.write_bytes(png_bytes(w,h,rgb))
            self.assertEqual(png_rgb(path),(w,h,rgb))
            metrics,crop=corpus.image_metrics(path,source(),'qt-wayland',{'width':w,'height':h},1.)
            self.assertEqual(metrics['span_error_pixels'],0)
            self.assertEqual(metrics['crop_bounds'],[40,40,140,120])
            path.write_bytes(png_bytes(*crop))
            self.assertEqual(png_rgb(path),(100,80,bytearray(crop[2])))

    def test_wrong_scale_is_measured_outcome_not_fabricated_zero_error(self):
        with tempfile.TemporaryDirectory() as tmp:
            path=Path(tmp)/'capture.png'
            w,h,rgb=image()
            path.write_bytes(png_bytes(w,h,rgb))
            metrics,_=corpus.image_metrics(path,source(),'qt-wayland',{'width':w,'height':h},1.5)
            self.assertFalse(metrics['geometry_within_tolerance'])
            self.assertGreater(metrics['span_error_pixels'],2)
            self.assertIsNone(metrics['text_quality_score'])

    def test_ambiguous_marker_or_wrong_family_cannot_choose_good_crop(self):
        w,h,rgb=image(duplicate=True)
        with self.assertRaises(BenchError):
            corpus.markers(rgb,w,'qt-wayland')
        w,h,rgb=image()
        with self.assertRaises(BenchError):
            corpus.markers(rgb,w,'gtk-wayland')

    def test_tooltip_shadow_invalidates_corner_instead_of_moving_the_marker(self):
        w,h,rgb=image(scale=2.)
        # At 200%, the failed real frame lost the left nine columns of its
        # orange marker to a tooltip shadow. Keep rejecting this contamination.
        left=40+(100-24)*2
        top=40+(80-24)*2
        for y in range(top,top+32):
            for x in range(left,left+9):
                rgb[(y*w+x)*3:(y*w+x)*3+3]=bytes((223,128,32))
        with self.assertRaisesRegex(BenchError,'qt-wayland/bottom-right, found 0'):
            corpus.markers(rgb,w,'qt-wayland')

    def test_all_four_unique_palettes_survive_fractional_scales(self):
        with tempfile.TemporaryDirectory() as tmp:
            path=Path(tmp)/'capture.png'
            for case in corpus.CASES:
                for scale in (1.,1.25,1.5,1.75,2.):
                    w,h,rgb=image(case,scale)
                    path.write_bytes(png_bytes(w,h,rgb))
                    meta=source(case)
                    if case=='qt-xwayland':
                        meta.update(x11_width=round(100*scale),x11_height=round(80*scale),x11_root_width=w,x11_root_height=h)
                    metrics,_=corpus.image_metrics(path,meta,case,{'width':w,'height':h},scale)
                    self.assertTrue(metrics['geometry_within_tolerance'],(case,scale,metrics))

    def test_x11_native_and_logical_root_policies_have_same_physical_mapping(self):
        mode={'width':1920,'height':1080}
        meta=dict(canvas_width=480,canvas_height=320,x11_width=960,x11_height=640,x11_root_width=1920,x11_root_height=1080)
        self.assertEqual(corpus.physical_scale(meta,'qt-xwayland',mode,2.),(2.,2.))
        meta.update(x11_width=480,x11_height=320,x11_root_width=960,x11_root_height=540)
        self.assertEqual(corpus.physical_scale(meta,'qt-xwayland',mode,2.),(2.,2.))
        del meta['x11_width']
        with self.assertRaises(BenchError):
            corpus.physical_scale(meta,'qt-xwayland',mode,2.)

    def test_source_backend_uid_font_content_and_sequence_are_required(self):
        item=inventory()['qt-wayland']
        row=source()
        self.assertEqual(corpus.source_audit([row],'qt-wayland',item,1001),row)
        for key,value in [('backend','xcb'),('protocol','x11'),('uid',1000),('font_sha256','c'*64),
                          ('content_sha256','c'*64),('sequence',2),('monotonic_ns','20'),('reported_scale',float('nan'))]:
            with self.subTest(key=key),self.assertRaises(BenchError):
                corpus.source_audit([dict(row,**{key:value})],'qt-wayland',item,1001)

    def test_browser_requires_ready_local_sandboxed_page(self):
        row=source('browser-wayland')
        item=inventory()['browser-wayland']
        with self.assertRaises(BenchError):
            corpus.source_audit([row],'browser-wayland',item,1001)
        row.update(sandbox='enabled',page_requests='inline-local-only',dom={'ready':True,'width':100,'height':80,'font':'"DejaVu Sans"'})
        self.assertEqual(corpus.source_audit([row],'browser-wayland',item,1001),row)
        for font in (None, 'Other', '"DejaVu Sans", serif'):
            with self.subTest(font=font), self.assertRaisesRegex(BenchError, 'computed font'):
                corpus.source_audit([dict(row, dom=dict(row['dom'], font=font))], 'browser-wayland', item, 1001)
        row['sandbox']='disabled'
        with self.assertRaises(BenchError):
            corpus.source_audit([row],'browser-wayland',item,1001)

    def test_actual_qt_family_required_even_with_correct_fontconfig_identity(self):
        for case in corpus.CASES:
            row = source(case)
            if case == 'qt-xwayland':
                row.update(protocol='x11', backend='xcb')
            elif case == 'browser-wayland':
                row.update(sandbox='enabled', page_requests='inline-local-only',
                           dom={'ready':True, 'width':100, 'height':80, 'font':'DejaVu Sans'})
            item = inventory()[case]
            self.assertEqual(corpus.source_audit([row], case, item, 1001), row)
            if case != 'gtk-wayland':
                for family in (None, 'Other'):
                    with self.subTest(case=case, family=family), self.assertRaisesRegex(BenchError, 'font'):
                        corpus.source_audit([dict(row, font_actual_family=family)], case, item, 1001)

    def test_unavailable_cases_are_explicit_and_do_not_count_as_tests(self):
        saved={'corpus_inventory':inventory(False),'corpus_uid':1001,'corpus_availability':{
            case:{'status':'unsupported','reason':'not-installed'} for case in corpus.CASES},'scenarios':{}}
        self.assertEqual(corpus.audit(saved,Path('/unused'),{},'vela'),[])
        del saved['corpus_availability']['gtk-wayland']
        with self.assertRaises(BenchError):
            corpus.audit(saved,Path('/unused'),{},'vela')

    def test_runtime_unsupported_needs_declared_receipt_not_silent_omission(self):
        saved={'corpus_inventory':inventory(),'corpus_uid':1001,'corpus_availability':{case:{'status':'unsupported','reason':'fixed-font-unavailable',
            'receipt':{'schema':1,'event':'corpus-unsupported','case':case,'reason':'fixed-font-unavailable'}} for case in corpus.CASES},'scenarios':{}}
        self.assertEqual(corpus.audit(saved,Path('/unused'),{},'vela'),[])
        saved['corpus_availability']['qt-wayland']['reason']='crashed'
        with self.assertRaises(BenchError):
            corpus.audit(saved,Path('/unused'),{},'vela')

    def test_tool_path_content_and_binary_digest_cannot_be_supplied_by_descriptor(self):
        for key,value in [('tool','/tmp/other'),('binary_sha256','unknown')]:
            inv=inventory()
            inv['qt-wayland'][key]=value
            with self.assertRaises(BenchError):
                corpus.validate_inventory(inv)
        inv=inventory()
        inv['qt-wayland']['description']['content_sha256']='c'*64
        with self.assertRaises(BenchError):
            corpus.validate_inventory(inv)

    def test_matrix_cannot_be_replaced_by_supported_label(self):
        saved={'corpus_inventory':inventory(),'corpus_uid':1001,'corpus_availability':{
            case:{'status':'supported','cases':25} for case in corpus.CASES},'scenarios':{}}
        with self.assertRaises((BenchError,KeyError)):
            corpus.audit(saved,Path('/unused'),{},'vela')

    def test_snap_and_restore_need_complete_geometry_and_ordered_source_states(self):
        case = 'qt-wayland'
        item = inventory()[case]
        profile = {'outputs':[], 'mode':{'width':400, 'height':300}}

        def receipt(command, start):
            return {'event':'injected', 'command':command, 'before_monotonic_ns':start,
                    'after_monotonic_ns':start+1}

        def fixture(state, size, origin):
            stem = f'vela-corpus-{case}-100-{state}'
            w, h, rgb = image(size=size, origin=origin)
            path = directory/(stem+'.png')
            path.write_bytes(png_bytes(w,h,rgb))
            events = [source()]
            if state == 'restored':
                injections = [receipt('maximize', 30), receipt('restore', 40)]
                events.append(dict(source(), sequence=2, monotonic_ns=35, maximized=True,
                                   canvas_width=388, canvas_height=260))
            else:
                injections = [receipt(state, 30)]
            events.append(dict(source(), sequence=len(events)+1, monotonic_ns=45,
                               canvas_width=size[0], canvas_height=size[1]))
            _, crop = corpus.image_metrics(path, events[-1], case, profile['mode'], 1.)
            crop_path = directory/(stem+'-crop.png')
            crop_path.write_bytes(png_bytes(*crop))
            return {'case':case, 'scale':1., 'state':state, 'initial_canvas':[100,80], 'outputs':[],
                    'source':events[-1], 'source_events':events, 'injections':injections,
                    'pointer_parking':receipt(corpus.PARK_COMMAND, 10),
                    'capture':{'event':'capture', 'backend':'ext-image-copy-capture-v1', 'index':0,
                               'width':w, 'height':h, 'begin_monotonic_ns':50, 'end_monotonic_ns':51},
                    'image_file':path.name, 'image_sha256':image_hash(path),
                    'crop_file':crop_path.name, 'crop_sha256':image_hash(crop_path)}

        def audit(row):
            return corpus.row_metrics(row, directory, profile, 'vela', item, 1001)

        with tempfile.TemporaryDirectory() as tmp:
            directory = Path(tmp)
            self.assertTrue(audit(fixture('snap-right', (190, 260), (205, 30)))['geometry_within_tolerance'])
            for size, origin in (((190, 150), (205, 30)), ((190, 260), (145, 30))):
                with self.subTest(size=size), self.assertRaises(BenchError):
                    audit(fixture('snap-right', size, origin))
            original = fixture('restored', (100, 80), (40, 40))
            self.assertTrue(audit(original)['geometry_within_tolerance'])
            for change in ('missing', 'already-maximized', 'early', 'late', 'short', 'width', 'unacknowledged'):
                row = copy.deepcopy(original)
                events = row['source_events']
                if change == 'missing':
                    events.pop(1)
                    events[-1]['sequence'] = 2
                elif change == 'already-maximized':
                    events[0]['maximized'] = True
                elif change == 'early':
                    events[1]['monotonic_ns'] = 29
                elif change == 'late':
                    events[1]['monotonic_ns'] = 40
                elif change == 'short':
                    events[1]['canvas_height'] = 150
                elif change == 'width':
                    events[1]['canvas_width'] = 200
                else:
                    events[1]['maximized'] = False
                with self.subTest(change=change), self.assertRaises(BenchError):
                    audit(row)

    def test_crop_pixels_and_initial_geometry_are_bound_to_source_not_only_hashes(self):
        case='qt-wayland'
        meta=source(case)
        item=inventory()[case]
        with tempfile.TemporaryDirectory() as tmp:
            directory=Path(tmp)
            w,h,rgb=image()
            stem='vela-corpus-qt-wayland-100-opened'
            encoded=png_bytes(w,h,rgb)
            (directory/(stem+'.png')).write_bytes(encoded)
            metrics,crop=corpus.image_metrics(directory/(stem+'.png'),meta,case,{'width':w,'height':h},1.)
            crop_bytes=png_bytes(*crop)
            (directory/(stem+'-crop.png')).write_bytes(crop_bytes)
            row={'case':case,'scale':1.,'state':'opened','initial_canvas':[100,80],'outputs':[],
                'source':meta,'source_events':[meta],'injections':[],
                'pointer_parking':{'event':'injected','command':corpus.PARK_COMMAND,'before_monotonic_ns':10,'after_monotonic_ns':11},
                'capture':{'event':'capture','backend':'ext-image-copy-capture-v1','index':0,'width':w,'height':h,
                           'begin_monotonic_ns':30,'end_monotonic_ns':31},
                'image_file':stem+'.png','image_sha256':hashlib.sha256(encoded).hexdigest(),
                'crop_file':stem+'-crop.png','crop_sha256':hashlib.sha256(crop_bytes).hexdigest()}
            profile={'outputs':[],'mode':{'width':w,'height':h}}
            self.assertEqual(corpus.row_metrics(row,directory,profile,'vela',item,1001),metrics)
            for key in ('image_file','crop_file'):
                for name in ('../outside.png','/tmp/outside.png'):
                    with self.subTest(key=key,name=name), self.assertRaisesRegex(BenchError,'evidence changed'):
                        corpus.row_metrics(dict(row,**{key:name}),directory,profile,'vela',item,1001)
            original=directory/(stem+'.png')
            original.unlink()
            outside=directory/'outside.png'
            outside.write_bytes(encoded)
            original.symlink_to(outside)
            with self.assertRaisesRegex(BenchError,'evidence changed'):
                corpus.row_metrics(row,directory,profile,'vela',item,1001)
            original.unlink()
            original.write_bytes(encoded)
            row['initial_canvas']=[99,80]
            with self.assertRaisesRegex(BenchError,'initial size'):
                corpus.row_metrics(row,directory,profile,'vela',item,1001)
            row['initial_canvas']=[100,80]
            pixels=bytearray(crop[2])
            pixels[0]^=1
            changed=png_bytes(crop[0],crop[1],pixels)
            (directory/row['crop_file']).write_bytes(changed)
            row['crop_sha256']=hashlib.sha256(changed).hexdigest()
            with self.assertRaisesRegex(BenchError,'crop resampled'):
                corpus.row_metrics(row,directory,profile,'vela',item,1001)

    def test_png_crop_limits_and_crc_are_checked(self):
        with self.assertRaises(BenchError):
            png_bytes(9000,1,b'')
        with tempfile.TemporaryDirectory() as tmp:
            p=Path(tmp)/'bad.png'
            raw=bytearray(png_bytes(1,1,b'abc'))
            raw[-1]^=1
            p.write_bytes(raw)
            with self.assertRaises(BenchError):
                png_rgb(p)


class CorpusTransitions(unittest.TestCase):
    def test_quiet_pipe_and_duplicate_maximize_cannot_finish_restore(self):
        process, events = Mock(), Mock(pending=b'')
        initial = source()
        previous = dict(initial, maximized=True, canvas_width=1097, canvas_height=581)
        events.records = [initial, previous]
        pending = iter([dict(previous, monotonic_ns='40'),
                        dict(previous, monotonic_ns='41', maximized=False),
                        dict(initial, monotonic_ns='42')])
        events.next.side_effect = lambda deadline: events.records.append(next(pending))
        with patch.object(corpus.time, 'sleep'), patch.object(corpus.time, 'monotonic_ns', return_value=42), \
                patch.object(corpus.select, 'select', return_value=([], [], [])) as quiet:
            corpus.settle(process, events, 'action', receipt={'before_monotonic_ns': 39},
                          maximized=False, restored_size=[100, 80])
        self.assertEqual(events.records[-1]['monotonic_ns'], '42')
        quiet.assert_called_once_with([process.stdout], [], [], .5)


class CorpusCampaign(unittest.TestCase):
    """Binding tests use a stub raw auditor; pixel audits are tested separately."""
    def setUp(self):
        from test_campaign import CalibrationCampaign
        CalibrationCampaign.setUp(self)
        self.fail_plasma=False
        self.context['uid']=1001
        self.setup['files'][str(self.layout.helper.parent/'vela-pattern')]='fixture'
        self.context.update(launcher_files=self.setup['files'], input_policy='fixture')
        self.input_policy = 'fixture'
        self.inventory=inventory(False)
        self.session_uid = '1001'
        patch('vela_bench.platform_workloads.require_window_instruments').start()
        self.tamper=False
        patch('vela_bench.corpus.describe_inventory',side_effect=lambda *args:copy.deepcopy(self.inventory)).start()
        patch('vela_bench.campaign.audit_pilot',return_value={'status':'passed','checks':{'restored':True}}).start()
        from vela_bench.archive import read_json
        patch('vela_bench.workloads.audit_measurements',side_effect=lambda directory,target,*args:read_json(directory/f'{target}-measurements.json')).start()

    def fake_begin(self,host,targets,**options):
        from test_campaign import CalibrationCampaign
        from vela_bench.archive import atomic_json,read_json
        from vela_bench.campaign import block_request
        from vela_bench.platform_workloads import VERSION,SPEC
        CalibrationCampaign.fake_begin(self,host,targets,**options)
        directory=self.layout.base/'pilots'/options['run_id']
        target=targets[0]
        request=block_request(self.layout,options['campaign_run_id'],options['campaign_block_id'],target)
        state=read_json(directory/'state.json')
        state['campaign_block']=request
        state.update(launcher_files=self.setup['files'], plan={'targets': {target: {}}, 'input_policy': self.input_policy})
        atomic_json(directory/'state.json',state)
        atomic_json(directory/'block-workload.json',dict(request,status='passed'))
        atomic_json(directory/f'{target}-session.json', {'session': {'User': self.session_uid}})
        data={'schema':1,'method':VERSION,'spec':SPEC,'phase':'scaling','status':'passed','family_complete':False,
              'scenarios':{'corpus-fixture':{'image_file':'fixture.png','crop_file':'fixture-crop.png',
                  'metrics':{'span_error_pixels':1.,'offscreen_pixels':0}}},'corpus_inventory':request['corpus_inventory'],'corpus_uid':1001,'corpus_availability':{}}
        if self.tamper:
            data['corpus_inventory']={}
        atomic_json(directory/f'{target}-measurements.json',data)
        return 0

    def run_campaign(self,**options):
        from test_measurements import MeasurementCampaign
        return MeasurementCampaign.run_campaign(self,**dict(phases=['scaling'],**options))

    def test_scaling_alone_checks_calibration_instruments_before_takeover(self):
        screen_dump = str(self.layout.helper.parent / 'vela-screen-dump')
        with patch.dict(self.setup['files']):
            del self.setup['files'][screen_dump]
            with self.assertRaisesRegex(BenchError, 'P0 instruments'):
                self.run_campaign()
        with patch('vela_bench.campaign.require_uinput', side_effect=BenchError('Missing kernel input')):
            with self.assertRaisesRegex(BenchError, 'Missing kernel input'):
                self.run_campaign()
        self.begin.assert_not_called()

    def test_scaling_session_must_match_the_planned_uid_without_toolkit_clients(self):
        from vela_bench.campaign import latest
        self.session_uid = '1002'
        self.assertEqual(self.run_campaign(), 1)
        result = latest(self.layout)
        self.assertIn('planned benchmark account', result['blocks'][0]['error'])
        self.assertEqual(result['measurement_blocks_executed'], 0)

    def test_scaling_cannot_omit_the_input_policy(self):
        from vela_bench.campaign import latest
        self.input_policy = None
        self.assertEqual(self.run_campaign(), 1)
        self.assertIn('input policy', latest(self.layout)['blocks'][0]['error'])

    def test_inventory_is_frozen_in_plan_worker_receipt_and_hashed_export(self):
        from vela_bench.campaign import latest,export_campaign,read_export
        self.assertEqual(self.run_campaign(),0)
        self.assertTrue(all(call.kwargs['calibrate'] and call.kwargs['presentation_probe']
                            for call in self.begin.call_args_list))
        data=latest(self.layout)
        self.assertTrue(all(b['audit']['checks']['corpus_inventory_binding'] for b in data['blocks']))
        output=export_campaign(self.layout.path('exports'),data,self.layout)
        self.assertEqual(read_export(output),data)
        self.assertIn('Original scaling captures', (output / 'report.html').read_text())
        plan=json.loads((output/'campaign-plan.json').read_text())
        self.assertEqual(plan['context']['corpus_inventory'],self.inventory)
        self.assertFalse(data['full_suite_complete'])

    def test_valid_measurement_cannot_replace_frozen_tools(self):
        self.tamper=True
        self.assertEqual(self.run_campaign(),1)
        from vela_bench.campaign import latest
        data=latest(self.layout)
        self.assertFalse(data['blocks'][0]['audit']['checks']['corpus_inventory_binding'])

    def test_changed_corpus_prevents_resume_before_another_session(self):
        from vela_bench.campaign import latest
        self.assertEqual(self.run_campaign(),0)
        run=latest(self.layout)['run_id']
        before=list(self.calls)
        self.inventory=inventory()
        with self.assertRaises(BenchError):
            self.run_campaign(resume=run)
        self.assertEqual(self.calls,before)

if __name__=='__main__':
    unittest.main()
