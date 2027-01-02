# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""P2 sample budgets, raw-data rejection, GPU load evidence and independent blocks."""

import copy
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from vela_bench import BenchError
from vela_bench.archive import atomic_json
from vela_bench.campaign import execution_selection
from vela_bench.measurements import (SPEC, VERSION, aggregate, input_metrics, motion_metrics,
    producer_metrics, paired_metrics, audit_measurements, INPUT_WARMUP, INPUT_SAMPLES,
    MOTION_WARMUP, MOTION_SAMPLES)


PROFILE = {"mode": {"refresh_mhz": 60000}}


def native(rows):
    next(row for row in rows if row['event']=='probe').update(
        display_protocol='wayland', window_protocol='xdg-shell', buffer_backend='wl_shm',buffer_width=640,buffer_height=360)
    return rows


def input_rows():
    from test_calibration import samples
    rows, injections = samples(count=INPUT_WARMUP + INPUT_SAMPLES)
    return native(rows), injections


def motion_rows():
    from test_diagnostics import stream
    rows = native(stream(frames=MOTION_WARMUP + MOTION_SAMPLES))
    return ''.join(json.dumps(row)+'\n' for row in rows), rows


def gpu_rows(mode='explicit', frames=10):
    rows = [{'event':'producer', 'schema':1, 'method':'delayed-gpu-acquire-v1', 'sync':mode, 'uid':1001,
             'requested_delay_ms':150, 'acquire_evidence':'pending-after-client-flush-v1', 'contention_excluded':False, 'vendor_id':4098, 'device_id':1,
             'drm_major':226, 'drm_minor':128, 'queue_family':0, 'timestamp_valid_bits':64, 'timestamp_period_ns':1, 'buffer_width':1024, 'buffer_height':640},
            {'event':'calibrated', 'iterations':1000, 'wall_duration_ms':150, 'dispatches':50,
             'clock':'gpu-timestamps', 'gpu_duration_ms':150, 'samples':5}]
    for frame in range(1,frames+1):
        stamp=frame*150_000_000
        rows.extend([{'event':'producer-commit', 'frame':frame, 'monotonic_ns':stamp, 'fence_pending':True},
                     {'event':'gpu-complete', 'frame':frame, 'gpu_duration_ms':150.,
                      'submitted_monotonic_ns':stamp-100, 'observed_monotonic_ns':stamp+150_000_000},
                     {'event':'producer-presented','frame':frame,'received_monotonic_ns':stamp+160_000_000,'flags':1}])
    rows.append({'event':'producer-summary','complete':True,'submitted':frames,'completed':frames,'presented':frames,'discarded':0,'monotonic_ns':frames*150_000_000+200_000_000})
    return rows


