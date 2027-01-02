# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
import unittest

from vela_bench import BenchError,contention


def load_rows(kind='cpu',uid=1001):
    meta={'event':kind+'-load','schema':1,'method':contention.SPEC[kind]['method'],'uid':uid,'pid':40,
          'clock':'CLOCK_MONOTONIC','sample_period_ns':500_000_000}
    if kind=='cpu':
        meta.update(allowed_cpus=2,workers=[{'worker':i,'pid':41+i,'cpu':i} for i in range(2)],worker_cap=32,iterations_per_chunk=65536)
    else:
        meta.update(vendor_id=4098,device_id=1,drm_major=226,drm_minor=128,queue_family=0,graphics_queue=True,
                     workgroups=256,local_size=64,target_job_ms=5,timestamp_valid_bits=64,timestamp_period_ns=1)
    rows=[meta]
    if kind=='gpu':
        rows.append({'event':'calibrated','iterations':1000,'dispatches':1,'wall_duration_ms':5.,
                     'clock':'gpu-timestamps','samples':12,'gpu_duration_ms':5.})
    for index in range(1,61):
        stamp=index*500_000_000
        if kind=='cpu':
            for i in range(2):
                rows.append({'event':'cpu-load-sample','worker':i,'pid':41+i,'cpu':i,'sequence':index,
                'chunks':index*100,'checksum':'0123456789abcdef','cpu_time_ns':index*450_000_000,
                'monotonic_ns':stamp,'observed_monotonic_ns':stamp})
        else:
            rows.append({'event':'gpu-load-sample','sequence':index,'jobs':index*100,'gpu_time_ns':index*450_000_000,
                          'last_submit_ns':stamp-1_000_000,'monotonic_ns':stamp})
    summary={'event':kind+'-load-summary','complete':True,'monotonic_ns':30_100_000_000}
    if kind=='cpu':
        summary.update(workers_reaped=2,end_request_monotonic_ns=30_050_000_000)
    else:
        summary.update(submitted=6000,completed=6000)
    rows.append(summary)
    return rows


