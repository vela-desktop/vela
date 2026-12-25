# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Compositor renderer receipts, with no display, session bus or graphics driver."""
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import Mock, patch

import desktop_integration
import p4_fixture
import private_renderer as renderer
import private_resources
import session_integration
from vela_bench import BenchError, resources
from vela_bench.archive import atomic_json

VELA = ('[INFO] Vela renderer: Virtio-GPU Venus (RADV Example) (/dev/dri/renderD129)\n'
        '[INFO] Venus: OpenGL clients use Zink on Vulkan (MESA_LOADER_DRIVER_OVERRIDE=zink)\n'
        'Other diagnostic /home/other/data\n')
KWIN = ('Compositing\nCompositing Type: OpenGL\nOpenGL vendor string: Mesa\n'
        'OpenGL renderer string: virgl (Example)\nOpenGL version string: 4.6 (Core Profile) Mesa 26.0\n'
        'OpenGL shading language version string: 4.60\nOther setting: /home/other/data\n')


class Renderer(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.runtime = self.root / 'runtime'
        self.env = {'WAYLAND_DISPLAY': 'wayland-session-selftest', 'XDG_RUNTIME_DIR': str(self.runtime),
                    'DBUS_SESSION_BUS_ADDRESS': 'unix:path=/tmp/dbus-X12345,guid=' + '1' * 32,
                    'UNRELATED': 'private'}
        self.session = Mock()
        self.session.log_text.return_value = VELA
        self.session.process.poll.return_value = None
        self.session.state.return_value = {'outputs': []}
        self.socket = self.enterContext(patch.object(Path, 'is_socket', return_value=True))
        self.run = self.enterContext(patch.object(subprocess, 'run'))
        self.run.return_value = self.reply(KWIN)

    @staticmethod
    def reply(text):
        return Mock(returncode=0, stdout=json.dumps({'type': 's', 'data': [text]}).encode())

    def reopen(self, target, receipt):
        renderer.save(self.root, target, receipt)
        raw = (self.root / 'renderer.json').read_text()
        self.assertNotIn('/home/other', raw)
        self.assertNotIn('dbus-X', raw)
        self.assertNotIn('shading language', raw)
        with patch.object(subprocess, 'run', side_effect=AssertionError('unexpected bus during audit')):
            return renderer.audit(self.root, target)

    def test_vela_selected_node_and_separate_client_override(self):
        data = self.reopen('vela', renderer.vela(self.session))
        self.assertEqual(data, {'schema': 1, 'source': 'vela-session-log', 'target': 'vela',
            'status': 'observed', 'renderer': 'Virtio-GPU Venus (RADV Example)',
            'render_node': '/dev/dri/renderD129', 'client_gl_override': 'zink'})
        self.session.log_text.return_value = (
            '[INFO] Vela renderer: AMD Radeon RX 560 Series (RADV POLARIS11) (/dev/dri/renderD128)\n'
            '[INFO] AMD native context: OpenGL clients use Zink on Vulkan (MESA_LOADER_DRIVER_OVERRIDE=zink)\n')
        data = self.reopen('vela', renderer.vela(self.session))
        self.assertEqual(data, {'schema': 1, 'source': 'vela-session-log', 'target': 'vela',
            'status': 'observed', 'renderer': 'AMD Radeon RX 560 Series (RADV POLARIS11)',
            'render_node': '/dev/dri/renderD128', 'client_gl_override': 'zink'})
        self.session.log_text.return_value = '\x1b[34m[INFO] Vela renderer: GPU (/dev/dri/renderD128)\x1b[0m'
        data = self.reopen('vela', renderer.vela(self.session))
        self.assertEqual(data['renderer'], 'GPU')
        self.assertNotIn('client_gl_override', data)
        self.run.assert_not_called()

    def test_vela_unavailable_or_ambiguous_evidence_is_never_guessed(self):
        for text, reason in ((renderer.ZINK, 'renderer-unavailable'),
                             (VELA + 'Vela renderer: Other (/dev/dri/renderD128)', 'ambiguous-renderer'),
                             (VELA + '[INFO] AMD native context: OpenGL clients use Zink on Vulkan\n',
                              'ambiguous-renderer'),
                             ('Vela renderer: GPU (/home/other/data)', 'invalid-renderer-field')):
            self.session.log_text.return_value = text
            data = self.reopen('vela', renderer.vela(self.session))
            self.assertEqual((data['status'], data['reason']), ('unsupported', reason))
            self.assertNotIn('renderer', data)
        self.session.log_text.side_effect = OSError('private details')
        self.assertEqual(renderer.vela(self.session)['reason'], 'session-log-unavailable')

    def test_kwin_queries_only_the_running_compositor_and_keeps_only_gl_fields(self):
        for socket in (*renderer.KWIN_SOCKETS, str(self.runtime / 'wayland-private-p3')):
            data = self.reopen('plasma', renderer.kwin(dict(self.env, WAYLAND_DISPLAY=socket), self.runtime))
            self.assertEqual(data, {'schema': 1, 'source': 'org.kde.KWin.supportInformation', 'target': 'plasma',
                'status': 'observed', 'renderer': 'virgl (Example)', 'gl_vendor': 'Mesa',
                'gl_version': '4.6 (Core Profile) Mesa 26.0', 'compositing_type': 'OpenGL'})
            command, kwargs = self.run.call_args.args[0], self.run.call_args.kwargs
            self.assertEqual(command[-5:], ['call', 'org.kde.KWin', '/KWin', 'org.kde.KWin', 'supportInformation'])
            self.assertIn('--address=' + self.env['DBUS_SESSION_BUS_ADDRESS'], command)
            self.assertIn('--auto-start=no', command)
            self.assertNotIn('UNRELATED', kwargs['env'])
            self.assertEqual(kwargs['stderr'], subprocess.DEVNULL)
            self.assertLessEqual(kwargs['timeout'], 5)

    def test_no_fallback_to_login_bus_or_other_displays(self):
        for changed in ({'DBUS_SESSION_BUS_ADDRESS': ''}, {'DBUS_SESSION_BUS_ADDRESS': 'unix:path=/run/user/1000/bus'},
                        {'DBUS_SESSION_BUS_ADDRESS': 'unix:path=/tmp/dbus-fake;autolaunch:'},
                        {'DBUS_SESSION_BUS_ADDRESS': 'tcp:host=remote'}, {'WAYLAND_DISPLAY': 'wayland-0'},
                        {'WAYLAND_DISPLAY': '/other/wayland-private-p3'},
                        {'WAYLAND_SOCKET': '4'}, {'XDG_RUNTIME_DIR': '/run/user/1000'}):
            with self.subTest(changed=changed):
                result = renderer.kwin(dict(self.env, **changed), self.runtime)
                self.assertEqual(result['reason'], 'private-session-unverified')
        self.socket.return_value = False
        self.assertEqual(renderer.kwin(self.env, self.runtime)['status'], 'unsupported')
        self.run.assert_not_called()

    def test_missing_dbus_tools_errors_and_malformed_replies_have_explicit_reasons(self):
        for reply, reason in ((FileNotFoundError(), 'busctl-unavailable'),
                              (subprocess.TimeoutExpired('command', 4), 'kwin-support-timeout'),
                              (Mock(returncode=1), 'kwin-support-unavailable'),
                              (Mock(returncode=0, stdout=b'no json'), 'invalid-support-reply'),
                              (Mock(returncode=0, stdout=b'{"type":"s","data":[]}'), 'invalid-support-reply'),
                              (self.reply('Vulkan load device: other'), 'renderer-unavailable'),
                              (self.reply(KWIN + 'OpenGL renderer string: GPU'), 'ambiguous-renderer'),
                              (self.reply('OpenGL renderer string: /home/other/data'), 'invalid-renderer-field')):
            with self.subTest(reason=reason):
                self.run.side_effect = [reply]
                result = self.reopen('plasma', renderer.kwin(self.env, self.runtime))
                self.assertEqual((result['status'], result['reason']), ('unsupported', reason))
                self.assertNotIn('renderer', result)

    def test_replay_rejects_mixed_sources_extra_fields_and_unfiltered_text(self):
        raw = renderer.vela(self.session)
        for changed in ({'target': 'plasma'}, {'source': renderer.SOURCES['plasma']}, {'schema': True},
                        {'lines': []}, {'lines': raw['lines'] + ['Extra setting: /home/other/data']},
                        {'lines': [VELA]}, {'renderer': 'other'}, {'status': 'unsupported'},
                        {'status': 'unsupported', 'reason': 'kwin-support-timeout'}):
            atomic_json(self.root / 'renderer.json', dict(raw, **changed))
            with self.subTest(changed=changed), self.assertRaises(BenchError):
                renderer.audit(self.root, 'vela')
        renderer.save(self.root, 'vela', raw)
        with self.assertRaises(BenchError):
            renderer.audit(self.root, 'plasma')
        (self.root / 'renderer.json').rename(self.root / 'copy')
        (self.root / 'renderer.json').symlink_to('copy')
        with self.assertRaises(BenchError):
            renderer.audit(self.root, 'vela')

    def test_optional_private_controllers_record_before_the_workload_only_with_evidence(self):
        # Stop at the next setup step to exercise the real controller wiring.
        with (patch.object(session_integration, 'private_socket'), patch.object(desktop_integration, 'private_socket'),
              patch.object(session_integration, 'Layout', side_effect=RuntimeError('stop')),
              patch.object(desktop_integration, 'private_scope', side_effect=RuntimeError('stop')),
              patch.object(subprocess, 'check_output', return_value='[]')):
            for enabled in (False, True):
                for target in ('vela', 'plasma'):
                    env = dict(self.env, VELA_RECORD_RENDERER='1' if enabled else '0')
                    destination = 'requested' if enabled else ''
                    with patch.dict(os.environ, VELA_SELFTEST_EVIDENCE=destination, VELA_P3_EVIDENCE=destination):
                        for label in ('session', 'desktop'):
                            folder = self.root / f'{label}-{target}-{enabled}'
                            folder.mkdir()
                            with self.assertRaisesRegex(RuntimeError, 'stop'):
                                if label == 'session':
                                    session_integration.check(target, folder, env, session=self.session)
                                else:
                                    desktop_integration.check(env, target, folder, 'motion', session=self.session)
                            self.assertEqual((folder / 'renderer.json').exists(), enabled)
                            if enabled:
                                self.assertEqual(renderer.audit(folder, target)['status'], 'observed')
                if not enabled:
                    self.run.assert_not_called()

    def test_p4_both_controllers_keep_renderer_even_after_an_instrument_failure(self):
        owned = 'vela_selftest_' + '1' * 32 + '.slice'
        group = resources.accounting_cgroup(1001, owned)
        receipt = renderer.vela(self.session)
        with (patch.object(p4_fixture, 'inventory', side_effect=RuntimeError('stop')),
              patch('private_manager.prepare_tools', side_effect=RuntimeError('stop')),
              patch.object(os, 'getuid', return_value=1001), patch.object(os, 'geteuid', return_value=1001)):
            for phase in ('scaling', 'resources'):
                folder = self.root / phase
                with patch.dict(os.environ, VELA_P4_EVIDENCE=str(folder), VELA_SELFTEST_SLICE=owned):
                    with self.assertRaisesRegex(RuntimeError, 'stop'):
                        if phase == 'scaling':
                            p4_fixture.run_fixture(Mock(), 'vela', {}, 'full', self.root, {}, self.root, renderer=receipt)
                        else:
                            with patch.object(Path, 'read_text', return_value=group + '/controller.scope'):
                                private_resources.run_resources('vela', {}, {}, self.root, self.root, [], renderer=receipt)
                self.assertEqual(renderer.audit(folder, 'vela')['render_node'], '/dev/dri/renderD129')
