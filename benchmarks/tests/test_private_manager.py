# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Verify service argv and environment without connecting to a user manager."""
import os
from pathlib import Path
import subprocess
import sys
import unittest
from unittest.mock import patch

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