class ContentionMetrics(unittest.TestCase):
    def test_real_work_window_and_counters_are_separate_from_global_saturation(self):
        for kind in ('cpu','gpu'):
            metric=contention.metrics(load_rows(kind),kind,[1_100_000_000,12_200_000_000],1001)
            self.assertTrue(metric['window_covered'])
            self.assertFalse(metric['saturation_claimed'])
            if kind=='cpu':
                self.assertAlmostEqual(metric['mean_worker_cpu_fraction'],.9)
            else:
                self.assertAlmostEqual(metric['timestamp_span_fraction'],.9)
                self.assertIsNone(metric['global_gpu_utilization'])

    def test_missing_wrong_uid_clock_or_incomplete_load_cannot_pass(self):
        for kind in ('cpu','gpu'):
            for field,value in [('uid',1000),('clock','other'),('method','other')]:
                rows=load_rows(kind)
                rows[0][field]=value
                with self.subTest(kind=kind,field=field),self.assertRaises(BenchError):
                    contention.metrics(rows,kind,[1_000_000_000,2_000_000_000],1001)
            rows=load_rows(kind)
            rows[-1]['complete']=False
            with self.assertRaises(BenchError):
                contention.metrics(rows,kind,[1_000_000_000,2_000_000_000],1001)
            with self.assertRaises(BenchError):
                contention.metrics(load_rows(kind),kind,[0,31_000_000_000],1001)

    def test_cpu_requires_all_pinned_workers_progress_cpu_time_and_cleanup(self):
        for failure in ('worker','affinity','lost','idle','cleanup','checksum','gap'):
            rows=load_rows()
            if failure=='worker':
                rows[2]['pid']=999
            if failure=='affinity':
                rows[0]['workers'][1]['cpu']=0
            if failure=='lost':
                rows.pop(3)
            if failure=='idle':
                for r in rows:
                    if r.get('event')=='cpu-load-sample':
                        r['cpu_time_ns']=1
            if failure=='cleanup':
                rows[-1]['workers_reaped']=1
            if failure=='checksum':
                rows[1]['checksum']='not-work'
            if failure=='gap':
                rows[3]['monotonic_ns']=8_000_000_000
            with self.subTest(failure=failure),self.assertRaises(BenchError):
                contention.metrics(rows,'cpu',[1_100_000_000,12_200_000_000],1001)

    def test_gpu_requires_same_workload_graphics_queue_timestamps_and_continued_jobs(self):
        for failure in ('queue','geometry','time','idle','lost','finish','submit'):
            rows=load_rows('gpu')
            if failure=='queue':
                rows[0]['graphics_queue']=False
            if failure=='geometry':
                rows[0]['workgroups']=1
            if failure=='time':
                rows[0]['timestamp_period_ns']=float('nan')
            if failure=='idle':
                for r in rows:
                    if r.get('event')=='gpu-load-sample':
                        r['gpu_time_ns']=1
            if failure=='lost':
                rows.pop(3)
            if failure=='finish':
                rows[-1]['completed']-=1
            if failure=='submit':
                rows[3]['last_submit_ns']=99_000_000_000
            with self.subTest(failure=failure),self.assertRaises(BenchError):
                contention.metrics(rows,'gpu',[1_100_000_000,12_200_000_000],1001)

    def test_current_gpu_calibration_requires_timestamp_clock_sample_count_and_duration(self):
        for key in ('clock', 'samples', 'gpu_duration_ms'):
            rows = load_rows('gpu')
            rows[1].pop(key)
            with self.subTest(key=key), self.assertRaisesRegex(BenchError, 'timestamp-calibrated'):
                contention.metrics(rows, 'gpu', [1_000_000_000, 2_000_000_000], 1001)
            self.assertTrue(contention.metrics(rows, 'gpu', [1_000_000_000, 2_000_000_000],
                                               1001, verify_progress=False)['window_covered'])

    def test_gpu_counter_advances_require_fresh_submission_but_eof_can_repeat(self):
        window = [1_000_000_000, 12_000_000_000]
        rows = load_rows('gpu')
        rows[4]['last_submit_ns'] = rows[3]['last_submit_ns']
        with self.assertRaisesRegex(BenchError, 'new submission timestamp'):
            contention.metrics(rows, 'gpu', window, 1001)
        rows = load_rows('gpu')
        last = rows[-2]
        rows.insert(-1, dict(last, sequence=last['sequence'] + 1, monotonic_ns=30_050_000_000))
        self.assertTrue(contention.metrics(rows, 'gpu', window, 1001)['window_covered'])
        self.assertTrue(contention.metrics(rows, 'gpu', window, 1001, interior=True)['window_covered'])

    def test_inconsistent_pairs_cannot_qualify_a_drag_or_motion_by_averaging(self):
        from test_desktop_v9 import LoadWindows
        from vela_bench import desktop, measurements

        actions = LoadWindows().actions()
        sample = {'input': {'window_monotonic_ns': [10**9, 3*10**9]},
                  'motion': {'window_monotonic_ns': [7*10**9, 9*10**9]}}
        for kind in ('cpu', 'gpu'):
            for fault in ('clock', 'time-stalled', 'count-stalled' if kind == 'cpu' else 'single-job'):
                rows = load_rows(kind)
                stream = [r for r in rows if r.get('sequence') and r.get('worker', 0) == 0]
                before, during = stream[13:15]
                clock = kind + '_time_ns'
                if fault == 'clock':
                    # 800 ms then 100 ms of work in two 500 ms intervals.
                    during[clock] += 350_000_000
                elif fault == 'time-stalled':
                    for row in stream[14:]:
                        row[clock] -= 450_000_000
                elif fault == 'count-stalled':
                    during['chunks'] = stream[15]['chunks'] = before['chunks']
                else:
                    # A single job submitted 1 ms ago cannot explain 450 ms.
                    during['jobs'] = before['jobs'] + 1
                with self.subTest(kind=kind, fault=fault):
                    desktop.load_evidence(rows, kind, actions, 1001, method=desktop.SPEC_V7['version'])
                    measurements.load_metrics(rows, kind, sample, 1001, method=measurements.SPEC_V4['version'])
                    with self.assertRaisesRegex(BenchError, 'counter'):
                        desktop.load_evidence(rows, kind, actions, 1001)
                    with self.assertRaisesRegex(BenchError, 'counter'):
                        measurements.load_metrics(rows, kind, sample, 1001)

    def test_counter_clock_tolerance_is_bounded_per_sample(self):
        for kind in ('cpu', 'gpu'):
            rows = load_rows(kind)
            row = next(r for r in rows if r.get('sequence') == 15)
            window = [7_000_000_000, 9_000_000_000]
            row[kind + '_time_ns'] += 51_000_000  # 501 ms in a 500 ms pair
            with self.subTest(kind=kind):
                contention.metrics(rows, kind, window, 1001, interior=True)
                row[kind + '_time_ns'] += 1
                with self.assertRaisesRegex(BenchError, 'counter'):
                    contention.metrics(rows, kind, window, 1001, interior=True)

    def test_cpu_clock_reads_must_be_ordered_and_finish_before_cleanup(self):
        window = [1_000_000_000, 12_000_000_000]
        for fault in ('missing', 'boolean', 'reversed', 'overlap', 'after-cleanup'):
            rows = load_rows()
            sample = rows[-2] if fault == 'after-cleanup' else rows[5]
            if fault == 'missing':
                del sample['observed_monotonic_ns']
            else:
                sample['observed_monotonic_ns'] = {
                    'boolean': True, 'reversed': sample['monotonic_ns'] - 1,
                    'overlap': rows[7]['monotonic_ns'] + 1,
                    'after-cleanup': rows[-1]['monotonic_ns'] + 1,
                }[fault]
            with self.subTest(fault=fault):
                contention.metrics(rows, 'cpu', window, 1001)
                with self.assertRaises(BenchError):
                    contention.metrics(rows, 'cpu', window, 1001, interior=True)

    def test_cpu_counter_read_must_fit_entirely_inside_stimulus(self):
        rows = load_rows()
        window = [1_000_000_000, 1_500_000_000]
        contention.metrics(rows, 'cpu', window, 1001, interior=True)
        rows[5]['observed_monotonic_ns'] += 1
        with self.assertRaisesRegex(BenchError, 'inside the stimulus'):
            contention.metrics(rows, 'cpu', window, 1001, interior=True)
        # A delayed clock read can also account for a larger CPU increment.
        rows[5]['observed_monotonic_ns'] += 3_000_000
        rows[5]['cpu_time_ns'] += 52_000_000
        window[1] = rows[5]['observed_monotonic_ns']
        result = contention.metrics(rows, 'cpu', window, 1001, interior=True)
        self.assertEqual(result['workers'][0]['sampled_elapsed_seconds'], .503000001)
        # A first read ending after the start cannot establish full coverage,
        # even with two other samples entirely inside the window.
        window[0] = rows[1]['monotonic_ns']
        rows[1]['observed_monotonic_ns'] += 1
        with self.assertRaisesRegex(BenchError, 'cover the complete'):
            contention.metrics(rows, 'cpu', window, 1001, interior=True)

    def test_only_the_final_gpu_sample_can_repeat_a_completed_work_counter(self):
        for kind, sequence in (('cpu', 15), ('gpu', 15), ('cpu', 60)):
            rows = load_rows(kind)
            for row in rows:
                if row.get('sequence', 0) >= sequence and not row.get('worker'):
                    row['chunks' if kind == 'cpu' else 'jobs'] -= 100
                    row[kind + '_time_ns'] -= 450_000_000
                    if kind == 'gpu' and row['sequence'] == sequence:
                        row['last_submit_ns'] -= 500_000_000
            if kind == 'gpu':
                rows[-1].update(submitted=5900, completed=5900)
            window = [7_000_000_000, 9_000_000_000]
            with self.subTest(kind=kind, sequence=sequence):
                contention.metrics(rows, kind, window, 1001)
                with self.assertRaisesRegex(BenchError, 'stalled'):
                    contention.metrics(rows, kind, window, 1001, interior=True)

    def test_sustained_idle_interval_fails_even_when_the_aggregate_is_high(self):
        window = [1_000_000_000, 12_000_000_000]
        for kind, keys in (('cpu', ('chunks', 'cpu_time_ns')), ('gpu', ('jobs', 'gpu_time_ns', 'last_submit_ns'))):
            rows = load_rows(kind)
            snapshots = {}
            for row in rows:
                if row.get('event') != kind + '-load-sample':
                    continue
                worker = row.get('worker')
                if row['sequence'] == 6:
                    snapshots[worker] = {key: row[key] for key in keys}
                elif 6 < row['sequence'] < 13:
                    row.update(snapshots[worker])
            with self.subTest(kind=kind), self.assertRaisesRegex(BenchError, 'work stalled'):
                contention.metrics(rows, kind, window, 1001)
            self.assertTrue(contention.metrics(rows, kind, window, 1001, verify_progress=False)['window_covered'])

    def test_readiness_requires_every_cpu_worker_or_completed_gpu_work(self):
        rows=load_rows()
        self.assertFalse(contention.ready(rows[:2],'cpu',1001))
        self.assertTrue(contention.ready(rows[:3],'cpu',1001))
        rows=load_rows('gpu')
        self.assertFalse(contention.ready(rows[:2],'gpu',1001))
        self.assertTrue(contention.ready(rows[:3],'gpu',1001))


