# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""CPU-only checks of resource boundaries and the local Qt workload."""
import copy
import hashlib
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import Mock, patch

from vela_bench import BenchError, resources
from vela_bench.host import Layout
from vela_bench.platform_workloads import require_local_application, resource_metrics

SLICE = 'vela_selftest_' + '1' * 32 + '.slice'
UNIT = 'vela-selftest-' + '2' * 32 + '-measurement.service'


def application(start=12_000_000_000):
    hashes = ('aadd83cd2d270c8059d810642f7d912a8c01a7f202b27a7255f31fe04ee4211c',
              '7da1ae5e6e89236fd43b515bc162c8b511761dd9f086511d6124b23b94b0cccc',
              '5a77dbf35b3e2083a7a76d4f3797bd4ac76cd62407a383bb78dffab0437e184e',
              'c3bd8bb8475521947c23e27672ce0a34262b7d4d0ec3559ed32e921ae9491d9c')
    events = []
    for i in range(48):
        rank = (37 * i + 7) % 472
        key = 511 - rank if i % 2 else rank
        # 505 is the inverse of 73 modulo the 512 table rows.
        selected = ((key - 19) * 505) % 512 if i % 4 >= 2 else key
        events.append({'schema': 1, 'method': 'qt-table-local-v1', 'sequence': i + 1,
                       'event': 'local-application-complete' if i == 47 else 'local-application-progress',
                       'selected_row': rank, 'selected_id': selected, 'rows': 512,
                       'content_sha256': hashes[i % 4], 'viewport_paints': i + 2,
                       'uid': 1001, 'pid': 22, 'backend': 'wayland', 'reported_scale': 1,
                       'toolkit_version': '6.10', 'font': 'DejaVu Sans', 'font_size_px': 16, 'font_sha256': 'c' * 64,
                       'begin_monotonic_ns': start + i * 250_000_000,
                       'end_monotonic_ns': start + (i + 1) * 250_000_000})
    return events


def workload_sample(row):
    row['processes'][0].update(classification='benchmark-workload',
        cgroup='0::/user.slice/user-1001.slice/user@1001.service/app.slice/vela-benchmark-measurement.service')
    return row


class LocalApplication(unittest.TestCase):
    def test_preflight_refuses_missing_old_or_unusable_binaries(self):
        host, layout = Mock(), Layout(Path('/fixture'))
        path = layout.helper.parent / 'vela-bench-corpus-qt'
        description = {'toolkit': 'Qt', 'toolkit_version': '6.10', 'local_workload': 'qt-table-local-v1',
                       'font_resolved': 'DejaVu Sans', 'font_size_px': 16, 'font_sha256': 'a' * 64}
        with self.assertRaisesRegex(BenchError, 'before takeover'):
            require_local_application(host, layout, {'files': {}})
        setup = {'files': {str(path): 'hash'}}
        with patch('vela_bench.host.trusted') as trusted:
            host.run.return_value.stdout = json.dumps(description)
            self.assertEqual(require_local_application(host, layout, setup), description)
            trusted.assert_called_once_with(path)
            host.run.assert_called_once_with([str(path), '--describe'], timeout=15)
            for key in description:
                host.run.return_value.stdout = json.dumps({k: v for k, v in description.items() if k != key})
                with self.subTest(key=key), self.assertRaises(BenchError):
                    require_local_application(host, layout, setup)

    def test_all_ordered_contents_repaint_identity_and_work_boundaries_are_required(self):
        from test_platform_workloads import sample
        rows = [sample(i * 1_000_000_000) for i in range(11, 26)]
        for row in rows[1:-1]:
            workload_sample(row)

        def verify(events):
            raw = ''.join(json.dumps(row) + '\n' for row in events)
            return resource_metrics(rows, 1001, 'local-application', raw)

        result = verify(application())
        self.assertEqual(result['workload']['verified_steps'], 48)
        self.assertFalse(result['capture_enabled'])
        for key, value in (('pid', 99), ('uid', 22), ('reported_scale', 2), ('backend', 'xcb'), ('rows', 511),
                           ('font_sha256', 'd' * 64), ('font', 'other'), ('font_size_px', 14), ('toolkit_version', '6.9'),
                           ('content_sha256', '0' * 64), ('selected_id', 0), ('selected_row', 15), ('sequence', 10),
                           ('viewport_paints', 1), ('end_monotonic_ns', 1), ('event', 'local-application-complete')):
            events = application()
            events[12][key] = value
            with self.subTest(key=key), self.assertRaises(BenchError):
                verify(events)
        for events in (application()[:-1], application(10_000_000_000), application(14_000_000_000)):
            with self.assertRaises(BenchError):
                verify(events)
        rows[6]['processes'][0]['start_ticks'] += 1
        with self.assertRaisesRegex(BenchError, 'not uniquely observed'):
            verify(application())


