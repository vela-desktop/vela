# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

import copy
import hashlib
import struct
import tempfile
from pathlib import Path
import unittest
from unittest.mock import patch
import zlib

from vela_bench import BenchError
from vela_bench.archive import atomic_json
from vela_bench.campaign import execution_selection
from vela_bench.input_isolation import PARK_COMMAND
from vela_bench.pixels import PNGRowCache, png_bytes, png_rgb, pattern_metrics
from vela_bench.platform_workloads import SPEC, VERSION, RESOURCE_CONDITIONS, scaling_metrics, audit_measurements
from vela_bench.resources import metrics, snapshot, process_stat
from vela_bench import resources, energy


def png(width,height,pixels,channels=3,filter_mode=0):
    def chunk(kind,data):return struct.pack('!I',len(data))+kind+data+struct.pack('!I',zlib.crc32(kind+data)&0xffffffff)
    stride=width*channels
    rows=bytearray()
    for y in range(height):
        original=pixels[y*stride:(y+1)*stride]
        previous=pixels[(y-1)*stride:y*stride] if y else bytes(stride)
        filtered=bytearray(original)
        for i,value in enumerate(original):
            left=original[i-channels] if i>=channels else 0
            up=previous[i]
            corner=previous[i-channels] if i>=channels else 0
            guess=left+up-corner
            ds=[abs(guess-left),abs(guess-up),abs(guess-corner)]
            adjustment=(0,left,up,(left+up)//2,(left,up,corner)[ds.index(min(ds))])[filter_mode]
            filtered[i]=(value-adjustment)&255
        rows.extend(bytes([filter_mode])+filtered)
    return b'\x89PNG\r\n\x1a\n'+chunk(b'IHDR',struct.pack('!IIBBBBB',width,height,8,2 if channels==3 else 6,0,0,0))+chunk(b'IDAT',zlib.compress(rows))+chunk(b'IEND',b'')


def pattern(width=64,height=48):
    return bytes(v for y in range(height) for x in range(width) for v in (x&255,y&255,((x>>8)&15)*16+((y>>8)&15)))


def sample(stamp=1_000_000_000,cpu=100_000,pid=22,start=42):
    return {'event':'resource-sample','uid':1001,'begin_monotonic_ns':stamp,'end_monotonic_ns':stamp+100,
        'cpu_begin_monotonic_ns':stamp+40,'cpu_end_monotonic_ns':stamp+60,'cpu_usage_usec':cpu,
        'collector_cpu_seconds':stamp/1e11,'collector_children_cpu_seconds':stamp/1e12,
        'clock_ticks_per_second':100,'vanished_during_inventory':[],
        'processes':[{'pid':pid,'start_ticks':start,'cpu_ticks':100,'pss_kib':1024,
        'name':'fixture','cgroup':'0::/user.slice/user-1001.slice/user@1001.service/app.slice/app.service','classification':'session'}]}


class Pixels(unittest.TestCase):
    def test_wide_and_portrait_patterns_detect_4096_pixel_wrap(self):
        from vela_bench.report_data import _edge_depths
        for w, h in ((5120, 32), (32, 5120)):
            with self.subTest(width=w), tempfile.TemporaryDirectory() as tmp:
                meta = dict(event='pattern', method='coordinate-pattern-v2', protocol='wayland',
                            logical_width=w, logical_height=h, buffer_width=w, buffer_height=h,
                            scale120=120, sequence=1, viewport=True)
                path = Path(tmp)/'wide.png'
                rgb = bytearray().join(i.to_bytes(3, 'little') for i in range(w*h))
                path.write_bytes(png_bytes(w, h, rgb))
                self.assertTrue(pattern_metrics(path, meta, [w, h], 1.)['pixel_equality'])
                step = 4096 if w > h else 4096*w
                index = 3*(12*w+12)
                rgb[index+3*step:index+3*step+3] = rgb[index:index+3]
                path.write_bytes(png_bytes(w, h, rgb))
                result = pattern_metrics(path, meta, [w, h], 1.)
                self.assertEqual(result['different_pixels'], 1)
                self.assertFalse(result['pixel_equality'])
                self.assertTrue(_edge_depths(result, (w, h, rgb)))
                path.write_bytes(png_bytes(w, h, pattern(w, h)))
                legacy = dict(meta, method='coordinate-pattern-v1')
                self.assertTrue(pattern_metrics(path, legacy, [w, h], 1.)['pixel_equality'])


    def test_kwin_preflight_rejects_one_wrong_pixel_outside_the_voting_grid(self):
        from plasma_integration import check_fractional_pattern
        meta = {'event': 'pattern', 'method': 'coordinate-pattern-v1', 'protocol': 'wayland',
                'viewport': True, 'logical_width': 401, 'logical_height': 301,
                'buffer_width': 501, 'buffer_height': 376, 'scale120': 150, 'sequence': 1}
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / 'pattern.png'
            pixels = bytearray(pattern(501, 376))
            path.write_bytes(png_bytes(501, 376, pixels))
            good = pattern_metrics(path, meta, [501, 376], 1.25)
            check_fractional_pattern(good)
            pixels[3 * (501 * 101 + 101)] ^= 1
            path.write_bytes(png_bytes(501, 376, pixels))
            bad = pattern_metrics(path, meta, [501, 376], 1.25)
            self.assertEqual(good['checked_pixels'], bad['checked_pixels'])
            self.assertEqual(bad['different_pixels'], 1)
            with self.assertRaises(AssertionError):
                check_fractional_pattern(bad)

    def test_larger_pattern_cannot_pass_as_a_smaller_buffer(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)/'image.png'
            path.write_bytes(png_bytes(128, 96, pattern(128, 96)))
            for width, height in ((64, 48), (64, 96), (127, 96), (128, 95)):
                meta = {'event':'pattern', 'method':'coordinate-pattern-v1', 'protocol':'wayland',
                        'viewport':True, 'logical_width':width, 'logical_height':height,
                        'buffer_width':width, 'buffer_height':height, 'scale120':120, 'sequence':1}
                with self.subTest(width=width, height=height), self.assertRaisesRegex(BenchError, 'beyond'):
                    pattern_metrics(path, meta, [128, 96], 1.)

    def test_all_png_filters_and_rgba_decode_without_resampling(self):
        with tempfile.TemporaryDirectory() as tmp:
            path=Path(tmp)/'image.png'
            for channels in (3,4):
                rgb=pattern()
                data=rgb if channels==3 else bytes(v for i in range(64*48) for v in (*rgb[i*3:i*3+3],255))
                for mode in range(5):
                    path.write_bytes(png(64,48,data,channels,mode))
                    self.assertEqual(png_rgb(path),(64,48,bytearray(rgb)))

    def test_pattern_verifies_full_expected_rectangle_not_surviving_good_crop(self):
        meta={'event':'pattern','method':'coordinate-pattern-v1','protocol':'wayland','viewport':True,
              'logical_width':64,'logical_height':48,'buffer_width':64,'buffer_height':48,'scale120':120,'sequence':1}
        with tempfile.TemporaryDirectory() as tmp:
            path=Path(tmp)/'image.png'
            pixels=bytearray(pattern())
            path.write_bytes(png(64,48,pixels))
            self.assertTrue(pattern_metrics(path,meta,[64,48],1.)['pixel_equality'])
            pixels[(20*64+30)*3]^=1
            path.write_bytes(png(64,48,pixels))
            result=pattern_metrics(path,meta,[64,48],1.)
            self.assertEqual(result['different_pixels'],1)
            self.assertFalse(result['pixel_equality'])
            with self.assertRaises(BenchError):
                pattern_metrics(path,dict(meta,buffer_width=65),[64,48],1.)
            with self.assertRaises(BenchError):
                pattern_metrics(path,meta,[32,24],1.)
            with self.assertRaises(BenchError):
                pattern_metrics(path,meta,[64,48],1.25)
            damaged=bytearray(path.read_bytes())
            damaged[-1]^=1
            path.write_bytes(damaged)
            with self.assertRaises(BenchError):
                png_rgb(path)


class ScalingState(unittest.TestCase):
    profile = {'outputs':[], 'mode':{'width':640, 'height':480}}

    def fixture(self, directory, state, *, size=None, origin=(8, 32)):
        def event(sequence, stamp, width, height, maximized):
            return {'event':'pattern', 'method':'coordinate-pattern-v2', 'protocol':'wayland',
                    'viewport':True, 'scale120':120, 'sequence':sequence, 'monotonic_ns':stamp,
                    'logical_width':width, 'logical_height':height, 'buffer_width':width,
                    'buffer_height':height, 'maximized':maximized}

        def receipt(command, stamp):
            return {'event':'injected', 'command':command, 'before_monotonic_ns':stamp,
                    'after_monotonic_ns':stamp+2}

        events = [event(1, 5, 401, 301, False)]
        if state.startswith('snap-'):
            events.append(event(2, 11, *(size or (304, 420)), False))
            actions = [receipt(state, 10)]
        else:
            events.append(event(2, 11, *(size or (624, 420)), True))
            actions = [receipt('maximize-toggle', 10)]
            if state == 'restored':
                events.append(event(3, 21, 401, 301, False))
                actions.append(receipt('maximize-toggle', 20))
        w, h = events[-1]['buffer_width'], events[-1]['buffer_height']
        x, y = origin
        pixels = bytearray(640*480*3)
        field = pattern(w, h)
        for i in range(h):
            start = ((y+i)*640+x)*3
            pixels[start:start+w*3] = field[i*w*3:(i+1)*w*3]
        data = png_bytes(640, 480, pixels)
        name = f'plasma-scale-100-{state}.png'
        (directory/name).write_bytes(data)
        return {'scale':1., 'state':state, 'image_file':name, 'image_sha256':hashlib.sha256(data).hexdigest(),
                'outputs':[], 'capture':{'event':'capture', 'index':0, 'backend':'kwin-screenshot2-v1',
                    'width':640, 'height':480, 'begin_monotonic_ns':30, 'end_monotonic_ns':31},
                'pattern':events[-1], 'pattern_events':events, 'injections':actions,
                'pointer_parking':receipt(PARK_COMMAND, 1)}

    def test_plasma_toggle_receipts_cannot_accept_top_tiling_or_vela_shortcuts(self):
        with tempfile.TemporaryDirectory() as tmp:
            directory = Path(tmp)
            for state, command in (('maximized', 'maximize'), ('restored', 'restore')):
                row = self.fixture(directory, state)
                self.assertTrue(scaling_metrics(row, directory, self.profile, 'plasma')['pixel_equality'])
                row['injections'][-1]['command'] = command
                with self.assertRaisesRegex(BenchError, 'actions were not verified'):
                    scaling_metrics(row, directory, self.profile, 'plasma')
            row = self.fixture(directory, 'maximized', size=(624, 220))
            row['pattern']['maximized'] = False
            with self.assertRaisesRegex(BenchError, 'acknowledge maximization'):
                scaling_metrics(row, directory, self.profile, 'plasma')

    def test_snap_requires_both_edges_and_full_work_area_height(self):
        with tempfile.TemporaryDirectory() as tmp:
            directory = Path(tmp)
            for state, x in (('snap-left', 8), ('snap-right', 328)):
                row = self.fixture(directory, state, origin=(x, 32))
                self.assertTrue(scaling_metrics(row, directory, self.profile, 'plasma')['pixel_equality'])
                for size, offset in (((304, 220), x), ((304, 420), (x+160)//2)):
                    row = self.fixture(directory, state, size=size, origin=(offset, 32))
                    with self.subTest(state=state, size=size), self.assertRaises(BenchError):
                        scaling_metrics(row, directory, self.profile, 'plasma')

    def test_shared_row_cache_changes_no_result_and_hides_no_altered_pixel(self):
        with tempfile.TemporaryDirectory() as tmp:
            directory = Path(tmp)
            cache = PNGRowCache()

            def check(row, rgb, filter_mode):
                data = png(640, 480, bytes(rgb), filter_mode=filter_mode)
                (directory/row['image_file']).write_bytes(data)
                row['image_sha256'] = hashlib.sha256(data).hexdigest()
                plain = scaling_metrics(row, directory, self.profile, 'plasma')
                self.assertEqual(scaling_metrics(row, directory, self.profile, 'plasma', row_cache=cache), plain)
                return plain

            row = self.fixture(directory, 'maximized')
            rgb = png_rgb(directory/row['image_file'])[2]
            for filter_mode in (2, 4):
                self.assertTrue(check(row, rgb, filter_mode)['pixel_equality'])
                # Most rows now come from the cache. One changed channel inside
                # the pattern must still count, even with a matching digest.
                altered = bytearray(rgb)
                altered[(200*640+300)*3] ^= 1
                self.assertEqual(check(row, altered, filter_mode)['different_pixels'], 1)
            self.assertGreater(cache.decode.cache_info().hits, 0)
            # The digest check precedes decoding, whatever the cache holds.
            (directory/row['image_file']).write_bytes(png(640, 480, bytes(rgb), filter_mode=2))
            with self.assertRaisesRegex(BenchError, 'capture image changed'):
                scaling_metrics(row, directory, self.profile, 'plasma', row_cache=cache)

    def test_scaling_audit_shares_one_new_row_cache_between_pattern_and_corpus(self):
        from vela_bench import platform_workloads as workloads
        names = [(scale, state) for scale in workloads.SCALES for state in workloads.STATES]
        saved = {'schema':1, 'method':VERSION, 'spec':SPEC, 'phase':'scaling', 'status':'passed', 'failures':[],
                 'family_complete':False, 'scale1_restored':True,
                 'scenarios':{f'{round(scale*100)}-{state}':{'scale':scale, 'state':state, 'metrics':{},
                     'pattern_events':[{'monotonic_ns':i}], 'capture':{'end_monotonic_ns':i}}
                     for i, (scale, state) in enumerate(names)}}
        with tempfile.TemporaryDirectory() as tmp, \
                patch.object(workloads.corpus, 'audit', return_value=[]) as corpus_audit, \
                patch.object(workloads, 'scaling_metrics', return_value={}) as pattern_audit:
            atomic_json(Path(tmp)/'vela-measurements.json', saved)
            for _ in range(2):
                audit_measurements(tmp, 'vela', self.profile, 'scaling')
        self.assertEqual(pattern_audit.call_count, 2*len(names))
        caches = [call.kwargs['row_cache'] for call in corpus_audit.call_args_list]
        self.assertTrue(all(isinstance(cache, PNGRowCache) for cache in caches))
        self.assertIsNot(caches[0], caches[1])
        for i, call in enumerate(pattern_audit.call_args_list):
            self.assertIs(call.kwargs['row_cache'], caches[i // len(names)])

    def test_restore_needs_maximized_geometry_between_ordered_actions(self):
        with tempfile.TemporaryDirectory() as tmp:
            directory = Path(tmp)
            original = self.fixture(directory, 'restored')
            for change in ('missing', 'already-maximized', 'early', 'late', 'short', 'width', 'scale',
                           'viewport', 'premature-restore', 'overlap'):
                row = copy.deepcopy(original)
                events = row['pattern_events']
                if change == 'missing':
                    events.pop(1)
                    events[-1]['sequence'] = 2
                elif change == 'already-maximized':
                    events[0]['maximized'] = True
                elif change == 'early':
                    events[1]['monotonic_ns'] = 9
                elif change == 'late':
                    events[1]['monotonic_ns'] = 20
                elif change == 'short':
                    events[1].update(logical_height=220, buffer_height=220)
                elif change == 'width':
                    events[1].update(logical_width=320, buffer_width=320)
                elif change == 'scale':
                    events[1]['scale120'] = 150
                elif change == 'viewport':
                    events[0]['viewport'] = False
                elif change == 'premature-restore':
                    events.insert(2, dict(events[-1], monotonic_ns=18))
                    events[-1]['sequence'] = 4
                else:
                    row['injections'][0]['after_monotonic_ns'] = 21
                with self.subTest(change=change), self.assertRaises(BenchError):
                    scaling_metrics(row, directory, self.profile, 'plasma')


class ResourceAccounting(unittest.TestCase):
    def test_reaped_health_probe_cpu_is_separate_and_required_in_v11(self):
        from vela_bench.platform_workloads import SPEC_V10, resource_metrics
        rows = [sample(i*1_000_000_000, 10_000*i) for i in range(31)]
        for i, row in enumerate(rows):
            row['collector_children_cpu_seconds'] = 1 + .01*i
        result = resource_metrics(rows, 1001, 'idle', '')
        self.assertAlmostEqual(result['collector_children_cpu_seconds'], .3)
        self.assertAlmostEqual(result['cpu_seconds'], .3)
        self.assertAlmostEqual(result['collector_cpu_seconds'], .3)
        for bad in (-1, float('nan'), True, None, 1):
            rows[5]['collector_children_cpu_seconds'] = bad
            with self.subTest(value=bad), self.assertRaisesRegex(BenchError, 'collector child'):
                resource_metrics(rows, 1001, 'idle', '')
        for row in rows:
            del row['collector_children_cpu_seconds']
        with self.assertRaisesRegex(BenchError, 'collector child'):
            resource_metrics(rows, 1001, 'idle', '')
        old = resource_metrics(rows, 1001, 'idle', '', method=SPEC_V10['version'])
        self.assertNotIn('collector_children_cpu_seconds', old)

    def test_cleanup_clock_follows_successful_service_stop(self):
        from vela_bench import platform_workloads as workloads
        from vela_bench.archive import read_json
        with tempfile.TemporaryDirectory() as tmp, patch.object(workloads, 'time') as clock, \
                patch.object(workloads, 'stop_instrument') as stop, patch.object(resources, 'snapshot'), \
                patch.object(energy, 'sample', return_value={'end_monotonic_ns': 10}), patch.object(workloads, 'resource_metrics'):
            directory = Path(tmp)
            for failed in (False, True):
                clock.monotonic_ns.return_value = 10
                resources.snapshot.side_effect = [sample(), sample(31_000_000_000)]

                def stop_unit(*args):
                    if failed:
                        raise BenchError('stop failed')
                    clock.monotonic_ns.return_value = 32_000_000_000

                stop.side_effect = stop_unit
                args = (None, {'uid': 1001}, directory, 'vela', None, 'idle', lambda: None, None)
                if failed:
                    with self.assertRaisesRegex(BenchError, 'stop failed'):
                        workloads.resource_condition(*args)
                else:
                    workloads.resource_condition(*args)
                source = read_json(directory / 'vela-resources-idle.json')
                self.assertEqual(source['controller_begin_monotonic_ns'], 10)
                self.assertEqual(source['controller_cleanup_end_monotonic_ns'], None if failed else 32_000_000_000)

    def test_controller_pauses_between_completed_conditions_only(self):
        from vela_bench import platform_workloads as workloads
        services = {'scope': resources.SERVICE_SCOPE, 'attributed': False, 'units': {'dbus.service': 1},
                    'begin_monotonic_ns': 0, 'end_monotonic_ns': 0}
        now = 0
        events = []

        def wait(seconds):
            nonlocal now
            events.append(seconds)
            now += seconds * 1_000_000_000

        def condition(host, record, directory, target, layout, label, *args, **kwargs):
            nonlocal now
            self.assertIs(kwargs['conditions'], sampled)
            events.append(label)
            now += 1_000_000_000
            return {}

        with tempfile.TemporaryDirectory() as tmp, patch.object(resources, 'system_inventory', return_value=services), \
                patch.object(workloads.time, 'monotonic_ns', side_effect=lambda: now), \
                patch.object(workloads.time, 'sleep', side_effect=wait), \
                patch.object(workloads, 'resource_condition', side_effect=condition):
            snapshot = {'brightness': {}, 'power_sources': {'AC': None}}
            sampled = energy.SampledConditions(snapshot)
            record = {'measurement_conditions': snapshot, 'sampled_conditions': sampled}
            result = workloads.run_workload(None, record, Path(tmp), 'vela', None, {}, 'overhead', lambda: None)
        self.assertEqual(result['status'], 'passed')
        self.assertEqual(events, [10, 'idle', 2, 'active-animation', 2, 'window-interaction',
                                  2, 'local-hash', 2, 'local-application'])
        self.assertEqual(result['condition_settling'], {
            label: {'begin_monotonic_ns': (11 + i * 3) * 1_000_000_000,
                    'end_monotonic_ns': (13 + i * 3) * 1_000_000_000}
            for i, label in enumerate(RESOURCE_CONDITIONS[1:])})

    def test_cpu_comes_from_whole_cgroup_even_when_pid_exits(self):
        rows=[sample(),sample(3_000_000_000,600_000,pid=33)]
        data=metrics(rows,1001)
        self.assertEqual(data['cpu_seconds'],.5)
        self.assertEqual(data['cpu_percent_one_logical_cpu'],25)
        self.assertEqual(data['pss_mib_median'],1)
        self.assertEqual(data['inventory_process_identities'],2)
        self.assertFalse(data['capture_enabled'])
        self.assertEqual(data['energy'],'unsupported')

    def test_rejects_counter_reset_reused_pid_duplicate_and_sampling_gap(self):
        for kind in ('reset','uid','duplicate','boundary','gap','pid-counter'):
            rows=[sample(),sample(3_000_000_000,600_000)]
            if kind=='reset':
                rows[-1]['cpu_usage_usec']=0
            if kind=='uid':
                rows[-1]['uid']=0
            if kind=='duplicate':
                rows[-1]['processes']*=2
            if kind=='boundary':
                rows[-1]['processes'][0]['cgroup']='0::/other'
            if kind=='pid-counter':
                rows[-1]['processes'][0]['cpu_ticks']=0
            if kind=='gap':
                rows[-1]['begin_monotonic_ns']=10_000_000_000
                rows[-1]['end_monotonic_ns']=10_000_000_100
            with self.subTest(kind=kind),self.assertRaises(BenchError):
                metrics(rows,1001)

    def test_real_proc_parser_handles_spaces_and_closing_parentheses(self):
        fields=['S']+['0']*19
        fields[11],fields[12],fields[19]='4','6','123'
        self.assertEqual(process_stat('22 (some ) name) '+' '.join(fields)),(10,123))

    def test_snapshot_includes_services_outside_workload_tree_and_refuses_escape(self):
        with tempfile.TemporaryDirectory() as tmp:
            root=Path(tmp)
            proc=root/'proc'
            proc.mkdir()
            cg=root/'cg/user.slice/user-1001.slice'
            cg.mkdir(parents=True)
            (cg/'cpu.stat').write_text('usage_usec 500000\n')
            for pid,uid in ((22,1001),(33,1001),(44,1000)):
                path=proc/str(pid)
                path.mkdir()
                (path/'status').write_text(f'Name:\tdaemon\nUid:\t{uid}\t{uid}\t{uid}\t{uid}\n')
                fields=['S']+['0']*19
                fields[19]=str(pid)
                (path/'stat').write_text(f'{pid} (daemon) '+' '.join(fields))
                (path/'smaps_rollup').write_text('Pss: 1024 kB\n')
                (path/'cgroup').write_text(f'0::/user.slice/user-{uid}.slice/user@{uid}.service/app.slice/daemon.service')
            data=snapshot(1001,proc=proc,cgroup=root/'cg')
            self.assertEqual({p['pid'] for p in data['processes']},{22,33})
            (proc/'33/cgroup').write_text('0::/system.slice/escaped.service')
            with self.assertRaises(BenchError):
                snapshot(1001,proc=proc,cgroup=root/'cg')


def check_animation_deadline(case):
    from vela_bench.platform_workloads import resource_animation_timeout,SPEC
    case.assertEqual(SPEC['active_animation_frames'],1800)
    case.assertEqual(resource_animation_timeout({'mode':{'refresh_mhz':30000}}),80)
    case.assertEqual(resource_animation_timeout({'mode':{'refresh_mhz':60000}}),50)
    for refresh in (0,True,10000):
        with case.subTest(refresh=refresh),case.assertRaises(BenchError):
            resource_animation_timeout({'mode':{'refresh_mhz':refresh}})


class PlatformControls(unittest.TestCase):
    def test_preflight_refuses_old_pattern_and_input_tools(self):
        from unittest.mock import Mock
        from vela_bench.host import Layout
        from vela_bench.platform_workloads import require_window_instruments
        host, layout = Mock(), Layout(Path('/fixture'))
        pattern = Mock(returncode=0, stdout='coordinate-pattern-v2\n')
        actions = Mock(stdout='maximize restore maximize-toggle point snap-left snap-right')
        host.run.side_effect = [Mock(returncode=1), pattern, actions, pattern, actions]
        with self.assertRaisesRegex(BenchError, 'vela-pattern'):
            require_window_instruments(host, layout, ['overhead'])
        with self.assertRaisesRegex(BenchError, 'vela-bench-input'):
            require_window_instruments(host, layout, ['scaling'])
        require_window_instruments(host, layout, ['overhead'])

    def test_scaling_cleanup_still_releases_input_and_restores_scale_after_stop_failure(self):
        from unittest.mock import Mock, call
        from vela_bench import platform_workloads as work
        from vela_bench.host import Layout
        host = Mock()
        keyboard = host.spawn.return_value
        profile = {"outputs": [{"enabled": True, "scale": 1.0}]}
        record = {"uid": 1001, "gid": 1001}
        result = {}
        with tempfile.TemporaryDirectory() as tmp, patch.object(work, "Lines") as lines, \
                patch.object(work, "stop_process") as stop, patch.object(work, "apply_outputs") as restore, \
                patch.object(work, "stop_instrument", side_effect=BenchError("stop failed")):
            lines.return_value.next.side_effect = KeyboardInterrupt
            layout = Layout(Path(tmp))
            with self.assertRaisesRegex(BenchError, "stop failed"):
                work.run_scaling(host, record, Path(tmp), "vela", layout, profile, self.fail, None, result)
            self.assertIn(call(keyboard), stop.call_args_list)
            restore.assert_called_once_with(host, record, layout, "vela", profile["outputs"])
            self.assertTrue(result["scale1_restored"])

    def test_animation_deadline_covers_1800_frames_at_30_hz_without_shortening_work(self):
        check_animation_deadline(self)

    def test_pattern_cannot_pass_when_exclusions_remove_all_pixels(self):
        from vela_bench.pixels import png_bytes
        meta={'event':'pattern','method':'coordinate-pattern-v1','protocol':'wayland','viewport':True,
              'logical_width':16,'logical_height':16,'buffer_width':16,'buffer_height':16,'scale120':120,'sequence':1}
        with tempfile.TemporaryDirectory() as temporary:
            path=Path(temporary)/'image.png'
            path.write_bytes(png_bytes(16,16,pattern(16,16)))
            with self.assertRaisesRegex(BenchError,'pixels'):
                pattern_metrics(path,meta,[16,16],1.)

    def test_resource_classification_must_match_the_cgroup(self):
        rows=[sample(),sample(2_000_000_000,200_000)]
        resources.metrics(rows,1001)
        rows[0]['processes'][0]['classification']='benchmark-workload'
        with self.assertRaisesRegex(BenchError,'classification'):
            resources.metrics(rows,1001)



class P4Planning(unittest.TestCase):
    def test_phases_have_fixed_specs_and_fast_only_changes_repetitions(self):
        plans=[execution_selection({'targets':{'vela':{},'plasma':{}}},['vela','plasma'],case='calibrate',
            fast=fast,seed=0,phases=['scaling','overhead'],exercise=False) for fast in (True,False)]
        self.assertEqual([len(p['blocks']) for p in plans],[4,12])
        for plan in plans:
            self.assertTrue(all(b['measurement_spec']==SPEC and b['workload']==VERSION for b in plan['blocks']))
            self.assertTrue(all('capture' not in b['requirements'] for b in plan['blocks'] if b['phase']=='overhead'))

    def test_mixed_p2_p4_schedule_keeps_distinct_immutable_workloads(self):
        plan=execution_selection({'targets':{'vela':{}}},['vela'],case='calibrate',fast=True,seed=0,
            phases=['motion','overhead'],exercise=False)
        self.assertEqual([b['workload'] for b in plan['blocks']],['p2-neutral-client-v5',VERSION])


def restore_v10_evidence(source, target, saved):
    """Recreate the v1 pattern stream and the original controller-only counters."""
    from vela_bench.archive import read_json
    work = source / f'{target}-resources-window-interaction.work.jsonl'
    work.write_text(work.read_text().replace('coordinate-pattern-v2', 'coordinate-pattern-v1'))
    for label, scenario in saved['scenarios'].items():
        path = source / f'{target}-resources-{label}.json'
        data = read_json(path)
        for sample in data['samples']:
            del sample['collector_children_cpu_seconds']
        atomic_json(path, data)
        del scenario['resources']['collector_children_cpu_seconds'], scenario['resources']['collector_children_scope']


def remove_worker_timing(source, target, saved):
    """Recreate the active window records before P4 v8."""
    from vela_bench.archive import read_json
    for label in RESOURCE_CONDITIONS[1:]:
        path = source / f'{target}-resources-{label}.json'
        data = read_json(path)
        del data['worker_completion_monotonic_ns']
        atomic_json(path, data)
        metrics = saved['scenarios'][label]['resources']
        for key in ('work_end_to_cpu_sample_ms', 'worker_end_to_inventory_ms', 'workload_samples_during_run'):
            del metrics[key]


class ResourceCampaign(unittest.TestCase):
    def setUp(self):
        import test_measurements
        test_measurements.MeasurementCampaign.setUp(self)
        self.context["uid"] = self.setup["uid"]
        patch('vela_bench.platform_workloads.require_window_instruments').start()
        self.input_check=patch('vela_bench.campaign.require_uinput').start()
        self.qt_check=patch('vela_bench.platform_workloads.require_local_application').start()
        self.qt_check.return_value = {'toolkit_version': '6.10', 'font_sha256': 'c' * 64}
        self.context.update(launcher_files=self.setup['files'], input_policy='fixture')
        self.setup['files'][str(self.layout.probe)]='fixture-probe-hash'
        for name in ('vela-pattern','vela-bench-input'):
            self.setup['files'][str(self.layout.helper.parent/name)]='fixture-instrument-hash'

    def fake_begin(self,host,targets,**options):
        import json
        from test_campaign import CalibrationCampaign
        from test_diagnostics import stream
        from vela_bench.campaign import block_request
        from vela_bench.archive import read_json
        from vela_bench.platform_workloads import resource_metrics
        self.options.append(options)
        CalibrationCampaign.fake_begin(self,host,targets,**options)
        source=self.layout.base/'pilots'/options['run_id']
        target=targets[0]
        request=block_request(self.layout,options['campaign_run_id'],options['campaign_block_id'],target)
        state=read_json(source/'state.json')
        state['campaign_block']=request
        state.update(launcher_files=self.setup['files'], plan={'targets': {target: {}}, 'input_policy': 'fixture'})
        atomic_json(source/'state.json',state)
        services={'scope':resources.SERVICE_SCOPE,'attributed':False,'units':{'dbus.service':1},
                  'begin_monotonic_ns':0,'end_monotonic_ns':0}
        atomic_json(source/f'{target}-resources-system.json',services)
        scenarios={}
        intervals={}
        for index,label in enumerate(RESOURCE_CONDITIONS):
            offset=index*50_000_000_000
            if index:
                intervals[label]={'begin_monotonic_ns':offset+8_000_000_000,
                                  'end_monotonic_ns':offset+10_000_000_000}
            if label == 'idle':
                # One second between each previous energy read and the next snapshot.
                rows = [sample(11_000_000_000+i*1_000_000_100,100_000+i*10_000) for i in range(31)]
            else:
                rows=[sample((i+11)*1_000_000_000+offset,100_000+i*10_000) for i in range(34)]
            raw=''
            if label=='active-animation':
                work=stream(frames=1800)
                for row in work:
                    for key in ('monotonic_ns','received_monotonic_ns','presentation_ns','commit_clock_ns'):
                        if key in row:
                            row[key]+=12_000_000_000+offset
                raw=''.join(json.dumps(r)+'\n' for r in work)
            if label=='local-hash':
                raw=json.dumps({'event':'local-work-complete','method':'fixed-sha256-corpus-v1',
                'chunks':resources.HASH_CHUNKS,'bytes':len(resources.HASH_DATA)*resources.HASH_CHUNKS,
                'digest':hashlib.sha256(resources.HASH_DATA).hexdigest(),
                'begin_monotonic_ns':12_000_000_000+offset,'end_monotonic_ns':16_000_000_000+offset})
            if label=='window-interaction':
                from test_interactions import transcript
                raw=json.dumps(transcript(target,state['conditions_snapshot']['profile'],12_000_000_000+offset))
            if label=='local-application':
                from test_p4_resources import application
                raw=''.join(json.dumps(event)+'\n' for event in application(12_000_000_000+offset))
            if raw:
                from test_p4_resources import workload_sample
                for row in rows[1:] if label == 'window-interaction' else rows[1:-1]:
                    workload_sample(row)
            energy_samples = []
            completion = offset + 43_500_000_000 if raw else None
            for row in rows:
                with patch('time.monotonic_ns', return_value=row['end_monotonic_ns']):
                    energy_samples.append(energy.sample(sysroot=source))
            atomic_json(source/f'{target}-resources-{label}.json',{'uid':1001,'samples':rows,'energy_samples':energy_samples,
                'controller_begin_monotonic_ns':offset+10_000_000_000,
                'controller_cleanup_end_monotonic_ns':offset+45_000_000_000,
                **({'worker_completion_monotonic_ns':completion} if raw else {}),
                **({'interaction_input_cleanup':'passed'} if label=='window-interaction' else {})})
            if raw:
                (source/f'{target}-resources-{label}.work.jsonl').write_text(raw)
            scenarios[label]={'resources':resource_metrics(rows,1001,label,raw,target=target,
                profile=state['conditions_snapshot']['profile'],energy_samples=energy_samples,completion=completion)}
        atomic_json(source/f'{target}-session.json',{'session':{'User':'1001'}})
        atomic_json(source/f'{target}-measurements.json',{'schema':1,'method':VERSION,'phase':'overhead','spec':SPEC,
            'settling_begin_monotonic_ns':0,'settling_end_monotonic_ns':10_000_000_000,
            'shared_system_services':services,'condition_settling':intervals,
            'status':'passed','scenarios':scenarios,'failures':[],'family_complete':False})
        atomic_json(source/'block-workload.json',dict(request,status='passed'))
        return 0

    def test_executor_disables_calibration_and_capture_then_exports_and_reaudits_resources(self):
        import test_measurements
        from vela_bench.campaign import latest,export_campaign,read_export
        result=test_measurements.MeasurementCampaign.run_campaign(self,phases=['overhead'])
        self.assertEqual(result,0)
        self.assertTrue(all(opt['calibrate'] is False and opt['presentation_probe'] is False for opt in self.options))
        data=latest(self.layout)
        self.assertEqual(data['families']['overhead'],'partial-session-resources')
        output=export_campaign(self.layout.path('exports'),data,self.layout)
        self.assertEqual(read_export(output),data)
        text = (output / 'report.html').read_text()
        self.assertNotIn('Original scaling captures', text)
        self.assertIn('Resource measurements keep capture off', text)
        self.assertFalse(data['full_suite_complete'])
        self.assertIn('window-interaction',data['blocks'][0]['audit']['measurements']['scenarios'])
        self.assertIn('local-application',data['blocks'][0]['audit']['measurements']['scenarios'])
        self.assertEqual(self.qt_check.call_count, len(self.options) + 1)
        self.assertEqual(data['plan']['context']['local_application'], self.qt_check.return_value)
        first=next(output.glob('overhead-*/vela-resources-idle.json'))
        first.write_text('{}')
        with self.assertRaises(BenchError):
            read_export(output)

    def test_qt_drift_stops_the_next_block_before_takeover(self):
        import test_measurements
        from vela_bench.campaign import latest
        original = self.qt_check.return_value
        self.qt_check.side_effect = [original, original, dict(original, toolkit_version='6.11')]
        self.assertEqual(test_measurements.MeasurementCampaign.run_campaign(self, phases=['overhead'], fast=False), 1)
        self.assertEqual(len(self.options), 1)
        blocks = latest(self.layout)['blocks']
        self.assertEqual(blocks[0]['status'], 'complete')
        self.assertIn('environment changed', blocks[1]['error'])

    def test_consistent_work_with_a_different_font_fails_campaign_audit(self):
        import test_measurements
        from vela_bench.campaign import latest
        self.qt_check.return_value['font_sha256'] = 'd' * 64
        self.assertEqual(test_measurements.MeasurementCampaign.run_campaign(self, phases=['overhead']), 1)
        result = latest(self.layout)
        self.assertIn('planned local application', result['blocks'][0]['error'])
        self.assertEqual(result['measurement_blocks_executed'], 0)

    def test_consistent_samples_from_a_different_login_cannot_pass(self):
        import test_measurements
        from vela_bench.campaign import latest
        self.context['uid'] = 1002
        self.assertEqual(test_measurements.MeasurementCampaign.run_campaign(self, phases=['overhead']), 1)
        result = latest(self.layout)
        self.assertIn('planned benchmark account', result['blocks'][0]['error'])
        self.assertEqual(result['measurement_blocks_executed'], 0)

    def test_resource_export_cannot_drop_checkpoint_to_change_account(self):
        import test_measurements
        from vela_bench.archive import read_json
        from vela_bench.campaign import latest, export_campaign, read_export
        from vela_bench.discovery import file_hash
        self.assertEqual(test_measurements.MeasurementCampaign.run_campaign(self, phases=['overhead']), 0)
        data = latest(self.layout)
        directory = export_campaign(self.layout.path('exports'), data, self.layout)
        manifest = read_json(directory / 'manifest.json')
        del data['revision'], manifest['files']['campaign-manifest.json']
        data['plan']['context']['uid'] = 1002
        atomic_json(directory / 'summary.json', data)
        manifest['files']['summary.json'] = file_hash(directory / 'summary.json')
        atomic_json(directory / 'manifest.json', manifest)
        with self.assertRaisesRegex(BenchError, 'checkpoint'):
            read_export(directory)

    def test_raw_resource_audit_rejects_foreign_uid_overlap_and_counter_reset(self):
        import test_measurements
        from vela_bench.campaign import latest
        from vela_bench.archive import read_json
        self.assertEqual(test_measurements.MeasurementCampaign.run_campaign(self,phases=['overhead']),0)
        data=latest(self.layout)
        block=data['blocks'][0]
        source=self.layout.base/'pilots'/block['pilot_run_id']
        target=block['target']
        path=source/f'{target}-resources-active-animation.json'
        original=read_json(path)
        for case in ('uid','overlap','reset','transport','energy-missing','energy-short','energy-outside',
                     'early-start','late-start','early-cleanup','late-cleanup','missing-cleanup',
                     'early-completion','late-completion','missing-completion','invalid-completion'):
            broken=copy.deepcopy(original)
            if case=='uid':
                broken['uid']=1002
            if case=='overlap':
                broken['samples'][0]['begin_monotonic_ns']=1
            if case=='reset':
                broken['samples'][-1]['cpu_usage_usec']=0
            if case=='transport':
                broken['controller_transport']={'pid':22,'start_ticks':42,'initial_cpu_ticks':0,
                'parent_pid':99,'cgroup':'0::/system.slice/vela-benchmark-pilot.service','command':['/usr/bin/systemd-run']}
            if case=='energy-missing':
                del broken['energy_samples']
            if case=='energy-short':
                broken['energy_samples'].pop()
            if case=='energy-outside':
                broken['energy_samples'][0]['begin_monotonic_ns']=0
            if case=='early-start':
                broken['controller_begin_monotonic_ns']-=1
            if case=='late-start':
                broken['controller_begin_monotonic_ns']=broken['samples'][0]['begin_monotonic_ns']+1
            if case=='early-cleanup':
                broken['controller_cleanup_end_monotonic_ns']=broken['energy_samples'][-1]['end_monotonic_ns']-1
            if case=='late-cleanup':
                broken['controller_cleanup_end_monotonic_ns']=108_000_000_001
            if case=='missing-cleanup':
                del broken['controller_cleanup_end_monotonic_ns']
            if case=='early-completion':
                broken['worker_completion_monotonic_ns']=broken['samples'][-2]['begin_monotonic_ns']
            if case=='late-completion':
                broken['worker_completion_monotonic_ns']=broken['samples'][-1]['begin_monotonic_ns']+1
            if case=='missing-completion':
                del broken['worker_completion_monotonic_ns']
            if case=='invalid-completion':
                broken['worker_completion_monotonic_ns']=True
            atomic_json(path,broken)
            with self.subTest(case=case),self.assertRaises(BenchError):
                audit_measurements(source,target,block['profile'],'overhead')
        atomic_json(path,original)

    def test_overhead_replay_rejects_unscoped_battery_transition_between_windows(self):
        import test_measurements
        from vela_bench.archive import read_json
        from vela_bench.campaign import latest
        self.assertEqual(test_measurements.MeasurementCampaign.run_campaign(self, phases=['overhead']), 0)
        block = latest(self.layout)['blocks'][0]
        source = self.layout.base / 'pilots' / block['pilot_run_id']
        target = block['target']
        state = read_json(source/'state.json')
        state['conditions_snapshot']['power_sources'] = {}
        atomic_json(source/'state.json', state)
        # A missing first inventory already rules out joules in each window.
        # Later valid readings must still protect the resource comparison.
        for label, status in (('idle', 'Charging'), ('active-animation', 'Discharging')):
            path = source/f'{target}-resources-{label}.json'
            raw = read_json(path)
            raw['energy_samples'][9]['power_supply'] = {'devices': {'BAT0': {'type': 'Battery', 'status': status}}}
            atomic_json(path, raw)
        with self.assertRaisesRegex(BenchError, 'changed discharge state'):
            audit_measurements(source, target, block['profile'], 'overhead')

    def test_overhead_replay_links_intermittent_wireless_readings_across_windows(self):
        import test_measurements
        from vela_bench.archive import read_json
        from vela_bench.campaign import audit_block, latest
        self.assertEqual(test_measurements.MeasurementCampaign.run_campaign(self, phases=['overhead']), 0)
        data = latest(self.layout)
        block = data['blocks'][0]
        source = self.layout.base / 'pilots' / block['pilot_run_id']
        target = block['target']
        state = read_json(source/'state.json')
        state['conditions_snapshot'].update(source='declared-wayland-greeter', power_sources={'pad': None})
        state['suite_identity'] = {}
        atomic_json(source/'state.json', state)
        for suffix in ('conditions', 'conditions-before', 'conditions-after'):
            atomic_json(source/f'{target}-{suffix}.json', {'power_sources': {'pad': None}})

        def write_source(label, online):
            path = source/f'{target}-resources-{label}.json'
            raw = read_json(path)
            raw['energy_samples'][9]['power_supply'] = {
                'devices': {'pad': {'type': 'Wireless', 'scope': 'System', 'online': online}}}
            atomic_json(path, raw)

        write_source('idle', 1)
        write_source('active-animation', None)
        applied = {'status': 'passed', 'observed_power_sources': {'pad': None}}
        with patch('vela_bench.campaign.audit_pilot', return_value=applied):
            audit = audit_block(source, block, data['plan'], state)
            self.assertEqual(audit['observed_power_sources'], {'pad': '1'})
        for suffix in ('conditions', 'conditions-before', 'conditions-after'):
            path = source/f'{target}-{suffix}.json'
            atomic_json(path, {'power_sources': {'pad': '0'}})
            with self.subTest(suffix=suffix), self.assertRaisesRegex(BenchError, 'Power source changed'):
                audit_measurements(source, target, block['profile'], 'overhead')
            atomic_json(path, {'power_sources': {'pad': None}})
        write_source('local-application', 0)
        with self.assertRaisesRegex(BenchError, 'Power source changed'):
            audit_measurements(source, target, block['profile'], 'overhead')

    def test_overhead_replay_checks_profile_against_interior_samples_and_animation_feedback(self):
        import json
        import test_measurements
        from vela_bench.archive import read_json
        from vela_bench.campaign import latest
        self.assertEqual(test_measurements.MeasurementCampaign.run_campaign(self, phases=['overhead']), 0)
        block = latest(self.layout)['blocks'][0]
        source = self.layout.base / 'pilots' / block['pilot_run_id']
        target = block['target']
        state = read_json(source/'state.json')
        state['conditions_snapshot']['power_sources'] = {'AC': '0'}
        atomic_json(source/'state.json', state)
        idle = source/f'{target}-resources-idle.json'
        original = read_json(idle)
        for kind in ('Mains', 'USB_PD_DRP', 'Wireless'):
            broken = copy.deepcopy(original)
            for index, online in enumerate((0, 1, 0), start=8):
                broken['energy_samples'][index]['power_supply'] = {
                    'devices': {'AC': {'type': kind, 'scope': 'System', 'online': online}}}
            atomic_json(idle, broken)
            with self.subTest(kind=kind), self.assertRaisesRegex(BenchError, 'Power source changed'):
                audit_measurements(source, target, block['profile'], 'overhead')
        atomic_json(idle, original)
        state['conditions_snapshot']['power_sources'] = {}
        atomic_json(source/'state.json', state)
        log = source/f'{target}-resources-active-animation.work.jsonl'
        events = [json.loads(line) for line in log.read_text().splitlines()]
        next(row for row in events if row['event'] == 'presented')['refresh_ns'] = 8_333_333
        log.write_text(''.join(json.dumps(row)+'\n' for row in events))
        with self.assertRaisesRegex(BenchError, 'refresh'):
            audit_measurements(source, target, block['profile'], 'overhead')

    def test_every_pause_is_required_since_v7(self):
        import test_measurements
        from vela_bench.archive import read_json
        from vela_bench.campaign import latest
        from vela_bench.platform_workloads import SPEC_V3, SPEC_V4, SPEC_V5, SPEC_V6, SPEC_V7, SPEC_V8, SPEC_V9, SPEC_V10
        self.assertEqual(test_measurements.MeasurementCampaign.run_campaign(self,phases=['overhead']),0)
        block = latest(self.layout)['blocks'][0]
        source = self.layout.base / 'pilots' / block['pilot_run_id']
        target = block['target']
        path = source / f'{target}-measurements.json'
        original = read_json(path)
        for label in RESOURCE_CONDITIONS[1:]:
            for case in ('missing', 'short', 'invalid'):
                broken = copy.deepcopy(original)
                intervals = broken['condition_settling']
                if case == 'missing':
                    del intervals[label]
                elif case == 'short':
                    intervals[label]['end_monotonic_ns'] -= 1
                else:
                    intervals[label]['begin_monotonic_ns'] = False
                atomic_json(path, broken)
                with self.subTest(case=case, label=label), self.assertRaisesRegex(BenchError, 'settling'):
                    audit_measurements(source, target, block['profile'], 'overhead')
        restore_v10_evidence(source, target, original)
        # Older archives did not bind interior power readings to the
        # greeter snapshot. Keep their original evidence requirements.
        idle = source / f'{target}-resources-idle.json'
        raw = read_json(idle)
        raw['energy_samples'][9]['power_supply'] = {
            'devices': {'AC': {'type': 'Wireless', 'scope': 'System', 'online': 1}}}
        atomic_json(idle, raw)
        for spec in (SPEC_V10, SPEC_V9, SPEC_V8):
            archived = dict(original, method=spec['version'], spec=spec)
            atomic_json(path, archived)
            self.assertEqual(audit_measurements(source, target, block['profile'], 'overhead'), archived)
        remove_worker_timing(source, target, original)
        archived = dict(original, method=SPEC_V7['version'], spec=SPEC_V7)
        atomic_json(path, archived)
        self.assertEqual(audit_measurements(source, target, block['profile'], 'overhead'), archived)
        del original['condition_settling'], original['scenarios']['local-application']
        for label, scenario in original['scenarios'].items():
            raw_path = source / f'{target}-resources-{label}.json'
            raw = read_json(raw_path)
            del raw['energy_samples'], raw['controller_cleanup_end_monotonic_ns']
            atomic_json(raw_path, raw)
            scenario['resources']['energy'] = 'unsupported'
        for spec in (SPEC_V6, SPEC_V5, SPEC_V4, SPEC_V3):
            if spec == SPEC_V3:
                del original['scenarios']['window-interaction']
            archived = dict(original, method=spec['version'], spec=spec)
            atomic_json(path, archived)
            with self.subTest(version=spec['version']):
                self.assertEqual(audit_measurements(source, target, block['profile'], 'overhead'), archived)

    def test_private_slice_reopens_with_another_uid_and_cannot_pass_production_audit(self):
        import test_measurements
        import private_resources
        from test_p4_resources import SLICE, UNIT
        from vela_bench.archive import read_json
        from vela_bench.campaign import latest
        from vela_bench.platform_workloads import resource_metrics
        self.assertEqual(test_measurements.MeasurementCampaign.run_campaign(self,phases=['overhead']),0)
        block=latest(self.layout)['blocks'][0]
        source=self.layout.base/'pilots'/block['pilot_run_id']
        target=block['target']
        path=source/f'{target}-measurements.json'
        saved=read_json(path)
        saved.update(private_slice=SLICE, physical_acceptance=False)
        group=resources.accounting_cgroup(1001, SLICE)
        controller={'controller_pid': 499, 'controller_no_new_privileges': True}
        desktop={name: {'pid': i+500, 'start_ticks': 10+i, 'cgroup': group+'/controller.scope',
                        'no_new_privileges': True}
                 for i,name in enumerate(resources.PRIVATE_DESKTOP[target])}
        for label in RESOURCE_CONDITIONS:
            samples=source/f'{target}-resources-{label}.json'
            evidence=read_json(samples)
            for reading in evidence['energy_samples']:
                reading['private'] = True
                for key in energy.GROUPS:
                    del reading[key]
            for index,row in enumerate(evidence['samples']):
                row['private_slice']=SLICE
                workload=row['processes'][0]['classification']=='benchmark-workload'
                row['processes'][0].update(cgroup=group+'/'+(UNIT if workload else 'controller.scope'),
                    classification='benchmark-workload' if workload else 'session')
                row['processes'].extend(dict(identity, name=name[:15], executable=name, pss_kib=100,
                    cpu_ticks=100, classification='session') for name,identity in desktop.items())
                row['processes'].append(dict(pid=499, start_ticks=9, cgroup=group+'/controller.scope',
                    no_new_privileges=True, name='python3', executable='python3', pss_kib=100,
                    cpu_ticks=100, classification='session'))
            atomic_json(samples,evidence)
            work='' if label=='idle' else (source/f'{target}-resources-{label}.work.jsonl').read_text()
            saved['scenarios'][label]['resources']=resource_metrics(evidence['samples'],1001,label,work,
                    target=target,profile=block['profile'],private_slice=SLICE,energy_samples=evidence['energy_samples'],
                    completion=evidence.get('worker_completion_monotonic_ns'))
        atomic_json(path,saved)
        atomic_json(source/f'{target}-session.json',{'session':{'User':'1001'},**controller,
                    'private_slice':SLICE,'desktop_processes':desktop,'physical_acceptance':False})
        scope={'scope':'private-user-slice-including-controller','target':target,'uid':1001,**controller,
               'phase':'overhead','profile':block['profile'],'private_slice':SLICE,'physical_acceptance':False,
               'performance_comparison_available':False,'reserved_uid_isolation':False,'kernel_uinput_qualified':False,
               'input':'fixture','capture_enabled':False,'real_user_manager':True,'status':'passed',
               'conditions':list(RESOURCE_CONDITIONS),'desktop_processes':desktop,'offline_resource_audit':True}
        atomic_json(source/'development-scope.json',scope)
        with patch('os.getuid', return_value=2002):
            self.assertEqual(private_resources.audit(source),saved)
        with self.assertRaisesRegex(BenchError,'separate slice audit'):
            audit_measurements(source,target,block['profile'],'overhead')
        source_path = source/f'{target}-resources-idle.json'
        evidence = read_json(source_path)
        for index in (1, -1):
            process = evidence['samples'][7]['processes'][index]
            process['no_new_privileges'] = False
            atomic_json(source_path,evidence)
            with self.subTest(index=index), self.assertRaisesRegex(BenchError, 'NoNewPrivileges'):
                private_resources.audit(source)
            process['no_new_privileges'] = True
        evidence['samples'][7]['processes'][1]['start_ticks'] += 1
        atomic_json(source_path,evidence)
        with self.assertRaisesRegex(BenchError,'Private desktop identity'):
            private_resources.audit(source)
        scope['physical_acceptance']=True
        atomic_json(source/'development-scope.json',scope)
        with self.assertRaisesRegex(BenchError,'Invalid private resource scope'):
            private_resources.audit(source)

    def test_missing_native_instruments_fail_before_starting_any_worker(self):
        import test_measurements
        self.setup['files'].clear()
        with self.assertRaisesRegex(BenchError,'probe before takeover'):
            test_measurements.MeasurementCampaign.run_campaign(self,phases=['overhead'])
        with self.assertRaisesRegex(BenchError,'vela-pattern'):
            test_measurements.MeasurementCampaign.run_campaign(self,phases=['scaling'])
        self.assertEqual(self.options,[])

    def test_missing_window_instruments_are_refused_before_resource_takeover(self):
        import test_measurements
        original=dict(self.setup['files'])
        for name in ('vela-pattern','vela-bench-input'):
            self.setup['files']=dict(original)
            del self.setup['files'][str(self.layout.helper.parent/name)]
            with self.subTest(name=name),self.assertRaisesRegex(BenchError,name):
                test_measurements.MeasurementCampaign.run_campaign(self,phases=['overhead'])
        self.assertEqual(self.options,[])

    def test_missing_kernel_input_is_refused_before_starting_resource_workers(self):
        import test_measurements
        self.input_check.side_effect=BenchError('Missing kernel uinput device')
        with self.assertRaisesRegex(BenchError,'Missing kernel uinput'):
            test_measurements.MeasurementCampaign.run_campaign(self,phases=['overhead'])
        self.assertEqual(self.options,[])

    def test_missing_local_app_is_refused_before_starting_resource_workers(self):
        import test_measurements
        self.qt_check.side_effect=BenchError('Missing fixed Qt workload')
        with self.assertRaisesRegex(BenchError,'Missing fixed Qt'):
            test_measurements.MeasurementCampaign.run_campaign(self,phases=['overhead'])
        self.assertEqual(self.options,[])

    def test_window_cleanup_and_native_action_transcript_are_reaudited(self):
        import json
        import test_measurements
        from vela_bench.campaign import latest
        from vela_bench.archive import read_json
        test_measurements.MeasurementCampaign.run_campaign(self,phases=['overhead'])
        block=latest(self.layout)['blocks'][0]
        target=block['target']
        source=self.layout.base/'pilots'/block['pilot_run_id']
        path=source/f'{target}-resources-window-interaction.json'
        original=read_json(path)
        changed=copy.deepcopy(original)
        changed['interaction_input_cleanup']='failed'
        atomic_json(path,changed)
        with self.assertRaisesRegex(BenchError,'input cleanup'):
            audit_measurements(source,target,block['profile'],'overhead')
        atomic_json(path,original)
        transcript_path=source/f'{target}-resources-window-interaction.work.jsonl'
        changed=json.loads(transcript_path.read_text())
        changed['actions'].pop()
        transcript_path.write_text(json.dumps(changed))
        with self.assertRaisesRegex(BenchError,'fixed action count'):
            audit_measurements(source,target,block['profile'],'overhead')

    def test_v3_raw_resource_archive_remains_auditable_without_new_condition(self):
        import test_measurements
        from vela_bench.campaign import latest,audit_block,export_campaign
        from vela_bench.archive import read_json
        from vela_bench.platform_workloads import SPEC_V3,SPEC_V4,SPEC_V5,SPEC_V6
        test_measurements.MeasurementCampaign.run_campaign(self,phases=['overhead'])
        data=latest(self.layout)
        block=data['blocks'][0]
        target=block['target']
        source=self.layout.base/'pilots'/block['pilot_run_id']
        path=source/f'{target}-measurements.json'
        saved=read_json(path)
        restore_v10_evidence(source, target, saved)
        remove_worker_timing(source, target, saved)
        del saved['scenarios']['local-application']
        del saved['shared_system_services']
        for scenario in saved['scenarios'].values():
            scenario['resources']['energy']='unsupported'
        atomic_json(path,saved)
        with self.assertRaisesRegex(BenchError,'Incomplete resource matrix'):
            audit_measurements(source,target,block['profile'],'overhead')
        for spec in (SPEC_V4,SPEC_V5,SPEC_V6):
            saved.update(method=spec['version'],spec=spec)
            atomic_json(path,saved)
            with self.subTest(version=spec['version']):
                self.assertEqual(audit_measurements(source,target,block['profile'],'overhead'),saved)
        del saved['scenarios']['window-interaction']
        saved['method']=SPEC_V3['version']
        saved['spec']=SPEC_V3
        atomic_json(path,saved)
        self.assertEqual(audit_measurements(source,target,block['profile'],'overhead'),saved)
        plan=read_json(self.layout.base/'campaigns'/data['run_id']/'plan.json')
        audit=audit_block(source,block,plan,read_json(source / "state.json"))
        self.assertEqual(audit['status'],'failed')
        self.assertFalse(audit['checks']['measurement_method_binding'])
        data['blocks'][0]['audit']['measurements']=saved
        with self.assertRaisesRegex(BenchError, 'evidence changed'):
            export_campaign(self.layout.path('downgrade-export'), data, self.layout)


class ResourceLifecycle(unittest.TestCase):
    def test_helpers_require_the_reserved_user_and_keep_full_calibration_by_default(self):
        from contextlib import redirect_stderr, redirect_stdout
        from io import StringIO
        from types import SimpleNamespace
        from vela_bench import pilot
        user = SimpleNamespace(pw_uid=1001, pw_dir='/synthetic-home')
        with (patch.object(pilot.pwd, 'getpwnam', return_value=user),
              patch.object(pilot.os, 'getuid', return_value=1001),
              patch.object(pilot.os, 'geteuid', return_value=0) as effective,
              patch.object(pilot, 'check_profile_environment') as verify,
              patch.object(pilot, 'capture_worker') as capture,
              patch.object(resources, 'hash_client', return_value={}) as local_work,
              redirect_stdout(StringIO()), redirect_stderr(StringIO())):
            for args in (['_resource-workload'], ['_capture', 'vela', 'DP-1', '--one']):
                self.assertEqual(pilot.launcher_main(args), 2)
            verify.assert_not_called()
            local_work.assert_not_called()
            capture.assert_not_called()
            effective.return_value = user.pw_uid
            self.assertEqual(pilot.launcher_main(['_resource-workload']), 0)
            local_work.assert_called_once_with()
            for options, count in ((['--one'], 1), ([], pilot.CAPTURES)):
                self.assertEqual(pilot.launcher_main(['_capture', 'vela', 'DP-1', *options]), 0)
                self.assertEqual(capture.call_args.kwargs['count'], count)
            self.assertEqual(verify.call_count, 3)

    def test_resource_acceptance_checks_capture_off_without_claiming_instrument_qualification(self):
        from vela_bench.qualification import audit_pilot
        with tempfile.TemporaryDirectory() as tmp:
            root=Path(tmp)
            state={'stage':'done','result':'passed','cleanup_errors':[], 'conditions_snapshot':{},
                   'conditions_restore':{'status':'passed'},'campaign_block':{'measurement_executed':True,'block':{'phase':'overhead'}},
                   'plan':{'presentation_probe':False,'instrument_calibration':False}}
            atomic_json(root/'state.json',state)
            atomic_json(root/'vela-session.json',{'fixture_hidden_from_both_trees':True,'graphical_session_target':'active'})
            atomic_json(root/'vela-conditions.json',{'status':'passed'})
            self.assertEqual(audit_pilot(root,'vela',instruments=False)['status'],'passed')
            state['plan']['presentation_probe']=True
            atomic_json(root/'state.json',state)
            self.assertEqual(audit_pilot(root,'vela',instruments=False)['status'],'failed')
