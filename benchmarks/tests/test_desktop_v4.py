# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Private desktop evidence lifetimes and isolated control sessions."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import Mock, patch

import desktop_integration as private
from test_desktop_v2 import PROFILE, UID
from vela_bench import BenchError, desktop
from vela_bench.archive import atomic_json, read_json
from vela_bench.host import Layout


class PrivateEvidence(unittest.TestCase):
    def test_vela_bus_uses_the_private_profile_before_activating_services(self):
        inherited = {key: '/host' for key in ('HOME', 'XDG_CONFIG_HOME', 'XDG_CACHE_HOME', 'XDG_STATE_HOME',
                                              'XDG_DATA_HOME', 'XDG_RUNTIME_DIR', 'DBUS_SYSTEM_BUS_ADDRESS',
                                              'PIPEWIRE_REMOTE', 'WAYLAND_DISPLAY', 'DBUS_SESSION_BUS_ADDRESS')}
        inherited.update(VK_DRIVER_FILES='/fixture/radv.json', VELA_P3_DEFER_AUDIT='1')
        with (patch.dict(os.environ, inherited), patch.object(private, 'stop_owned'),
              patch.object(private.subprocess, 'Popen', return_value=Mock(wait=Mock(return_value=0))) as start):
            private.vela_private('motion')
        self.assertEqual(start.call_args.args[0][0], 'dbus-run-session')
        env = start.call_args.kwargs['env']
        self.assertNotEqual(env['HOME'], '/host')
        for key in ('XDG_CONFIG_HOME', 'XDG_CACHE_HOME', 'XDG_STATE_HOME', 'XDG_DATA_HOME', 'XDG_RUNTIME_DIR',
                    'PIPEWIRE_REMOTE'):
            self.assertEqual(Path(env[key]).parent, Path(env['HOME']))
        self.assertTrue(env['DBUS_SYSTEM_BUS_ADDRESS'].startswith('unix:path=' + env['HOME'] + '/'))
        self.assertNotIn('DBUS_SESSION_BUS_ADDRESS', env)
        self.assertNotIn('WAYLAND_DISPLAY', env)
        self.assertEqual(env['VK_DRIVER_FILES'], inherited['VK_DRIVER_FILES'])
        self.assertEqual(env['VELA_P3_DEFER_AUDIT'], '1')

    def test_isolated_socket_rejects_an_inherited_display_or_non_headless_vela(self):
        directory = Path('/private/evidence')
        env = {'XDG_RUNTIME_DIR':'/private/runtime', 'WAYLAND_DISPLAY':'wayland-0', 'WLR_BACKENDS':'headless'}
        with patch.object(Path, 'is_socket', return_value=True):
            self.assertEqual(private.private_socket(directory, 'vela', env), Path('/private/runtime/wayland-0'))
            for change in ({'WAYLAND_SOCKET':'3'}, {'WAYLAND_DISPLAY':'/other/wayland-0'}, {'WLR_BACKENDS':'drm'}):
                with self.subTest(change=change), self.assertRaisesRegex(BenchError, 'private compositor'):
                    private.private_socket(directory, 'vela', dict(env, **change))
            with self.assertRaisesRegex(BenchError, 'private compositor'):
                private.private_socket(directory, 'plasma', env)

    def test_private_mode_binds_actual_refresh_and_records_fixture_limits(self):
        outputs = [{'name':'HEADLESS-1','enabled':True,'scale':1,'modeWidth':1920,
                    'modeHeight':1080,'refreshMhz':59940}]
        scope = private.private_scope('vela','slow-apps',outputs,UID)
        self.assertEqual(scope['profile']['mode']['refresh_mhz'],59940)
        self.assertEqual(scope['cpu_load_max_cores'],2)
        self.assertFalse(scope['kernel_uinput'])
        self.assertFalse(scope['performance_comparison_available'])
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            atomic_json(root/'development-scope.json',scope)
            outputs[0]['refreshMhz'] = 60000
            atomic_json(root/'outputs.json',outputs)
            with self.assertRaisesRegex(RuntimeError,'saved output'):
                private.audit_private(root,'vela','slow-apps')

    def test_stalled_shell_does_not_skip_other_owned_cleanup(self):
        shell, activities = Mock(), Mock()
        shell.wait.side_effect = subprocess.TimeoutExpired('shell',3)
        with self.assertRaisesRegex(RuntimeError,'cleanup failed'):
            private.stop_owned([shell,activities])
        self.assertEqual(shell.wait.call_count,2)
        activities.wait.assert_called_once()

    def test_clean_kwin_exit_alone_cannot_pass_a_missing_child_result(self):
        process = Mock(pid=999999, wait=Mock(return_value=0))
        with (patch.dict(os.environ, {'VELA_P3_EVIDENCE':'', 'VELA_P3_KWIN':'/custom/kwin',
                                     'PIPEWIRE_REMOTE':'/host/audio', 'VK_DRIVER_FILES':'/fixture/radv.json',
                                     'VELA_P3_DBUS_RUN':'/custom/dbus-run-session',
                                     'VELA_KBUILDSYCOCA':'/custom/cache', 'VELA_PLASMASHELL':'/custom/shell'}),
              patch.object(private, 'prepare_tools'), patch.object(private.desktop, 'prepare_scene'),
              patch.object(private, 'activity_manager', return_value='/fixture/kactivitymanagerd'),
              patch.object(private.subprocess, 'Popen', return_value=process) as start, patch.object(private.os, 'killpg'),
              self.assertRaisesRegex(BenchError, 'controller-complete')):
            private.plasma('motion')
        self.assertEqual(start.call_args.args[0][:3], ['/custom/dbus-run-session', '--', '/custom/kwin'])
        self.assertEqual(start.call_args.kwargs['env']['VELA_PLASMASHELL'], '/custom/shell')
        self.assertEqual(start.call_args.kwargs['env']['VELA_KBUILDSYCOCA'], '/custom/cache')
        env = start.call_args.kwargs['env']
        self.assertEqual(env['VK_DRIVER_FILES'], '/fixture/radv.json')
        self.assertEqual(Path(env['PIPEWIRE_REMOTE']).parent, Path(env['XDG_RUNTIME_DIR']).parent)

    def test_motion_controller_starts_plasma_shell_and_counts_the_base_drag(self):
        services = [Mock(), Mock(poll=Mock(return_value=None))]
        result = {'base':{'actions':[{}]}, 'actions':[{}]*9}
        with (tempfile.TemporaryDirectory() as temporary, patch.object(private, 'private_socket'),
              patch.dict(os.environ, {'VELA_KACTIVITYMANAGERD':'/fixture/kactivitymanagerd',
                                      'VELA_PLASMASHELL':'/custom/shell','VELA_KBUILDSYCOCA':'/custom/cache'}),
              patch.object(private.subprocess, 'Popen', side_effect=services) as spawn,
              patch.object(private.subprocess, 'run') as cache, patch.object(private.time, 'sleep'),
              patch.object(private, 'tool'), patch.object(private, 'check', return_value=result),
              patch.object(private, 'stop_owned') as stop, patch('builtins.print')):
            private.plasma_child(temporary, 'motion')
            self.assertEqual([call.args[0] for call in spawn.call_args_list],
                             [['/fixture/kactivitymanagerd'], ['/custom/shell','--no-respawn']])
            self.assertEqual(cache.call_args.args[0], ['/custom/cache','--noincremental'])
            stop.assert_called_once_with(list(reversed(services)))
            self.assertEqual(read_json(Path(temporary)/'controller-complete.json')['actions'], 10)

    def test_private_export_skips_home_tools_and_symlinks(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            incoming, output = root/'evidence', root/'copied'
            layout = Layout(incoming)
            layout.home.mkdir(parents=True)
            layout.helper.parent.mkdir(parents=True)
            layout.helper.write_text('fixture')
            (incoming/'vela-desktop-link.png').symlink_to(layout.helper)
            selected = ['outputs.json', 'renderer.json', 'vela-desktop.json', 'vela-desktop-base.json', 'vela-desktop-load-explicit.jsonl',
                        'vela-desktop-window-drag-00.png', 'development-scope.json', 'controller-complete.json']
            for name in selected:
                (incoming/name).write_text('evidence')
            with patch.dict(os.environ, VELA_P3_EVIDENCE=str(output)):
                private.save_evidence(incoming, 'vela')
            self.assertEqual({p.name for p in output.iterdir()}, set(selected))

    def test_offline_private_audit_binds_session_target_profile_and_uid(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            scope = {'target':'vela', 'phase':'motion', 'uid':UID, 'physical_acceptance':False,
                     'input':'fixture', 'profile':PROFILE, 'real_user_manager':True}
            atomic_json(root/'development-scope.json', scope)
            with patch.object(desktop, 'audit_observation', return_value={'uid':UID}) as audit:
                private.audit_private(root, 'vela', 'motion')
                audit.assert_called_once_with(root,'vela',PROFILE,'motion')
                with self.assertRaisesRegex(RuntimeError,'scope'):
                    private.audit_private(root,'plasma','motion')
                audit.return_value = {'uid':UID+1}
                with self.assertRaisesRegex(RuntimeError,'UID'):
                    private.audit_private(root,'vela','motion')
