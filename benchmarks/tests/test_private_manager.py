# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Verify service argv and environment without connecting to a user manager."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import MagicMock, call, patch

from private_manager import PrivateManager
from vela_bench.diagnostics import user_command
from vela_bench.host import Layout


class PrivateUnits(unittest.TestCase):
    def setUp(self):
        self.slice = 'vela_selftest_' + '1' * 32 + '.slice'
        self.enterContext(patch.dict(os.environ, VELA_SELFTEST_SLICE=self.slice))
        self.enterContext(patch.object(os, 'geteuid', return_value=1001))
        self.enterContext(patch.object(PrivateManager, 'native'))
        self.layout = Layout(Path('/private/fixture'))
        self.record = {'uid': os.getuid(), 'gid': os.getgid()}
        self.env = {'HOME': '/private/home', 'PATH': '/usr/bin:/bin', 'LANG': 'C.UTF-8',
                    'XDG_RUNTIME_DIR': '/private/runtime', 'WAYLAND_DISPLAY': 'wayland-private',
                    'DBUS_SESSION_BUS_ADDRESS': 'unix:path=/private/bus',
                    'DBUS_SYSTEM_BUS_ADDRESS': 'unix:path=/private/no-system-bus',
                    'PIPEWIRE_REMOTE': '/private/no-pipewire', 'LD_LIBRARY_PATH': '/fixture/$ORIGIN/lib',
                    'VK_DRIVER_FILES': '/private/fixture driver.json', 'QT_QPA_PLATFORM': 'wayland'}

    def test_only_explicit_settings_reach_the_service_after_manager_inheritance(self):
        inherited = {'DISPLAY': ':99', 'WAYLAND_SOCKET': '17', 'QT_SCALE_FACTOR': '4', 'VK_LAYER_PATH': '/ambient',
                     'MESA_LOADER_DRIVER_OVERRIDE': 'ambient', 'DBUS_SESSION_BUS_ADDRESS': 'unix:path=/ambient/bus',
                     'PIPEWIRE_REMOTE': 'ambient'}
        for override in (None, '', 'zink'):
            private = dict(self.env)
            if override is not None:
                private['MESA_LOADER_DRIVER_OVERRIDE'] = override
            manager = PrivateManager(dict(private, VELA_P4_EVIDENCE='/fixture/evidence',
                                          WAYLAND_SOCKET='17', UNRELATED='excluded'), self.layout)
            command = manager.mapped(user_command(self.record, self.layout, 'measurement', ['/usr/bin/env']))
            self.assertIn('--slice=' + self.slice, command)
            self.assertIn('--expand-environment=no', command)
            self.assertIn('--property=NoNewPrivileges=yes', command)
            self.assertFalse(any(arg.startswith('--setenv=') for arg in command))
            self.assertNotEqual(manager.control_env['DBUS_SESSION_BUS_ADDRESS'], private['DBUS_SESSION_BUS_ADDRESS'])
            # Run just "env -i ... env" locally with a synthetic inherited
            # environment. No display client, systemd or D-Bus is involved.
            inner = command[command.index('/usr/bin/env'):]
            self.assertEqual(inner[:2], ['/usr/bin/env', '-i'])
            self.assertEqual(inner[-1], '/usr/bin/env')
            raw = subprocess.check_output(inner, env=inherited, text=True)
            self.assertEqual(dict(line.split('=', 1) for line in raw.splitlines()), private)

    def test_capture_and_cpu_affinity_wrappers_are_inside_the_clean_environment(self):
        manager = PrivateManager(self.env, self.layout)
        capture = manager.mapped(user_command(self.record, self.layout, 'capture',
            ['/usr/bin/python3', '-I', str(self.layout.helper), '_capture', 'plasma', 'Virtual-0', '--one']))
        self.assertLess(capture.index('-i'), capture.index(sys.executable))
        self.assertEqual(Path(capture[-5]).name, 'capture_entry.py')
        self.assertEqual(capture[-4:], [str(self.layout.root), 'plasma', 'Virtual-0', '--one'])
        with patch.object(os, 'sched_getaffinity', return_value={9, 3, 5}):
            cpu = manager.mapped(user_command(self.record, self.layout, 'producer', ['/fixture/vela-bench-cpuload']))
        self.assertEqual(cpu[-4:], ['taskset', '-c', '3,5', '/fixture/vela-bench-cpuload'])

    def test_unit_control_and_nongraphical_fixture_commands_stay_separate(self):
        control = ['/usr/bin/systemctl', '--user', 'stop', 'vela-benchmark-scene.service']
        command = user_command(self.record, self.layout, 'scene', ['/usr/bin/true'])
        manager = PrivateManager(self.env, self.layout)
        mapped = manager.mapped(command[:command.index('/usr/bin/systemd-run')] + control)
        self.assertEqual(mapped, [*control[:-1], manager.prefix + 'scene.service'])
        self.assertNotIn('/usr/bin/env', PrivateManager().mapped(command))


class FixtureCleanup(unittest.TestCase):
    """Interrupt each standalone fixture before it completes the measurement."""

    def setUp(self):
        repository = MagicMock()
        self.enterContext(patch.dict(sys.modules, {'gi.repository': repository}))
        self.enterContext(patch.object(sys, 'path', sys.path.copy()))
        self.connection = repository.Gio.DBusConnection.new_for_address_sync.return_value
        self.enterContext(patch.object(os, 'getuid', return_value=1001))
        self.run = self.enterContext(patch.object(subprocess, 'run'))
        self.ok = subprocess.CompletedProcess([], 0)
        self.timeout = subprocess.TimeoutExpired('systemctl', 8)

    def test_vt_stop_timeout_still_closes_bus_removes_templates_and_reloads(self):
        import vt_integration
        root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.run.side_effect = [RuntimeError('initial reload failed'), self.timeout, self.ok,
                                self.ok, self.ok, self.ok]
        with patch.object(vt_integration, 'Path', return_value=root), self.assertRaises(subprocess.TimeoutExpired):
            vt_integration.main()
        self.assertEqual([c.args[0][2] for c in self.run.call_args_list],
                         ['daemon-reload', 'stop', 'stop', 'daemon-reload', 'reset-failed', 'reset-failed'])
        self.connection.close_sync.assert_called_once_with(None)
        self.assertEqual(list((root / '1001/systemd/user').iterdir()), [])

    def test_manager_stop_timeout_still_resets_unit_and_releases_reference(self):
        import manager_integration
        self.run.side_effect = [self.ok, RuntimeError('show failed'), self.timeout, self.ok]
        with self.assertRaises(subprocess.TimeoutExpired):
            manager_integration.main()
        self.assertEqual([c.args[0][2] for c in self.run.call_args_list[-2:]], ['stop', 'reset-failed'])
        self.assertEqual([c.args[3] for c in self.connection.call_sync.call_args_list], ['RefUnit', 'UnrefUnit'])
        self.connection.close_sync.assert_called_once_with(None)

    def test_resource_stop_timeout_still_terminates_and_reaps_the_launch_client(self):
        import resource_integration
        self.run.side_effect = self.timeout
        with patch.object(subprocess, 'Popen') as launch:
            process = launch.return_value
            process.stdout.readline.side_effect = RuntimeError('measurement failed')
            process.poll.return_value = None
            process.communicate.side_effect = [subprocess.TimeoutExpired('systemd-run', 3), (b'', b'')]
            with self.assertRaises(subprocess.TimeoutExpired):
                resource_integration.main()
        process.terminate.assert_called_once_with()
        process.kill.assert_called_once_with()
        self.assertEqual(process.communicate.call_args_list, [call(timeout=3), call(timeout=3)])