class Metrics(unittest.TestCase):
    def test_commit_and_monotonic_clock_cannot_disagree_on_the_same_clock(self):
        _, rows = motion_rows()
        for row in rows:
            if 'commit_clock_ns' in row:
                row['commit_clock_ns'] = 1
        raw = ''.join(json.dumps(row)+'\n' for row in rows)
        with self.assertRaisesRegex(BenchError, 'shared clock'):
            motion_metrics(raw, rows, PROFILE)

    def test_old_probes_do_not_qualify_for_the_current_method(self):
        from vela_bench.measurements import SPEC_V4
        rows, injections = input_rows()
        next(row for row in rows if row['event'] == 'probe').pop('timed_commit')
        with self.assertRaisesRegex(BenchError, 'timed commit'):
            input_metrics(rows, injections, profile=PROFILE)
        self.assertEqual(input_metrics(rows, injections, method=SPEC_V4['version'])['actions'], 100)

    def test_physical_input_checks_refresh_even_when_timing_and_counts_match(self):
        for flags, refresh in ((0, 0), (1, 0), (0, 16_666_667), (1, 33_333_333)):
            with self.subTest(flags=flags, refresh=refresh):
                rows, injections = input_rows()
                expected = input_metrics(rows, injections, profile=PROFILE)
                next(r for r in rows if r.get('event') == 'presented' and r['frame'] == 80).update(
                    flags=flags, refresh_ns=refresh)
                with self.assertRaisesRegex(BenchError, 'fixed refresh'):
                    input_metrics(rows, injections, profile=PROFILE)
                self.assertEqual(input_metrics(rows, injections, profile=PROFILE, physical_output_required=False), expected)

    def test_acquire_duration_must_be_measured_inside_the_stimulus(self):
        from vela_bench.measurements import SPEC_V4, load_metrics
        rows = gpu_rows(frames=140)
        sample = {'input': {'window_monotonic_ns': [10**9, 12*10**9]},
                  'motion': {'window_monotonic_ns': [14*10**9, 20*10**9]}}
        self.assertTrue(load_metrics(rows, 'explicit', sample, 1001)['measurement_window_covered'])
        for job in rows:
            if job['event'] == 'gpu-complete' and job['frame'] >= 90:
                job['gpu_duration_ms'] = 45
        self.assertEqual(load_metrics(rows, 'explicit', sample, 1001,
                                      method=SPEC_V4['version'])['gpu_duration_ms']['p50'], 150)
        for check in (lambda: producer_metrics(rows, 'explicit', sample['motion']['window_monotonic_ns']),
                      lambda: load_metrics(rows, 'explicit', sample, 1001)):
            with self.assertRaisesRegex(BenchError, '50% tolerance'):
                check()

    def test_combined_contention_cannot_hide_missing_load_during_motion(self):
        from test_contention import load_rows
        from vela_bench.measurements import SPEC_V4, load_metrics
        rows = load_rows()
        sample = {'input': {'window_monotonic_ns': [10**9, 20*10**9]},
                  'motion': {'window_monotonic_ns': [21*10**9, 30*10**9]}}
        self.assertTrue(load_metrics(rows, 'cpu', sample, 1001)['window_covered'])
        for row in rows:
            if row['event'] == 'cpu-load-sample':
                i = row['sequence']
                row['cpu_time_ns'] = min(i, 42)*450_000_000 + max(i-42, 0)*5_000_000
        self.assertTrue(load_metrics(rows, 'cpu', sample, 1001, method=SPEC_V4['version'])['window_covered'])
        with self.assertRaisesRegex(BenchError, 'achieved load'):
            load_metrics(rows, 'cpu', sample, 1001)

    def test_input_warmup_is_excluded_but_all_105_actions_are_validated(self):
        rows, injections=input_rows()
        result=input_metrics(rows,injections,profile=PROFILE)
        self.assertEqual(result['actions'],100)
        self.assertEqual(result['injection_to_presentation_upper_ms']['samples'],100)
        self.assertEqual(result['client_receipt_to_presentation_ms']['p50'],4)
        self.assertFalse(result['p99_available'])
        self.assertEqual(result['window_monotonic_ns'][0],injections[5]['before_monotonic_ns'])
        broken=copy.deepcopy(rows)
        broken.remove(next(r for r in broken if r.get('event')=='input' and r['action_id']==1))
        with self.assertRaises(BenchError):
            input_metrics(broken,injections)

    def test_input_feedback_must_arrive_before_the_next_injection(self):
        from vela_bench.measurements import SPEC_V3
        rows, injections = input_rows()
        feedback = next(row for row in rows if row['event'] == 'presented' and row['frame'] == 105)
        feedback['received_monotonic_ns'] = injections[-1]['before_monotonic_ns'] + 80_000_000
        with self.assertRaisesRegex(BenchError, 'next injection'):
            input_metrics(rows, injections, profile=PROFILE)
        self.assertEqual(input_metrics(rows, injections, method=SPEC_V3['version'])['actions'], 100)

    def test_bad_native_backend_and_warmup_counts_cannot_pass(self):
        rows,injections=input_rows()
        next(r for r in rows if r['event']=='probe')['display_protocol']='x11'
        with self.assertRaises(BenchError):
            input_metrics(rows,injections,profile=PROFILE)
        rows,injections=input_rows()
        with self.assertRaises(BenchError):
            input_metrics(rows,injections[:-1])

    def test_motion_excludes_warmup_and_keeps_discard_counts_and_refresh_gaps(self):
        raw,rows=motion_rows()
        profile={'mode':{'refresh_mhz':60000}}
        result=motion_metrics(raw,rows,profile)
        self.assertEqual(result['submitted'],600)
        self.assertEqual(result['presented'],600)
        self.assertEqual(result['presentation_intervals_ms']['samples'],599)
        self.assertEqual(result['gaps_over_1_5_refresh_periods'],0)
        frame=next(i for i,r in enumerate(rows) if r['event']=='presented' and r['frame']==100)
        rows[frame]={'event':'discarded','frame':100,'received_monotonic_ns':rows[frame]['received_monotonic_ns']}
        rows[-1].update(presented=629,discarded=1)
        result=motion_metrics(''.join(json.dumps(r)+'\n' for r in rows),rows,profile)
        self.assertEqual(result['discarded'],1)
        self.assertEqual(result['presented'],599)
        self.assertEqual(result['gaps_over_1_5_refresh_periods'],1)
        self.assertIsNone(result['missed_kernel_vblanks'])

    def test_motion_intervals_follow_frame_order_even_when_feedback_is_reordered(self):
        _, rows = motion_rows()
        first = next(i for i, row in enumerate(rows) if row['event'] == 'presented' and row['frame'] == 31)
        moved = rows.pop(first)
        second = next(i for i, row in enumerate(rows) if row['event'] == 'presented' and row['frame'] == 32)
        moved['received_monotonic_ns'] = rows[second]['received_monotonic_ns'] + 1
        rows.insert(second + 1, moved)
        raw = ''.join(json.dumps(row) + '\n' for row in rows)
        report = motion_metrics(raw, rows, {'mode': {'refresh_mhz': 60000}})
        self.assertEqual(report['presentation_intervals_ms']['min'], 16)

    def test_motion_rejects_wrong_refresh_and_truncated_or_unordered_feedback(self):
        raw,rows=motion_rows()
        for profile in ({'mode':{'refresh_mhz':30000}},):
            with self.assertRaises(BenchError):
                motion_metrics(raw,rows,profile)
        with self.assertRaises(BenchError):
            motion_metrics(raw[:-1],rows,{'mode':{'refresh_mhz':60000}})
        shown=next(r for r in rows if r['event']=='presented' and r['frame']==50)
        shown['presentation_ns']=0
        with self.assertRaises(BenchError):
            motion_metrics(''.join(json.dumps(r)+'\n' for r in rows),rows,{'mode':{'refresh_mhz':60000}})

    def test_gpu_requires_real_job_timestamps_fences_and_window_coverage(self):
        result=producer_metrics(gpu_rows(),'explicit',[400_000_000,1_500_000_000])
        self.assertEqual(result['completed'],10)
        self.assertEqual(result['gpu_duration_ms']['p50'],150)
        self.assertFalse(result['contention_excluded'])
        for case in ('ready-fence','missing-completion','no-gpu-delay','wrong-sync','window','clock','wrong-device','partial'):
            rows=gpu_rows()
            window=[400_000_000,1_500_000_000]
            if case=='ready-fence':
                rows[2]['fence_pending']=False
            if case=='missing-completion':
                rows.pop(3)
            if case=='no-gpu-delay':
                for r in rows:
                    if r['event']=='gpu-complete':
                        r['gpu_duration_ms']=1
            if case=='wrong-sync':
                rows[0]['sync']='implicit'
            if case=='window':
                window=[200_000_000,5_000_000_000]
            if case=='clock':
                rows[3]['observed_monotonic_ns']=0
            if case=='wrong-device':
                rows[0].pop('device_id')
            if case=='partial':
                rows[-1]['complete']=False
            with self.subTest(case=case),self.assertRaises(BenchError):
                producer_metrics(rows,'explicit',window)

    def test_client_and_observed_producers_validate_the_full_calibration_receipt(self):
        from vela_bench.desktop import observed_load_metrics
        from vela_bench.measurements import SPEC_V3
        window = [400_000_000, 1_300_000_000]
        for key, bad in (('clock', 'wall'), ('iterations', 49), ('iterations', 2**30 + 1),
                         ('samples', 65), ('samples', 2), ('samples', 5.0), ('dispatches', 1),
                         ('dispatches', 50.0), ('wall_duration_ms', 0), ('wall_duration_ms', True),
                         ('gpu_duration_ms', 134.99), ('gpu_duration_ms', 165.01),
                         ('gpu_duration_ms', float('nan'))):
            rows = gpu_rows()
            rows[0]['desktop_static'] = True
            rows[1][key] = bad
            with self.subTest(field=key, bad=bad):
                with self.assertRaisesRegex(BenchError, 'producer calibration'):
                    producer_metrics(rows, 'explicit', window, uid=1001)
                with self.assertRaisesRegex(BenchError, 'producer calibration'):
                    observed_load_metrics(rows, 'explicit', window, 1001, capture=True)
        rows = gpu_rows()
        del rows[1]['clock']
        self.assertTrue(producer_metrics(rows, 'explicit', window, uid=1001,
                                         method=SPEC_V3['version'])['measurement_window_covered'])

    def test_current_producer_requires_startup_calibration_and_flushed_acquire(self):
        from vela_bench.measurements import SPEC_V3
        window = [400_000_000, 1_300_000_000]
        rows = gpu_rows()
        rows.insert(-1, rows.pop(1))
        with self.assertRaisesRegex(BenchError, 'calibration before commits'):
            producer_metrics(rows, 'explicit', window, uid=1001)
        self.assertTrue(producer_metrics(rows, 'explicit', window, uid=1001,
                                         method=SPEC_V3['version'])['measurement_window_covered'])
        rows = gpu_rows()
        rows[0].pop('acquire_evidence')
        with self.assertRaisesRegex(BenchError, 'verified acquire evidence'):
            producer_metrics(rows, 'explicit', window, uid=1001)

    def test_pairing_reports_absolute_deltas_without_claiming_no_contention(self):
        rows,inj=input_rows()
        raw,motion=motion_rows()
        control={'input':input_metrics(rows,inj,profile=PROFILE),'motion':motion_metrics(raw,motion,{'mode':{'refresh_mhz':60000}})}
        loaded=copy.deepcopy(control)
        loaded['input']['injection_to_presentation_upper_ms']['p50']+=40
        control['input']['window_monotonic_ns']=[1,2]
        control['motion']['window_monotonic_ns']=[3,4]
        loaded['input']['window_monotonic_ns']=[5,6]
        loaded['motion']['window_monotonic_ns']=[7,8]
        paired=paired_metrics(control,loaded)
        self.assertEqual(paired['input_p50_upper_delta_ms'],40)
        self.assertFalse(paired['causal_isolation_from_gpu_contention'])

    def test_block_statistics_do_not_pool_actions_or_claim_significance(self):
        blocks=[]
        for repetition,value in enumerate((1,2,90),1):
            blocks.append({'phase':'responsiveness','target':'vela','repetition':repetition,'status':'complete',
                'audit':{'measurements':{'scenarios':{'neutral':{'input':{'injection_to_presentation_upper_ms':{'p50':value,'p95':value+1}}}}}}})
        group=aggregate(blocks)[0]
        self.assertEqual(group['independent_blocks'],3)
        self.assertEqual(group['block_statistics']['input/p50'],{'median':2,'min':1,'max':90,'unit':'ms'})
        self.assertIn('no pooled quantiles',group['aggregation'])
        blocks[2]['status']='failed'
        self.assertEqual(aggregate(blocks)[0]['independent_blocks'],2)

    def test_raw_audit_rejects_changed_summary_and_family_completion_claim(self):
        rows,inj=input_rows()
        metrics=input_metrics(rows,inj,profile=PROFILE)
        with tempfile.TemporaryDirectory() as tmp:
            root=Path(tmp)
            prefix=root/'vela-measure-input'
            prefix.with_suffix('.jsonl').write_text(''.join(json.dumps(r)+'\n' for r in rows))
            atomic_json(prefix.with_suffix('.injections.json'),inj)
            atomic_json(prefix.with_suffix('.json'),{'status':'passed','uinput_cleanup':'passed'})
            summary={'schema':1,'method':VERSION,'phase':'responsiveness','spec':SPEC,'status':'passed',
                     'scenarios':{'neutral':{'input':metrics}},'failures':[],'family_complete':False}
            atomic_json(root/'vela-measurements.json',summary)
            self.assertEqual(audit_measurements(root,'vela',PROFILE,'responsiveness'),summary)
            summary['family_complete']=True
            atomic_json(root/'vela-measurements.json',summary)
            with self.assertRaises(BenchError):
                audit_measurements(root,'vela',PROFILE,'responsiveness')

    def test_unsupported_phase_cannot_be_dispatched_by_privileged_executor(self):
        for phase in ('report','check'):
            with self.subTest(phase=phase),self.assertRaises(BenchError):
                execution_selection({'targets':{'vela':{}}},['vela'],case='calibrate',fast=True,seed=0,phases=[phase],exercise=False)