class ResourceScopes(unittest.TestCase):
    def test_cpu_gap_includes_time_spent_collecting_the_next_inventory(self):
        from test_platform_workloads import sample
        rows = [sample(), sample(6_000_000_000)]
        rows[1]['begin_monotonic_ns'] = 2_000_000_000
        self.assertEqual(resources.metrics(rows, 1001)['elapsed_seconds'], 5)
        rows[1]['cpu_end_monotonic_ns'] += 1
        with self.assertRaisesRegex(BenchError, 'sampling gap'):
            resources.metrics(rows, 1001)

    def test_reused_pid_is_valid_only_across_inventories(self):
        from test_platform_workloads import sample
        rows = [sample(), sample(2_000_000_000, start=43)]
        self.assertEqual(resources.metrics(rows, 1001)['inventory_process_identities'], 2)
        rows[1]['processes'].extend(rows[0]['processes'])
        with self.assertRaisesRegex(BenchError, 'Duplicate process'):
            resources.metrics(rows, 1001)

    def test_active_work_requires_a_live_workload_during_the_native_interval(self):
        from test_platform_workloads import sample
        raw = json.dumps({'event': 'local-work-complete', 'method': 'fixed-sha256-corpus-v1',
                          'chunks': resources.HASH_CHUNKS, 'bytes': len(resources.HASH_DATA) * resources.HASH_CHUNKS,
                          'digest': hashlib.sha256(resources.HASH_DATA).hexdigest(),
                          'begin_monotonic_ns': 1_500_000_000, 'end_monotonic_ns': 4_500_000_000})
        rows = [sample(i * 1_000_000_000) for i in range(7)]
        for row in rows[2:5]:
            workload_sample(row)
        self.assertEqual(resource_metrics(rows, 1001, 'local-hash', raw)['samples'], 7)
        scene = copy.deepcopy(rows)
        for row in scene[2:5]:
            process = row['processes'][0]
            process['cgroup'] = process['cgroup'].replace('measurement.service', 'scene.service')
        with self.assertRaisesRegex(BenchError, 'workload service'):
            resource_metrics(scene, 1001, 'local-hash', raw)
        for observed in ([], [1, 5], [2, 4], [0, 2, 3, 4]):
            changed = [sample(i * 1_000_000_000) for i in range(7)]
            for index in observed:
                workload_sample(changed[index])
            with self.subTest(observed=observed), self.assertRaisesRegex(BenchError, 'workload'):
                resource_metrics(changed, 1001, 'local-hash', raw)
        with self.assertRaisesRegex(BenchError, 'workload'):
            resource_metrics([rows[1], rows[5]], 1001, 'local-hash', raw)
        rows[3]['processes'][0]['start_ticks'] += 1
        with self.assertRaisesRegex(BenchError, 'workload'):
            resource_metrics(rows, 1001, 'local-hash', raw)

    def test_private_controller_requires_explicit_no_new_privileges_in_procfs(self):
        from private_resources import require_no_new_privileges
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp)
            for value in ('NoNewPrivs:\t0', 'CapEff:\t0000000000000000', 'NoNewPrivs:\t10'):
                (path / 'status').write_text(value + '\n')
                with self.assertRaisesRegex(BenchError, 'NoNewPrivileges'):
                    require_no_new_privileges(path)
            (path / 'status').write_text('Name:\tpython3\nNoNewPrivs:\t1\n')
            require_no_new_privileges(path)

    def test_denied_procfs_accounting_reports_task_and_source_without_dropping_task(self):
        from test_resource_transport import ResourceTransport
        fixture = ResourceTransport()
        fixture.setUp()
        self.addCleanup(fixture.doCleanups)
        path = fixture.proc / '22'
        original = Path.read_text
        def guarded(file, *args, **kwargs):
            if file == path / 'smaps_rollup':
                raise PermissionError(13, 'Permission denied', str(file))
            return original(file, *args, **kwargs)
        with (path / 'status').open('a') as status:
            status.write('NoNewPrivs:\t0\nCapEff:\t0000000000800000\n')
        with patch.object(Path, 'read_text', guarded):
            with self.assertRaisesRegex(BenchError, '22/smaps_rollup.*PID 22 .*systemd-run.*cgroup .*work.service'
                                                  '.*NoNewPrivs=0.*CapEff=0000000000800000'):
                fixture.snapshot()

    def test_shared_system_services_are_separate_and_instance_strings_are_excluded(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for name, populated in (('system.slice/dbus.service', 1), ('system.slice/stopped.service', 0),
                                    ('system.slice/child.slice/foo@one.service', 1),
                                    ('system.slice/child.slice/foo@two.service', 1), ('user.slice/other.service', 1)):
                unit = root / name
                unit.mkdir(parents=True)
                (unit / 'cgroup.events').write_text(f'populated {populated}\nfrozen 0\n')
            value = resources.system_inventory(root)
            end = value['end_monotonic_ns']
            self.assertEqual(value['units'], {'dbus.service': 1, 'foo@.service': 2})
            self.assertFalse(resources.audit_system_inventory(value, end)['attributed'])
            for change in ({'attributed': True}, {'units': {'foo@one.service': 1}}, {'end_monotonic_ns': end + 1}):
                with self.assertRaises(BenchError):
                    resources.audit_system_inventory(dict(value, **change), end)


class PrivateInventory(unittest.TestCase):
    def setUp(self):
        from test_resource_transport import ResourceTransport
        fixture = self.fixture = ResourceTransport()
        fixture.setUp()
        self.addCleanup(fixture.doCleanups)
        group = self.group = resources.accounting_cgroup(1001, SLICE)
        (fixture.proc / 'self').mkdir()
        (fixture.proc / 'self/cgroup').write_text(group + '/controller.scope')
        cpu = self.root = fixture.cg / group.removeprefix('0::/')
        cpu.mkdir(parents=True)
        (cpu / 'cpu.stat').write_text('usage_usec 700000\n')
        (cpu / 'cgroup.procs').write_text('')
        self.add_process('controller.scope', 44, 'controller', 1)
        self.add_process(UNIT, 55, 'vela-pattern', 0)

    def add_process(self, unit, pid, executable, nnp):
        directory = self.root / unit
        directory.mkdir(parents=True)
        (directory / 'cgroup.procs').write_text(f'{pid}\n')
        self.fixture.process(pid, self.group + '/' + unit)
        path = self.fixture.proc / str(pid)
        (path / 'exe').symlink_to('/usr/bin/' + executable)
        with (path / 'status').open('a') as status:
            status.write(f'Pid:\t{pid}\nTgid:\t{pid}\nNoNewPrivs:\t{nnp}\n')

    def snapshot(self):
        with patch.object(resources.os, 'getpid', return_value=44):
            return resources.snapshot(1001, proc=self.fixture.proc, cgroup=self.fixture.cg, private_slice=SLICE)

    def test_controller_and_reaped_children_have_independent_user_and_system_counters(self):
        readings = {resources.resource.RUSAGE_SELF: Mock(ru_utime=.5, ru_stime=.25),
                    resources.resource.RUSAGE_CHILDREN: Mock(ru_utime=1, ru_stime=.5)}
        with patch.object(resources.resource, 'getrusage', side_effect=readings.__getitem__):
            sample = self.snapshot()
        self.assertEqual(sample['collector_cpu_seconds'], .75)
        self.assertEqual(sample['collector_children_cpu_seconds'], 1.5)

    def test_private_slice_filters_memory_and_cpu_before_sampling_and_requires_explicit_audit(self):
        row = self.snapshot()
        self.assertEqual(row['cpu_usage_usec'], 700000)
        self.assertIs(row['processes'][0]['no_new_privileges'], True)
        self.assertEqual([(p['pid'], p['classification']) for p in row['processes']],
                         [(44, 'session'), (55, 'benchmark-workload')])
        later = copy.deepcopy(row)
        for key in ('begin_monotonic_ns', 'end_monotonic_ns', 'cpu_begin_monotonic_ns', 'cpu_end_monotonic_ns'):
            later[key] += 2_000_000_000
        later['cpu_usage_usec'] += 500000
        data = resources.metrics([row, later], 1001, private_slice=SLICE)
        self.assertEqual(data['cpu_percent_one_logical_cpu'], 25)
        self.assertEqual((data['pss_mib_median'], data['session_pss_mib_median']), (2, 1))
        self.assertFalse(data['physical_acceptance'])
        for wrong in (None, '', '../escaped', SLICE.replace('1', '3')):
            with self.subTest(wrong=wrong), self.assertRaises(BenchError):
                resources.metrics([row, later], 1001, private_slice=wrong)
        (self.fixture.proc / 'self/cgroup').write_text('0::/user.slice/user-1001.slice/unrelated.scope')
        with self.assertRaisesRegex(BenchError, 'outside'):
            self.snapshot()

    def test_walks_each_level_once_without_scanning_proc_or_charging_repeated_pids_twice(self):
        self.add_process(UNIT + '/helpers', 6, 'helper', 0)
        (self.root / UNIT / 'cgroup.procs').write_text('55\n55\n')
        original = Path.read_text

        def guarded(file, *args, **kwargs):
            if file.parent in (self.fixture.proc / '22', self.fixture.proc / '33'):
                self.fail('Opened an unrelated process')
            return original(file, *args, **kwargs)

        with patch.object(Path, 'iterdir', side_effect=AssertionError('Scanned proc')), patch.object(Path, 'read_text', guarded):
            row = self.snapshot()
        self.assertEqual([(p['pid'], p['classification']) for p in row['processes']],
                         [(44, 'session'), (55, 'benchmark-workload'), (6, 'benchmark-workload')])
        self.assertEqual(row['controller_transports'], [])
        self.assertEqual(row['vanished_during_inventory'], [])

    def test_incomplete_or_ambiguous_hierarchy_is_not_a_valid_inventory(self):
        file = self.root / UNIT / 'cgroup.procs'
        for value in ('0\n', '-5\n', '55 66\n', '55\n\n', '44\n55\n'):
            file.write_text(value)
            with self.subTest(value=value), self.assertRaises(BenchError):
                self.snapshot()
        file.write_text('55\n')
        (self.root / 'controller.scope/cgroup.procs').write_text('')
        with self.assertRaisesRegex(BenchError, 'omitted the controller'):
            self.snapshot()
        (self.root / 'controller.scope/cgroup.procs').write_text('44\n')
        (self.root / 'cgroup.procs').write_text('77\n')
        with self.assertRaisesRegex(BenchError, 'Invalid process'):
            self.snapshot()
        (self.root / 'cgroup.procs').write_text('')
        (self.root / 'unknown').mkdir()
        with self.assertRaisesRegex(BenchError, 'Cannot enumerate .*unknown'):
            self.snapshot()

    def test_transient_group_disappears_or_is_unreadable(self):
        transient = self.root / 'transient'
        transient.mkdir()
        original = Path.read_text

        def racing(file, *args, **kwargs):
            if file == transient / 'cgroup.procs':
                transient.rename(self.fixture.root / 'gone')
            return original(file, *args, **kwargs)

        with patch.object(Path, 'read_text', racing):
            self.assertEqual(len(self.snapshot()['processes']), 2)

        def denied(file, *args, **kwargs):
            if file == self.root / UNIT / 'cgroup.procs':
                raise PermissionError(13, 'Denied', str(file))
            return original(file, *args, **kwargs)

        with patch.object(Path, 'read_text', denied), self.assertRaisesRegex(BenchError, 'Cannot enumerate .*Denied'):
            self.snapshot()

    def test_exits_are_recorded_but_unavailable_live_pss_fails(self):
        path = self.fixture.proc / '55'
        procs = self.root / UNIT / 'cgroup.procs'
        procs.write_text('55\n66\n')
        with self.assertRaisesRegex(BenchError, 'live or reused private PID 66'):
            self.snapshot()
        original = Path.read_text

        def exiting(file, *args, **kwargs):
            if file == self.fixture.proc / '66/stat':
                procs.write_text('55\n')
            return original(file, *args, **kwargs)

        with patch.object(Path, 'read_text', exiting):
            self.assertEqual(self.snapshot()['vanished_during_inventory'], [66])
        (path / 'smaps_rollup').rename(path / 'removed')
        with self.assertRaisesRegex(BenchError, 'live or reused private PID 55'):
            self.snapshot()
        stat = path / 'stat'
        stat.write_text(stat.read_text().replace(') S ', ') Z '))
        self.assertEqual(self.snapshot()['vanished_during_inventory'], [55])

    def test_denied_procfs_member_is_not_dropped_before_reading_credentials(self):
        original = Path.read_text

        def denied(file, *args, **kwargs):
            if file == self.fixture.proc / '55/status':
                raise PermissionError(13, 'Denied', str(file))
            return original(file, *args, **kwargs)

        with patch.object(Path, 'read_text', denied), self.assertRaisesRegex(BenchError, 'permission denied .*55/status'):
            self.snapshot()

    def test_executable_change_while_reading_pss_fails(self):
        original = Path.read_text

        def executing(file, *args, **kwargs):
            if file == self.fixture.proc / '55/smaps_rollup':
                exe = file.parent / 'exe'
                exe.rename(file.parent / 'before')
                exe.symlink_to('/usr/bin/other')
            return original(file, *args, **kwargs)

        with patch.object(Path, 'read_text', executing), self.assertRaisesRegex(BenchError, 'identity changed for PID 55'):
            self.snapshot()

    def test_uid_group_and_identity_are_checked_across_pss_read(self):
        path = self.fixture.proc / '55'
        original = Path.read_text
        for name, old, new, occurrence in (
                ('status', '1001', '1002', 1), ('status', '1001', '1002', 2),
                ('status', 'NoNewPrivs:\t0', 'NoNewPrivs:\t1', 2), ('status', 'Tgid:\t55', 'Tgid:\t56', 1),
                ('cgroup', UNIT, 'controller.scope', 1), ('cgroup', UNIT, 'other.scope', 2),
                ('stat', ' 55', ' 99', 2), ('stat', ' 10 ', ' 9 ', 2),
                ('smaps_rollup', 'Pss:', 'Rss:', 1)):
            count = 0

            def changed(file, *args, **kwargs):
                nonlocal count
                raw = original(file, *args, **kwargs)
                if file == path / name:
                    count += 1
                    if count == occurrence:
                        self.assertIn(old, raw)
                        return raw.replace(old, new)
                return raw

            with self.subTest(field=name, change=new), patch.object(Path, 'read_text', changed), self.assertRaises(BenchError):
                self.snapshot()
