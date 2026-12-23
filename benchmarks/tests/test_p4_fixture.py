# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Private scaling fixture regressions without a compositor or input device."""
import os
from io import StringIO
import json
from pathlib import Path
import shlex
import signal
import tempfile
import unittest
from unittest.mock import Mock, call, patch

import p4_fixture
import p4_integration as vela
import plasma_scaling_integration as kwin
from test_corpus import inventory
from vela_bench import BenchError, corpus
from vela_bench.archive import atomic_json, read_json
from vela_bench.platform_workloads import SCALES, STATES


class Fixture(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.base = Path(temporary.name)
        self.profile = {'outputs': []}

    def test_vela_uses_private_paths_before_starting_the_bus_and_session(self):
        inherited = {key: '/host/' + key for key in ('WAYLAND_DISPLAY', 'DISPLAY', 'WAYLAND_SOCKET',
                     'XAUTHORITY', 'DBUS_SESSION_BUS_ADDRESS', 'DBUS_SYSTEM_BUS_ADDRESS', 'PIPEWIRE_REMOTE',
                     'HOME', 'XDG_RUNTIME_DIR', 'XDG_CONFIG_HOME', 'XDG_CACHE_HOME', 'XDG_DATA_HOME', 'XDG_STATE_HOME')}
        with patch.dict(os.environ, inherited, VELA_TEST_CORPUS='full'), patch.object(vela, 'PrivateBus') as bus, \
                patch.object(vela, 'Session') as start:
            bus.return_value.__enter__.return_value.address = 'unix:path=/private/bus'
            with vela.private_session():
                start.assert_called_once_with(size='1920x1080@60', env={'DBUS_SESSION_BUS_ADDRESS': 'unix:path=/private/bus'})
                runtime = Path(os.environ['XDG_RUNTIME_DIR'])
                self.assertEqual(os.environ['VELA_TEST_CORPUS'], 'full')
                self.assertTrue(all(os.environ.get(key) != value for key, value in inherited.items()))
                for key in ('HOME', 'XDG_CONFIG_HOME', 'XDG_CACHE_HOME', 'XDG_DATA_HOME', 'XDG_STATE_HOME'):
                    self.assertEqual(Path(os.environ[key]).parent, runtime.parent)
            self.assertFalse(runtime.exists())
            self.assertEqual(os.environ['WAYLAND_DISPLAY'], inherited['WAYLAND_DISPLAY'])

    def test_kwin_internal_commands_refuse_the_login_session(self):
        with (patch.dict(os.environ, WAYLAND_DISPLAY='wayland-0', XDG_RUNTIME_DIR='/run/user/1000',
                         DBUS_SESSION_BUS_ADDRESS='unix:path=/run/user/1000/bus'),
              patch.object(kwin, 'keyboard'), patch.object(kwin, 'scaling_input'), patch.object(kwin, 'child')):
            for args in (['--keyboard'], ['--scaling-input', 'adapter'], ['--child', 'adapter', 'base', 'pattern']):
                with self.subTest(args=args), self.assertRaisesRegex(RuntimeError, 'private KWin'):
                    kwin.cli(args)

    def test_kwin_input_only_targets_the_scaling_controller_socket(self):
        runtime = self.base / 'runtime'
        env = {'XDG_RUNTIME_DIR': str(runtime), 'DBUS_SESSION_BUS_ADDRESS': 'unix:path=' + str(runtime / 'bus')}
        with patch.dict(os.environ, env, clear=True), patch.object(Path, 'is_socket', return_value=True), \
                patch.object(kwin, 'keyboard') as send:
            for other in ('wayland-session-selftest', 'wayland-private-p3'):
                os.environ['WAYLAND_DISPLAY'] = other
                with self.subTest(other=other), self.assertRaisesRegex(RuntimeError, 'private KWin'):
                    kwin.cli(['--keyboard'])
            send.assert_not_called()
            os.environ['WAYLAND_DISPLAY'] = 'wayland-vela-scaling-check'
            kwin.cli(['--keyboard'])
            send.assert_called_once_with()

    def test_full_supervisor_selects_both_matrices_and_both_resource_controllers(self):
        import selftest
        cases = {name: (argv, env) for name, argv, _, env in selftest.cases('full', self.base)}
        self.assertEqual(cases['p4-vela'][1]['VELA_TEST_CORPUS'], 'full')
        self.assertIn('--full', cases['p4-plasma'][0])
        for desktop in ('vela', 'plasma'):
            command, env = cases['resources-' + desktop]
            self.assertIn('--resources', command)
            self.assertEqual(env['VELA_P4_EVIDENCE'], 'evidence')

    def test_kwin_parking_reaches_the_left_edge_midpoint_at_every_scale(self):
        device = Mock()
        device.stdin = StringIO()
        device.stdout = StringIO('{"event":"uinput-ready"}\n' + ''.join(
            json.dumps({'event': 'injected', 'action_id': i}) + '\n' for i in range(1, 7)))
        outputs = [[{'enabled': True, 'scale': scale, 'x': 0, 'y': 0, 'modes': [
            {'id': 'a', 'width': 1920, 'height': 1080}], 'current_mode_id': 'a'}] for scale in SCALES]
        replies = StringIO()
        with patch.object(kwin.subprocess, 'Popen') as launch, patch.object(kwin.subprocess, 'check_output'), \
                patch('vela_bench.conditions.normalized_outputs', side_effect=outputs), \
                patch('sys.stdin', StringIO('point 0 32768\n' * 5 + 'snap-left\n')), patch('sys.stdout', replies):
            launch.return_value.__enter__.return_value = device
            kwin.scaling_input(self.base / 'adapter')
            self.assertIn('vela-bench-kwin-input-fixture', launch.call_args.args[0][0])
        commands = device.stdin.getvalue().splitlines()
        self.assertEqual(commands[-1], 'snap-left')
        receipts = [json.loads(line) for line in replies.getvalue().splitlines()[1:]]
        for i, scale in enumerate(SCALES):
            action, left, y = commands[i].split()
            self.assertEqual((action, left), ('point', '0'))
            self.assertAlmostEqual(int(y) * 1079 / 65535, (round(1080 / scale) - 1) / 2, delta=.01)
            self.assertEqual(receipts[i]['fixture_command'], commands[i])
            self.assertEqual(receipts[i]['fixture_scale'], scale)
        fake = {'scenarios': {'case': {'scale': 2., 'pointer_parking': receipts[0], 'injections': []}}}
        with self.assertRaisesRegex(BenchError, 'receipt'):
            p4_fixture.verify_kwin_input(fake)

    def test_kwin_selects_both_matrices_with_xwayland_and_preserves_standalone_modes(self):
        for mode in ('full', 'pattern', 'corpus', 'resources', 'interactions', 'contention'):
            with self.subTest(mode=mode), patch.object(kwin, 'main') as main:
                kwin.cli(['adapter'] + ([] if mode == 'pattern' else ['--' + mode]))
                main.assert_called_once_with(Path('adapter'), mode)
        owned = 'vela_selftest_' + '2' * 32 + '.slice'
        with patch.dict(os.environ, VELA_SELFTEST_SLICE=owned, VELA_KACTIVITYMANAGERD='/fake/kactivitymanagerd'), \
                patch.object(kwin, 'import_module'), patch.object(kwin.os, 'getuid', return_value=1001), \
                patch.object(kwin.subprocess, 'Popen') as launch, patch.object(kwin, 'stop_process_group') as stop:
            def started(*args, **kwargs):
                kwargs['stdout'].write(b'PLASMA_SCALING_EVIDENCE {}\n')
                process = Mock()
                process.wait.return_value = 0
                return process
            launch.side_effect = started
            for mode in ('full', 'pattern', 'corpus', 'resources', 'interactions'):
                with self.subTest(mode=mode), patch('builtins.print'):
                    self.assertEqual(kwin.main(self.base / 'adapter', mode), 0)
                    self.assertTrue(launch.call_args.kwargs['start_new_session'])
                    self.assertEqual(stop.call_count, launch.call_count)
                    command = launch.call_args.args[0]
                    self.assertEqual('--xwayland' in command, mode in ('full', 'corpus'))
                    self.assertEqual(shlex.split(command[-1])[-1], mode)
                    if mode == 'resources':
                        self.assertEqual(launch.call_args.kwargs['env']['VELA_SELFTEST_SLICE'], owned)

    def test_kwin_group_outlives_successful_launcher(self):
        def launch(*args, **kwargs):
            kwargs['stdout'].write(b'PLASMA_SCALING_EVIDENCE {}\n')
            process = Mock(pid=101)
            process.wait.return_value = 0
            return process

        with patch.object(kwin, 'import_module'), patch.object(kwin.os, 'getuid', return_value=1001), \
                patch.object(kwin.subprocess, 'Popen', side_effect=launch), patch.object(kwin.os, 'killpg') as send, \
                patch('harness._group_has_live_members', side_effect=[True, False]), \
                patch('harness.time') as clock, patch('builtins.print'):
            clock.monotonic.side_effect = [0, 1, 4, 4, 5]
            self.assertEqual(kwin.main(self.base / 'adapter'), 0)
        self.assertEqual(send.call_args_list, [call(101, signal.SIGTERM), call(101, signal.SIGKILL)])

    def test_controller_failure_is_retained_before_portal_shutdown_noise(self):
        def failed(*args, **kwargs):
            kwargs['stdout'].write(b'first controller traceback\n' + b'bus closed\n' * 1000)
            process = Mock()
            (Path(kwargs['stdout'].name).parent / 'plasmashell.log').write_text('shell diagnostics\n')
            process.wait.return_value = 1
            return process

        log = StringIO()
        with patch.object(kwin, 'import_module'), patch.object(kwin.os, 'getuid', return_value=1001), \
                patch.object(kwin.subprocess, 'Popen', side_effect=failed), patch.object(kwin, 'stop_process_group') as stop, \
                patch('sys.stderr', log), self.assertRaisesRegex(RuntimeError, 'exited with 1'):
            kwin.main(self.base / 'adapter')
        self.assertIn('first controller traceback', log.getvalue())
        self.assertIn('shell diagnostics', log.getvalue())
        stop.assert_called_once()

    def test_both_controllers_keep_and_reopen_pattern_and_corpus_evidence(self):
        for target in ('vela', 'plasma'):
            destination = self.base / target

            def measure(host, record, directory, desktop, layout, profile, phase, health, progress):
                self.assertEqual((desktop, directory, phase), (target, destination, 'scaling'))
                self.assertEqual(record['corpus_inventory'], inventory())
                rows = {}
                for case in ('', *corpus.CASES):
                    for scale in SCALES:
                        for state in STATES:
                            name = (f'corpus-{case}-' if case else '') + f'{round(scale * 100)}-{state}'
                            rows[name] = {'image_file': name + '.png', 'metrics': {'offscreen_pixels': 0}}
                            rows[name].update(scale=scale, injections=[], pointer_parking={
                                'fixture_command': p4_fixture.kwin_parking(scale), 'fixture_scale': scale})
                            if case:
                                rows[name].update(crop_file=name + '-crop.png')
                                rows[name]['metrics']['span_error_pixels'] = 1.25
                            else:
                                rows[name]['metrics']['different_pixels'] = 3
                result = {'status': 'passed', 'scenarios': rows, 'corpus_availability': {
                    case: {'status': 'supported', 'cases': 25} for case in corpus.CASES}}
                atomic_json(directory / f'{desktop}-measurements.json', result)
                return result

            with self.subTest(target=target), patch.dict(os.environ, VELA_P4_EVIDENCE=str(destination)), \
                    patch.object(p4_fixture, 'inventory', return_value=inventory()) as tools, \
                    patch.object(p4_fixture, 'run_workload', side_effect=measure), \
                    patch.object(p4_fixture, 'query_outputs', return_value=[]), \
                    patch.object(p4_fixture, 'audit_measurements', side_effect=lambda path, desktop, *args:
                                 read_json(path / f'{desktop}-measurements.json')) as audit:
                summary = p4_fixture.run_fixture(Mock(), target, self.profile, 'full', self.base, {}, self.base)
                tools.assert_called_once_with(self.base, {}, True)
                audit.assert_called_once_with(destination, target, self.profile, 'scaling')
                self.assertEqual(summary, read_json(destination / 'development-scope.json'))
                self.assertEqual((summary['cases'], summary['pattern_cases'], summary['corpus_cases']), (125, 25, 100))
                self.assertTrue(summary['capture_and_pixel_audit'])
                self.assertFalse(summary['physical_acceptance'])
                self.assertFalse(summary['performance_comparison_available'])
                report = (destination / 'report.html').read_text()
                self.assertIn('100-opened.png', report)
                self.assertIn('corpus-browser-wayland-175-maximized-crop.png', report)
                self.assertEqual(len(p4_fixture.audit(destination)['scenarios']), 125)
                atomic_json(destination / 'development-scope.json', dict(summary, corpus_cases=75))
                with self.assertRaisesRegex(BenchError, 'counts or availability changed'):
                    p4_fixture.audit(destination)
                with self.assertRaises(FileExistsError):
                    p4_fixture.run_fixture(Mock(), target, self.profile, 'full', self.base, {}, self.base)

    def test_standalone_corpus_reopens_original_records_and_rejects_extra_cases(self):
        availability = {case: {'status': 'supported', 'cases': 25} for case in corpus.CASES}
        availability['browser-wayland'] = {'status': 'unsupported', 'reason': 'browser-sandbox-user-namespace-unavailable'}
        result = {'corpus_availability': availability,
                  'scenarios': {f'corpus-{i}': {} for i in range(75)}}
        path = self.base / 'corpus-result.json'
        atomic_json(path, result)
        with patch.object(corpus, 'audit', return_value=list(result['scenarios'])) as raw:
            saved = p4_fixture.reopen(self.base, 'plasma', self.profile, 'corpus')
            raw.assert_called_once_with(result, self.base, self.profile, 'plasma', settling=True)
            self.assertEqual(p4_fixture.counts(saved, 'corpus')['cases'], 75)
            result['scenarios']['unknown'] = {}
            atomic_json(path, result)
            with self.assertRaisesRegex(BenchError, 'differs'):
                p4_fixture.reopen(self.base, 'plasma', self.profile, 'corpus')

    def test_failed_or_interrupted_scaling_never_claims_an_audit(self):
        def partial(host, record, directory, desktop, layout, profile, phase, health, progress):
            progress('pattern/125-opened')
            self.assertEqual(read_json(directory / 'development-scope.json')['status'], 'running')
            (directory / 'capture.png').write_bytes(b'partial')
            if interrupted:
                raise SystemExit(143)
            return {'status': 'failed', 'failures': ['incomplete capture']}

        for interrupted in (True, False):
            destination = self.base / str(interrupted)
            with self.subTest(interrupted=interrupted), patch.dict(os.environ, VELA_P4_EVIDENCE=str(destination)), \
                    patch.object(p4_fixture, 'run_workload', side_effect=partial), \
                    patch.object(p4_fixture, 'audit_measurements') as audit:
                with self.assertRaises(SystemExit if interrupted else BenchError):
                    p4_fixture.run_fixture(Mock(), 'plasma', self.profile, 'pattern', self.base, {}, self.base)
                audit.assert_not_called()
                self.assertEqual((destination / 'capture.png').read_bytes(), b'partial')
                summary = read_json(destination / 'development-scope.json')
                self.assertEqual((summary['status'], summary['stage']), ('failed', 'pattern/125-opened'))
                self.assertFalse(summary['capture_and_pixel_audit'])
                self.assertFalse((destination / 'report.html').exists())

    def test_saved_audit_mismatch_and_missing_toolkit_are_failures(self):
        for mismatch in (True, False):
            destination = self.base / str(mismatch)
            result = {'status': 'passed', 'corpus_availability': {'qt-wayland': {'status': 'unsupported'}}}
            with self.subTest(mismatch=mismatch), patch.dict(os.environ, VELA_P4_EVIDENCE=str(destination)), \
                    patch.object(p4_fixture, 'inventory', return_value=inventory()), \
                    patch.object(p4_fixture, 'run_workload', return_value=result), \
                    patch.object(p4_fixture, 'audit_measurements', return_value={} if mismatch else result):
                with self.assertRaisesRegex(BenchError, 'differs' if mismatch else 'unavailable'):
                    p4_fixture.run_fixture(Mock(), 'vela', self.profile, 'full', self.base, {}, self.base)
                self.assertFalse(read_json(destination / 'development-scope.json')['capture_and_pixel_audit'])