class MeasurementCampaign(unittest.TestCase):
    """Exercise the common executor with real raw P2 audits and mocked hardware."""
    def setUp(self):
        from test_campaign import CalibrationCampaign
        CalibrationCampaign.setUp(self)
        self.fail_plasma=False
        self.options=[]
        patch('vela_bench.campaign.audit_pilot',return_value={'status':'passed','checks':{'restored':True}}).start()

    def fake_begin(self,host,targets,**options):
        from test_campaign import CalibrationCampaign
        from vela_bench.archive import read_json
        from vela_bench.campaign import block_request
        self.options.append(options)
        CalibrationCampaign.fake_begin(self,host,targets,**options)
        source=self.layout.base/'pilots'/options['run_id']
        target=targets[0]
        request=block_request(self.layout,options['campaign_run_id'],options['campaign_block_id'],target)
        state=read_json(source/'state.json')
        state['campaign_block']=request
        atomic_json(source/'state.json',state)
        phase=request['block']['phase']
        sample={}
        if phase=='responsiveness':
            rows,inj=input_rows()
            prefix=source/(target+'-measure-input')
            prefix.with_suffix('.jsonl').write_text(''.join(json.dumps(r)+'\n' for r in rows))
            atomic_json(prefix.with_suffix('.injections.json'),inj)
            atomic_json(prefix.with_suffix('.json'),{'status':'passed','uinput_cleanup':'passed'})
            sample['input']=input_metrics(rows,inj,profile=PROFILE)
        elif phase=='motion':
            raw,rows=motion_rows()
            prefix=source/(target+'-measure-neutral-motion')
            prefix.with_suffix('.jsonl').write_text(raw)
            sample['motion']=motion_metrics(raw,rows,self.snapshot['profile'])
            atomic_json(prefix.with_suffix('.json'),{'status':'passed','metrics':sample['motion']})
        summary={'schema':1,'method':VERSION,'phase':phase,'spec':SPEC,'status':'passed',
                 'scenarios':{'neutral':sample},'failures':[],'family_complete':False}
        atomic_json(source/(target+'-measurements.json'),summary)
        atomic_json(source/'block-workload.json',dict(request,status='passed'))
        return 0

    def run_campaign(self,**options):
        import contextlib
        import io
        from types import SimpleNamespace
        from vela_bench.campaign import execute
        with contextlib.redirect_stdout(io.StringIO()):
            return execute(SimpleNamespace(),assume_yes=True,layout=self.layout,
                **dict({'phases':['responsiveness','motion'],'fast':True},**options))

    def test_two_phases_export_real_metrics_with_partial_family_coverage(self):
        from vela_bench.campaign import latest,export_campaign,read_export
        self.assertEqual(self.run_campaign(),0)
        data=latest(self.layout)
        self.assertEqual(data['execution_mode'],'measure')
        self.assertEqual(data['measurement_blocks_executed'],4)
        self.assertEqual(data['families']['motion'],'partial-client-only')
        self.assertFalse(data['full_suite_complete'])
        self.assertEqual(len(data['measurements']),4)
        self.assertTrue(all(opt['calibrate'] for opt in self.options))
        output=export_campaign(self.layout.path('exports'),data,self.layout)
        self.assertEqual(read_export(output),data)
        text=(output/'report.html').read_text()
        self.assertIn('P2 native-client measurements',text)
        self.assertIn('No p99',text)
        self.assertNotIn('Zero measurement blocks executed',text)
        from vela_bench.archive import read_json
        from vela_bench.discovery import file_hash
        summary_file = output / 'summary.json'
        summary = read_json(summary_file)
        summary['families']['scaling'] = 'partial-client-only'
        atomic_json(summary_file, summary)
        manifest_file = output / 'manifest.json'
        manifest = read_json(manifest_file)
        manifest['files']['summary.json'] = file_hash(summary_file)
        atomic_json(manifest_file, manifest)
        with self.assertRaisesRegex(BenchError, 'measurement aggregation or coverage changed'):
            read_export(output)

    def test_fast_and_normal_use_identical_scenario_specifications(self):
        from vela_bench.campaign import latest
        self.assertEqual(self.run_campaign(fast=True, phases=['motion']), 0)
        fast=latest(self.layout)
        self.assertEqual(self.run_campaign(fast=False,phases=['motion']),0)
        normal=latest(self.layout)
        self.assertEqual(len(normal['blocks']),6)
        self.assertEqual(len(fast['blocks']),2)
        for campaign in (fast, normal):
            for block in campaign['blocks']:
                audit = block['audit']['measurements']
                self.assertEqual(block['measurement_spec'], SPEC)
                self.assertEqual(audit['spec'], SPEC)
                self.assertEqual(audit['scenarios']['neutral']['motion']['submitted'], 600)

    def test_missing_cpu_instrument_is_rejected_before_any_session(self):
        self.setup['files'][str(self.layout.helper.parent/'vela-slowgpu')]='fixture'
        with self.assertRaisesRegex(BenchError,'vela-bench-cpuload'):
            self.run_campaign(phases=['slow-apps'])
        self.assertEqual(self.calls,[])

    def test_old_gpu_binary_is_rejected_before_takeover(self):
        from vela_bench.campaign import execute
        from types import SimpleNamespace
        for name in ('vela-slowgpu','vela-bench-cpuload'):
            self.setup['files'][str(self.layout.helper.parent/name)]='fixture'
        with self.assertRaisesRegex(BenchError,'lacks the fixed contention'):
            execute(SimpleNamespace(run=lambda *args,**kwargs:SimpleNamespace(stdout='old help')),assume_yes=True,
                layout=self.layout,phases=['slow-apps'],fast=True)
        self.assertEqual(self.calls,[])

    def test_missing_gpu_instrument_is_rejected_before_any_session(self):
        with self.assertRaisesRegex(BenchError,'requires the installed'):
            self.run_campaign(phases=['slow-apps'])
        self.assertEqual(self.calls,[])

    def test_old_producer_deadline_is_rejected_before_takeover(self):
        from vela_bench.campaign import execute
        from types import SimpleNamespace
        for name in ('vela-slowgpu','vela-bench-cpuload'):
            self.setup['files'][str(self.layout.helper.parent/name)]='fixture'
        with self.assertRaisesRegex(BenchError,'extended slow-apps deadline'):
            execute(SimpleNamespace(run=lambda *args,**kwargs:SimpleNamespace(stdout='--contention --timeout 1..110')),
                assume_yes=True,layout=self.layout,phases=['slow-apps'],fast=True)
        self.assertEqual(self.calls,[])

    def test_wall_clock_calibrated_producer_is_rejected_before_takeover(self):
        from vela_bench.campaign import execute
        from types import SimpleNamespace
        for name in ('vela-slowgpu','vela-bench-cpuload'):
            self.setup['files'][str(self.layout.helper.parent/name)]='fixture'
        with self.assertRaisesRegex(BenchError,'lacks GPU timestamp calibration'):
            execute(SimpleNamespace(run=lambda *args,**kwargs:SimpleNamespace(stdout='--contention --timeout 1..240')),
                assume_yes=True,layout=self.layout,phases=['slow-apps'],fast=True)
        self.assertEqual(self.calls,[])



