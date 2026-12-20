# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Rootless cleanup tests with a simulated mount table and private temporary trees."""
import errno
from io import StringIO
import os
from pathlib import Path
import shutil
import signal
import subprocess
import tempfile
import unittest
from unittest.mock import Mock, call, patch

import private_runtime
import selftest


class PrivateRuntime(unittest.TestCase):
    def setUp(self):
        self.base = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.root = self.base / 'private'
        self.doc = self.root / 'runtime/doc'
        self.doc.mkdir(parents=True)
        self.original = self.root.lstat()
        self.mounts = self.enterContext(patch('private_runtime._mount_targets', return_value={Path('/')}))
        self.sleep = self.enterContext(patch('private_runtime.time.sleep'))

    def remove(self, timeout=1):
        private_runtime._remove_private_tree(self.root, self.original, timeout=timeout)

    def test_waits_until_portal_has_disappeared_before_touching_contents(self):
        (self.doc / 'sentinel').write_text('mounted')
        self.mounts.side_effect = [{Path('/'), self.doc}, {Path('/'), self.doc}, {Path('/')}]
        self.sleep.side_effect = lambda _: self.assertEqual((self.doc / 'sentinel').read_text(), 'mounted')
        self.remove()
        self.assertEqual(self.sleep.call_count, 2)
        self.assertFalse(self.root.exists())

    def test_live_mount_bind_mount_and_unknown_mount_table_block_all_removal(self):
        for mounts in ({Path('/'), self.root}, {Path('/'), self.doc}, {Path('/'), self.root / 'home'}, set()):
            self.mounts.return_value = mounts
            with self.subTest(mounts=mounts), self.assertRaisesRegex(RuntimeError, 'retained'):
                self.remove(timeout=0)
            self.assertTrue(self.doc.is_dir())

    def test_disconnected_readdir_rechecks_mounts_and_does_not_ignore_permission_errors(self):
        remove = shutil.rmtree
        denied = OSError(errno.ENOTCONN, 'Transport endpoint is not connected', str(self.doc))
        with patch.object(shutil, 'rmtree', side_effect=[denied, PermissionError()]) as call:
            call.avoids_symlink_attacks = True
            with self.assertRaises(PermissionError):
                self.remove()
            self.assertEqual((self.mounts.call_count, self.sleep.call_count, call.call_count), (2, 1, 2))
        def disconnected_once(path):
            if call.call_count == 1:
                raise denied
            return remove(path)
        with patch.object(shutil, 'rmtree', side_effect=disconnected_once) as call:
            call.avoids_symlink_attacks = True
            self.remove()
            self.assertFalse(self.root.exists())

    def test_replaced_directory_or_symlink_never_reaches_another_tree(self):
        self.root.rename(self.base / 'old')
        self.root.mkdir()
        with self.assertRaisesRegex(RuntimeError, 'Unsafe'):
            self.remove()
        self.root.rmdir()
        self.root.symlink_to(self.base / 'old')
        with self.assertRaisesRegex(RuntimeError, 'Unsafe'):
            self.remove()
        self.assertTrue(self.doc.is_dir())

    def test_nested_symlinks_are_unlinked_without_following_them(self):
        outside = self.base / 'outside'
        outside.mkdir()
        (outside / 'keep').write_text('safe')
        (self.doc / 'shortcut').symlink_to(outside)
        self.remove()
        self.assertFalse(self.root.exists())
        self.assertEqual((outside / 'keep').read_text(), 'safe')

    def test_controller_failure_and_cleanup_error_both_reach_the_log(self):
        self.mounts.return_value = set()
        log = StringIO()
        with patch('private_runtime.tempfile.mkdtemp', return_value=str(self.root)), patch('sys.stderr', log):
            with self.assertRaises(SystemExit) as caught:
                with private_runtime.private_directory(prefix='test-', controller=True):
                    raise ValueError('initial failure')
            self.assertEqual(caught.exception.code, os.EX_IOERR)
            self.assertIn('initial failure', log.getvalue())
            self.assertIn('Cannot verify private mounts', log.getvalue())
            with self.assertRaises(selftest.CleanupError):
                with private_runtime.private_directory(prefix='test-'):
                    pass
        self.assertTrue(self.doc.is_dir())

    def test_private_exit_code_blocks_supervisor_after_own_slice_is_stopped(self):
        env = {'VELA_SELFTEST_PRIVATE_BUS': '1', 'VELA_SELFTEST_SLICE': 'owned.slice',
               'XDG_RUNTIME_DIR': str(self.root)}
        with patch.object(selftest.subprocess, 'Popen') as launch, patch.object(selftest.os, 'killpg'), \
                patch.object(selftest, 'stop_slice') as stop:
            launch.return_value.wait.return_value = os.EX_IOERR
            with self.assertRaisesRegex(selftest.CleanupError, 'runtime cleanup failed'):
                selftest.execute(['controller'], self.base / 'test.log', env, 1)
            stop.assert_called_once()


class ControllerCleanup(unittest.TestCase):
    def setUp(self):
        self.process = Mock(pid=73)
        self.kill = self.enterContext(patch.object(selftest.os, 'killpg'))
        self.stop = self.enterContext(patch.object(selftest, 'stop_slice'))
        self.timeout = subprocess.TimeoutExpired('controller', 3)

    def test_unreaped_controller_still_stops_the_slice_and_blocks_later_cases(self):
        self.process.wait.side_effect = self.timeout
        with self.assertRaisesRegex(selftest.CleanupError, 'controller cleanup'):
            selftest.stop_controller(self.process, 'owned.slice', {})
        self.assertEqual(self.kill.call_args_list, [call(73, signal.SIGTERM), call(73, signal.SIGKILL)])
        self.stop.assert_called_once_with('owned.slice', {})

    def test_failed_signal_also_releases_independent_instruments(self):
        self.kill.side_effect = PermissionError()
        with self.assertRaises(selftest.CleanupError):
            selftest.stop_controller(self.process, 'owned.slice', {})
        self.stop.assert_called_once_with('owned.slice', {})

    def test_group_disappearing_before_kill_still_requires_a_successful_wait(self):
        self.kill.side_effect = [None, ProcessLookupError()]
        self.process.wait.side_effect = [self.timeout, 0]
        selftest.stop_controller(self.process, 'owned.slice', {})
        self.assertEqual(self.process.wait.call_args_list, [call(timeout=5), call(timeout=3)])
        self.stop.assert_called_once_with('owned.slice', {})

    def test_successful_wait_cannot_hide_a_slice_cleanup_error(self):
        self.stop.side_effect = selftest.CleanupError('slice unavailable')
        with self.assertRaisesRegex(selftest.CleanupError, 'slice unavailable'):
            selftest.stop_controller(self.process, 'owned.slice', {})
