# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""CPU-only checks of resource boundaries and the local Qt workload."""
import copy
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
        rows = [workload_sample(sample(i * 1_000_000_000)) for i in range(11, 26)]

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

    def test_private_slice_filters_memory_and_cpu_before_sampling_and_requires_explicit_audit(self):
        from test_resource_transport import ResourceTransport
        fixture = ResourceTransport()
        fixture.setUp()
        self.addCleanup(fixture.doCleanups)
        group = resources.accounting_cgroup(1001, SLICE)
        (fixture.proc / 'self').mkdir()
        (fixture.proc / 'self/cgroup').write_text(group + '/controller.scope')
        fixture.process(44, group + '/controller.scope')
        fixture.process(55, group + '/' + UNIT)
        with (fixture.proc / '44/status').open('a') as status:
            status.write('NoNewPrivs:\t1\n')
        (fixture.proc / '44/exe').symlink_to('/usr/bin/controller')
        (fixture.proc / '55/exe').symlink_to('/usr/bin/vela-pattern')
        cpu = fixture.cg / group.removeprefix('0::/')
        cpu.mkdir(parents=True)
        (cpu / 'cpu.stat').write_text('usage_usec 700000\n')
        row = resources.snapshot(1001, proc=fixture.proc, cgroup=fixture.cg, private_slice=SLICE)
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
        (fixture.proc / 'self/cgroup').write_text('0::/user.slice/user-1001.slice/unrelated.scope')
        with self.assertRaisesRegex(BenchError, 'outside'):
            resources.snapshot(1001, proc=fixture.proc, cgroup=fixture.cg, private_slice=SLICE)