class SlowWorkload(unittest.TestCase):
    def test_slow_motion_can_finish_after_the_old_deadline_on_either_desktop(self):
        from types import SimpleNamespace
        from vela_bench.measurements import run_motion
        from vela_bench.host import Layout
        raw, rows = motion_rows()
        calls = []
        class Host:
            def run(self, command, **options):
                if '--frames' not in command:
                    return SimpleNamespace(returncode=0, stdout='inactive\n')
                timeout = int(command[command.index('--timeout') + 1])
                runtime = next(int(v.split('=')[-1]) for v in command if 'RuntimeMaxSec=' in v)
                calls.append((timeout, runtime, options['timeout']))
                # The previous 55 s watchdog kills a progressing probe even
                # when its complete 630-frame stream would finish at 60 s.
                complete = min(timeout, runtime, options['timeout']) > 60
                return SimpleNamespace(returncode=0 if complete else 124,
                    stdout=raw if complete else raw.rsplit('\n', 2)[0] + '\n', stderr='')
        with tempfile.TemporaryDirectory() as tmp:
            for target in ('vela', 'plasma'):
                for label in ('explicit', 'implicit'):
                    result = run_motion(Host(), {'uid':1001,'gid':1001}, Path(tmp), target,
                        Layout(), {'mode':{'refresh_mhz':60000}}, label)
                    self.assertEqual(result['status'], 'passed', result)
                    self.assertEqual(result['metrics']['submitted'], 600)
            self.assertTrue(all(60 < probe < unit < host for probe, unit, host in calls))

    def test_slow_motion_still_rejects_timeout_and_partial_feedback(self):
        from types import SimpleNamespace
        from vela_bench.measurements import run_motion
        from vela_bench.host import Layout
        raw, _ = motion_rows()
        for status in (124, 0):
            class Host:
                def run(self, command, **options):
                    if '--frames' in command:
                        return SimpleNamespace(returncode=status, stdout=raw.rsplit('\n', 2)[0] + '\n', stderr='')
                    return SimpleNamespace(returncode=0, stdout='inactive\n')
            with self.subTest(status=status), tempfile.TemporaryDirectory() as tmp:
                result = run_motion(Host(), {'uid':1001,'gid':1001}, Path(tmp), 'vela',
                    Layout(), {'mode':{'refresh_mhz':60000}}, 'explicit')
                self.assertEqual(result['status'], 'failed')
                self.assertNotIn('metrics', result)
                self.assertTrue((Path(tmp)/'vela-measure-explicit-motion.jsonl').exists())

    def test_contender_reader_budget_and_evidence_survive_failed_unit_stop(self):
        from itertools import count
        from types import SimpleNamespace
        import io
        from test_contention import load_rows
        from vela_bench.measurements import CONTENTION_TIMEOUT, run_contention
        from vela_bench.host import Layout
        emitted = load_rows('gpu')[:3]
        deadlines = []
        calls = []
        process = SimpleNamespace(stdin=io.BytesIO(), stdout=None, stderr=None, poll=lambda: 0)

        class BrokenProducer:
            def __init__(self, process):
                self.rows = iter(emitted)
                self.records = []

            def next(self, deadline):
                deadlines.append(deadline)
                if len(self.records) == len(emitted):
                    raise BenchError('stream stopped')
                row = next(self.rows)
                self.records.append(row)
                return row

        def spawn(command, errors):
            self.assertGreater(int(command[command.index('--timeout') + 1]), CONTENTION_TIMEOUT)
            return process

        def close_local(helper):
            self.assertIs(helper, process)
            calls.append('local')

        with (
            tempfile.TemporaryDirectory() as tmp,
            patch('vela_bench.measurements.Lines', BrokenProducer),
            patch('vela_bench.measurements.time.monotonic', side_effect=count()),
            patch('vela_bench.measurements.stop_instrument', side_effect=BenchError('unit stop failed')),
            patch('vela_bench.measurements.stop_process', side_effect=close_local),
        ):
            directory = Path(tmp)
            with self.assertRaisesRegex(BenchError, 'unit stop failed'):
                run_contention(SimpleNamespace(spawn=spawn), {'uid': 1001, 'gid': 1001}, directory,
                               'vela', Layout(), 'gpu', lambda label: {}, {}, lambda: None, None)
            self.assertGreater(deadlines[-1], 105)
            self.assertEqual(calls, ['local'])
            self.assertEqual([json.loads(line) for line in
                              (directory / 'vela-contention-gpu.jsonl').read_text().splitlines()], emitted)

    def test_production_pairing_and_raw_audit_for_both_sync_modes(self):
        from types import SimpleNamespace
        import io
        from vela_bench.measurements import run_workload
        from vela_bench.host import Layout
        profile={'mode':{'refresh_mhz':60000}}
        calls=[]
        clock=1_000_000_000
        def offset(rows,shift):
            for row in rows:
                for key in ('monotonic_ns','commit_clock_ns','presentation_ns','received_monotonic_ns','input_received_monotonic_ns',
                            'submitted_monotonic_ns','observed_monotonic_ns','last_submit_ns','end_request_monotonic_ns'):
                    if key in row:
                        row[key]+=shift
                for key in ('delivered_ms','input_delivered_ms'):
                    if key in row:
                        row[key]+=shift//1_000_000
            return rows
        def inject(host,record,directory,target,layout,health,*,measurement_name):
            calls.append(measurement_name)
            rows,inj=input_rows()
            rows=offset(rows,clock)
            for row in inj:
                row['before_monotonic_ns']+=clock
                row['after_monotonic_ns']+=clock
            prefix=directory/(target+'-'+measurement_name)
            prefix.with_suffix('.jsonl').write_text(''.join(json.dumps(r)+'\n' for r in rows))
            atomic_json(prefix.with_suffix('.injections.json'),inj)
            atomic_json(prefix.with_suffix('.json'),{'status':'passed','uinput_cleanup':'passed'})
        def animate(host,record,directory,target,layout,profile,label):
            nonlocal clock
            calls.append('motion-'+label)
            _,rows=motion_rows()
            rows=offset(rows,clock+12_000_000_000)
            raw=''.join(json.dumps(r)+'\n' for r in rows)
            clock+=24_000_000_000
            metrics=motion_metrics(raw,rows,profile)
            prefix=directory/(target+'-measure-'+label+'-motion')
            prefix.with_suffix('.jsonl').write_text(raw)
            outcome={'status':'passed','metrics':metrics}
            atomic_json(prefix.with_suffix('.json'),outcome)
            return outcome
        class FakeLines:
            def __init__(self,process):
                self.records=[]
                from test_contention import load_rows
                self.rows=iter(offset(load_rows(process.kind) if process.kind else gpu_rows(process.mode,200),clock-1_000_000_000))
            def next(self,deadline):
                row=next(self.rows)
                self.records.append(row)
                return row
        class Host:
            def run(self,*args,**kwargs):return SimpleNamespace(returncode=0,stdout='inactive\n')
            def spawn(self,command,errors):
                if '--contention' not in command and not any(v.endswith('vela-bench-cpuload') for v in command):
                    self_test.assertIn('--property=RuntimeMaxSec=240', command)
                    self_test.assertGreater(int(command[command.index('--timeout')+1]), 40+170)
                return SimpleNamespace(kind='cpu' if any(v.endswith('vela-bench-cpuload') for v in command) else 'gpu' if '--contention' in command else None,
                    mode='implicit' if '--implicit' in command else 'explicit',
                    stdin=io.BytesIO(),stdout=None,stderr=None,poll=lambda:0,wait=lambda timeout:0)
        self_test = self
        with tempfile.TemporaryDirectory() as tmp, patch('vela_bench.measurements.run_input',side_effect=inject), \
                patch('vela_bench.measurements.run_motion',side_effect=animate), \
                patch('vela_bench.measurements.Lines',FakeLines):
            directory=Path(tmp)
            atomic_json(directory/'vela-session.json',{'session':{'User':'1001'}})
            result=run_workload(Host(),{'uid':1001,'gid':1001},directory,'vela',Layout(),profile,'slow-apps',lambda:None)
            self.assertEqual(result['status'],'passed',result['failures'])
            self.assertEqual(calls,['measure-explicit-control-input','motion-explicit-control',
                'measure-explicit-input','motion-explicit','measure-implicit-control-input','motion-implicit-control',
                'measure-implicit-input','motion-implicit','measure-cpu-control-input','motion-cpu-control',
                'measure-cpu-input','motion-cpu','measure-gpu-control-input','motion-gpu-control','measure-gpu-input','motion-gpu'])
            self.assertEqual(audit_measurements(directory,'vela',profile,'slow-apps'),result)


if __name__=='__main__':
    unittest.main()