class P2CampaignBinding(unittest.TestCase):
    """Mock hardware/raw auditor here; test the immutable live/export boundary."""
    def setUp(self):
        from test_campaign import CalibrationCampaign
        from unittest.mock import patch
        from vela_bench.archive import read_json
        CalibrationCampaign.setUp(self)
        self.context['uid']=1001
        self.fail_plasma=False
        self.bad_uid=False
        self.downgrade=False
        for tool in ('vela-slowgpu','vela-bench-cpuload'):
            self.setup['files'][str(self.layout.helper.parent/tool)]='fixture'
        patch('vela_bench.campaign.audit_pilot',return_value={'status':'passed','checks':{'restored':True}}).start()
        patch('vela_bench.workloads.audit_measurements',side_effect=lambda directory,target,*args:read_json(directory/f'{target}-measurements.json')).start()

    def fake_begin(self,host,targets,**options):
        from test_campaign import CalibrationCampaign
        from vela_bench.archive import atomic_json,read_json
        from vela_bench.campaign import block_request
        from vela_bench.measurements import VERSION,SPEC,SPEC_V1
        CalibrationCampaign.fake_begin(self,host,targets,**options)
        source=self.layout.base/'pilots'/options['run_id']
        target=targets[0]
        request=block_request(self.layout,options['campaign_run_id'],options['campaign_block_id'],target)
        state=read_json(source/'state.json')
        state['campaign_block']=request
        atomic_json(source/'state.json',state)
        atomic_json(source/'block-workload.json',dict(request,status='passed'))
        atomic_json(source/f'{target}-measurements.json',{'schema':1,'method':SPEC_V1['version'] if self.downgrade else VERSION,
            'spec':SPEC_V1 if self.downgrade else SPEC,'phase':'slow-apps','status':'passed','family_complete':False,
            'scenarios':{},'contention_uid':1002 if self.bad_uid else 1001})
        return 0

    def run_campaign(self,**options):
        import contextlib
        import io
        from types import SimpleNamespace
        from vela_bench.campaign import execute
        with contextlib.redirect_stdout(io.StringIO()):
            return execute(SimpleNamespace(run=lambda *args,**kwargs:SimpleNamespace(stdout='--contention --timeout 1..240 gpu-timestamp-calibration-v1 pending-after-client-flush-v1 cpu-clock-bracket-v2')),
                assume_yes=True,layout=self.layout,phases=['slow-apps'],fast=True,**options)

    def test_slow_apps_require_bracketed_cpu_clock_before_any_takeover(self):
        from types import SimpleNamespace
        from vela_bench.campaign import require_load_instruments

        gpu = ('--contention --desktop-load --timeout 1..240 gpu-timestamp-calibration-v1 '
               'pending-after-client-flush-v1 vulkan-driver-identity-v1')
        for case in ('observe', 'measure', 'suite'):
            with self.subTest(case=case):
                cpu = '--timeout 1..240'
                host = SimpleNamespace(run=lambda args, **kw: SimpleNamespace(
                    stdout=gpu if args[0].endswith('vela-slowgpu') else cpu))
                with self.assertRaisesRegex(BenchError, 'CPU clock'):
                    require_load_instruments(host, self.layout, self.setup, case)
                cpu = '--timeout 1..240 cpu-clock-bracket-v1'
                with self.assertRaisesRegex(BenchError, 'CPU clock'):
                    require_load_instruments(host, self.layout, self.setup, case)
                cpu = '--timeout 1..240 cpu-clock-bracket-v2'
                require_load_instruments(host, self.layout, self.setup, case)

    def test_reserved_uid_and_method_binding_survive_export(self):
        from vela_bench.campaign import latest,export_campaign,read_export
        self.assertEqual(self.run_campaign(),0)
        data=latest(self.layout)
        self.assertTrue(all(b['audit']['checks']['contention_uid_binding'] for b in data['blocks']))
        output=export_campaign(self.layout.path('exports'),data,self.layout)
        self.assertEqual(read_export(output),data)

    def test_foreign_uid_is_rejected_before_acceptance(self):
        from vela_bench.campaign import latest
        self.bad_uid=True
        self.assertEqual(self.run_campaign(),1)
        self.assertFalse(latest(self.layout)['blocks'][0]['audit']['checks']['contention_uid_binding'])

    def test_historical_smaller_workload_cannot_satisfy_new_block(self):
        from vela_bench.campaign import latest
        self.downgrade=True
        self.assertEqual(self.run_campaign(),1)
        self.assertFalse(latest(self.layout)['blocks'][0]['audit']['checks']['measurement_method_binding'])

if __name__=='__main__':
    unittest.main()
