# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Private desktop discovery and per-client environment regressions."""
import os
from pathlib import Path
import shutil
import tempfile
import unittest
from unittest.mock import Mock, patch

import desktop_integration
import p4_integration
import selftest


class PrivateDesktops(unittest.TestCase):
    def test_activity_manager_searches_system_libexec_directories(self):
        which = shutil.which
        with tempfile.TemporaryDirectory() as root:
            def search(name, *, path):
                paths = [root + directory for directory in path.split(os.pathsep)]
                return which(name, path=os.pathsep.join(paths))

            with patch.object(shutil, 'which', side_effect=search):
                with self.assertRaises(FileNotFoundError):
                    desktop_integration.activity_manager()
                for directory in ('usr/libexec', 'usr/lib'):
                    with self.subTest(directory=directory):
                        binary = Path(root) / directory / 'kactivitymanagerd'
                        binary.parent.mkdir(parents=True)
                        binary.touch(mode=0o755)
                        self.assertEqual(desktop_integration.activity_manager(), str(binary))
                        binary.unlink()

    def test_only_venus_corpus_clients_inherit_zink_by_default(self):
        key = 'MESA_LOADER_DRIVER_OVERRIDE'
        for log, original, expected in (
            ('Venus: OpenGL clients use Zink on Vulkan', {}, 'zink'),
            ('Venus: OpenGL clients use Zink on Vulkan', {key: ''}, ''),
            ('Vela renderer: RADV', {}, None),
        ):
            with self.subTest(log=log, original=original):
                session = Mock(client_env=original.copy())
                session.log_text.return_value = log
                session.wait_for_log.return_value = ':7'
                env = p4_integration.corpus_environment(session)
                self.assertEqual(env.get(key), expected)
                self.assertEqual(env['DISPLAY'], ':7')
                self.assertEqual(session.client_env, original)

    def test_both_scaling_cases_save_evidence(self):
        cases = {name: env for name, _, _, env in selftest.cases('full', Path('build'))}
        for desktop in ('vela', 'plasma'):
            self.assertEqual(cases['p4-' + desktop]['VELA_P4_EVIDENCE'], 'evidence')
