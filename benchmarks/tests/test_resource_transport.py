# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

import copy
import os
from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

from vela_bench import BenchError
from vela_bench import resources


class ResourceTransport(unittest.TestCase):
    def setUp(self):
        self.temporary=tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        # Container PIDs can coincide with a synthetic client or worker PID.
        self.enterContext(patch('os.getpid', return_value=101))
        self.root=Path(self.temporary.name)
        self.proc=self.root/'proc'
        self.proc.mkdir()
        self.cg=self.root/'cg'
        slice_=self.cg/'user.slice/user-1001.slice'
        slice_.mkdir(parents=True)
        (slice_/'cpu.stat').write_text('usage_usec 100000\n')
        self.controller='0::/system.slice/vela-benchmark-pilot.service'
        parent=self.proc/str(os.getpid())
        parent.mkdir()
        (parent/'cgroup').write_text(self.controller)
        self.command=['setpriv','--reuid=1001','/usr/bin/systemd-run','--user','--wait','--pipe',
                      '--unit=vela-benchmark-measurement.service','/usr/bin/sleep','1']
        self.child=SimpleNamespace(pid=33,args=self.command,poll=lambda:None)
        self.process(22,'0::/user.slice/user-1001.slice/user@1001.service/app.slice/work.service')
        self.process(33,self.controller)

    def process(self,pid,membership):
        path=self.proc/str(pid)
        path.mkdir(exist_ok=True)
        (path/'status').write_text(f'Name:\tsystemd-run\nUid:\t1001\t1001\t1001\t1001\nPPid:\t{os.getpid()}\n')
        fields=['S']+['0']*19
        fields[11]='10'
        fields[19]=str(pid)
        (path/'stat').write_text(f'{pid} (systemd-run) '+' '.join(fields))
        (path/'smaps_rollup').write_text('Pss: 1024 kB\n')
        (path/'cgroup').write_text(membership)
        (path/'cmdline').write_bytes(b'\0'.join(c.encode() for c in self.command[2:])+b'\0')

    def identity(self):return resources.transport_identity(self.child,self.command,proc=self.proc)

    def snapshot(self,identity=None):return resources.snapshot(1001,proc=self.proc,cgroup=self.cg,transport=identity)

    def test_workload_service_must_be_a_whole_cgroup_component(self):
        prefix = '0::/user.slice/user-1001.slice/user@1001.service/app.slice/'
        for unit in ('vela-benchmark-measurement.service', 'vela-benchmark-scene.service'):
            for name in (unit, unit + '/helpers'):
                self.assertEqual(resources.classification(prefix + name, None), 'benchmark-workload')
            for name in ('other-' + unit, unit + '-old.service', unit + '.scope/helpers'):
                with self.subTest(name=name):
                    self.assertEqual(resources.classification(prefix + name, None), 'session')

    def test_only_owned_wait_client_is_separate_from_session_pss_and_cpu(self):
        identity=self.identity()
        with self.assertRaisesRegex(BenchError,'PID 33 .*systemd-run.*system.slice'):
            self.snapshot()
        row=self.snapshot(identity)
        self.assertEqual([p['pid'] for p in row['processes']],[22])
        self.assertEqual([p['pid'] for p in row['controller_transports']],[33])
        later=copy.deepcopy(row)
        for key in ('begin_monotonic_ns','end_monotonic_ns','cpu_begin_monotonic_ns','cpu_end_monotonic_ns'):
            later[key]+=2_000_000_000
        later['cpu_usage_usec']+=500000
        later['controller_transports'][0]['cpu_ticks']+=5
        result=resources.metrics([row,later],1001,identity)
        self.assertEqual(result['cpu_seconds'],.5)
        self.assertEqual(result['pss_mib_median'],1)
        self.assertEqual(result['collector_transport_pss_mib_max'],1)
        self.assertAlmostEqual(result['collector_transport_cpu_seconds_observed'],5/os.sysconf('SC_CLK_TCK'))
        self.assertFalse(result['collector_transport_in_uid_cpu_totals'])
        with self.assertRaisesRegex(BenchError,'registered identity'):
            resources.metrics([row,later],1001)

    def test_idle_control_is_included_in_uid_totals_and_separate_from_session(self):
        prefix = '0::/user.slice/user-1001.slice/user@1001.service/app.slice/'
        for pid, unit in ((44, 'vela-benchmark-idle.scope'), (45, 'vela-benchmark-idle.service')):
            self.process(pid, prefix + unit)
        identity = self.identity()
        row = self.snapshot(identity)
        later = copy.deepcopy(row)
        for key in ('begin_monotonic_ns', 'end_monotonic_ns', 'cpu_begin_monotonic_ns', 'cpu_end_monotonic_ns'):
            later[key] += 2_000_000_000
        later['cpu_usage_usec'] += 500000
        for process in later['processes']:
            if process['classification'] == 'benchmark-guard':
                process['cpu_ticks'] += 1
        data = resources.metrics([row, later], 1001, identity)
        self.assertEqual(data['pss_mib_median'], 3)
        self.assertEqual(data['session_pss_mib_median'], 1)
        self.assertEqual(data['idle_control_pss_mib_median'], 2)
        self.assertAlmostEqual(data['idle_control_cpu_seconds'], 2 / os.sysconf('SC_CLK_TCK'))
        self.assertEqual(data['cpu_seconds'], .5)
        later['processes'][-1]['start_ticks'] += 1
        with self.assertRaisesRegex(BenchError, 'Idle control process'):
            resources.metrics([row, later], 1001, identity)

    def test_another_systemd_run_in_the_controller_cgroup_is_still_refused(self):
        identity=self.identity()
        self.process(44,self.controller)
        with self.assertRaisesRegex(BenchError,'boundary: PID 44'):
            self.snapshot(identity)

    def test_missing_pss_cannot_hide_a_cgroup_escape_or_a_changed_transport(self):
        identity = self.identity()
        self.process(44, self.controller)
        path = self.proc / '44'
        (path / 'smaps_rollup').rename(path / 'removed')
        with self.assertRaisesRegex(BenchError, 'boundary: PID 44'):
            self.snapshot(identity)
        path = self.proc / '33'
        (path / 'cgroup').write_text('0::/changed')
        (path / 'smaps_rollup').rename(path / 'removed')
        with self.assertRaisesRegex(BenchError, 'transport identity changed'):
            self.snapshot(identity)

    def test_missing_uid_process_files_require_a_verified_exit(self):
        identity = self.identity()
        self.process(44, '0::/user.slice/user-1001.slice/app.scope')
        path = self.proc / '44'
        for field in ('cgroup', 'stat', 'smaps_rollup'):
            (path / field).rename(path / 'removed')
            with self.subTest(field=field), self.assertRaisesRegex(BenchError, 'live or reused .*PID 44'):
                self.snapshot(identity)
            (path / 'removed').rename(path / field)
        (path / 'smaps_rollup').rename(path / 'removed')
        stat = path / 'stat'
        stat.write_text(stat.read_text().replace(') S ', ') Z '))
        self.assertEqual(self.snapshot(identity)['vanished_during_inventory'], [44])

    def test_partial_inventory_distinguishes_exit_from_pid_reuse(self):
        identity = self.identity()
        self.process(44, '0::/user.slice/user-1001.slice/app.scope')
        path = self.proc / '44'
        original = Path.read_text

        def exiting(file, *args, **kwargs):
            if file == path / 'smaps_rollup':
                if reused:
                    stat = path / 'stat'
                    stat.write_text(original(stat).replace(') S ', ') Z ').replace(' 44', ' 45'))
                else:
                    path.rename(self.root / 'exited')
                raise ProcessLookupError
            return original(file, *args, **kwargs)

        with patch.object(Path, 'read_text', exiting):
            reused = True
            with self.assertRaisesRegex(BenchError, 'live or reused .*PID 44'):
                self.snapshot(identity)
            reused = False
            self.assertEqual(self.snapshot(identity)['vanished_during_inventory'], [44])

    def test_inventory_start_gap_includes_time_spent_reading_previous_processes(self):
        from test_platform_workloads import sample
        rows = [sample(1_000_000_000), sample(5_000_000_000)]
        rows[0]['begin_monotonic_ns'] = 0
        self.assertEqual(resources.metrics(rows, 1001)['elapsed_seconds'], 4)
        rows[1]['begin_monotonic_ns'] += 1
        with self.assertRaisesRegex(BenchError, 'sampling gap'):
            resources.metrics(rows, 1001)

    def test_pid_reuse_reparenting_migration_and_command_changes_are_refused(self):
        for field,value in [('start_ticks',999),('parent_pid',999),('cgroup','0::/other'),('command',['/usr/bin/false'])]:
            identity=self.identity()
            identity[field]=value
            with self.subTest(field=field),self.assertRaisesRegex(BenchError,'transport identity changed'):
                self.snapshot(identity)
        self.child.args=['/usr/bin/false']
        with self.assertRaisesRegex(BenchError,'owned launch request'):
            self.identity()

    def test_registration_handles_a_short_lived_client_without_reusing_its_pid(self):
        self.child.pid=9999
        self.child.poll=Mock(side_effect=[None,0])
        self.assertIsNone(self.identity())

    def test_offline_transport_identity_and_cpu_tampering_is_refused(self):
        identity=self.identity()
        row=self.snapshot(identity)
        for field,value in [('start_ticks',999),('cgroup','0::/other'),('command',['/usr/bin/false']),
                            ('parent_pid',999),('cpu_ticks',0),('classification','session')]:
            changed=copy.deepcopy(row)
            changed['controller_transports'][0][field]=value
            with self.subTest(field=field),self.assertRaisesRegex(BenchError,'registered identity'):
                resources.metrics([changed,changed],1001,identity)
