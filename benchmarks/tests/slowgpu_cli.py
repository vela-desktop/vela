#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Bounded native GPU workload startup/CLI; no GPU or display needed."""

from pathlib import Path
import socket
import subprocess
import sys
import unittest

TOOL=str(Path(sys.argv.pop(1)).resolve())

class Failures(unittest.TestCase):
    def test_help_and_invalid_arguments_before_display_connection(self):
        help_result = subprocess.run([TOOL, '--help'], env={}, capture_output=True, timeout=3)
        self.assertEqual(help_result.returncode, 0)
        self.assertIn(b'pending-after-client-flush-v1', help_result.stdout)
        self.assertIn(b'vulkan-driver-identity-v1', help_result.stdout)
        for args in (['150oops'],['nan'],['0'],['1001'],['--json'],['--until-stdin-eof'],
                     ['--desktop-load'],['--remap','--json','--until-stdin-eof'],
                     ['--desktop-load','--contention','--json','--until-stdin-eof'],
                     ['--desktop-load','--fullscreen','--json','--until-stdin-eof'],['--contention'],['5','--contention','--json','--until-stdin-eof'],
                     ['--contention','--implicit','--json','--until-stdin-eof'],['--timeout'],
                     ['--json','--until-stdin-eof','--timeout','0'],['--json','--until-stdin-eof','--timeout','241']):
            with self.subTest(args=args):
                result=subprocess.run([TOOL,*args],env={},capture_output=True,timeout=3)
                self.assertEqual(result.returncode, 2)
                self.assertNotIn(b'no Wayland compositor',result.stderr)

    def test_extended_deadline_is_accepted_before_display_connection(self):
        for timeout in ('230', '240'):
            result=subprocess.run([TOOL,'--json','--until-stdin-eof','--timeout',timeout],
                env={},capture_output=True,timeout=3)
            self.assertIn(b'no Wayland compositor',result.stderr)

    def test_deadline_includes_stalled_registry_exchange(self):
        for args in ([],['--fullscreen'],['--fullscreen','--implicit'],['--monolithic'],['--contention']):
            with self.subTest(args=args):
                client,server=socket.socketpair()
                with client,server:
                    result=subprocess.run([TOOL,'150','--json','--until-stdin-eof','--timeout','1',*args],
                        env={'WAYLAND_SOCKET':str(client.fileno())},pass_fds=(client.fileno(),),capture_output=True,timeout=4)
                self.assertEqual(result.returncode,124)
                self.assertIn(b'deadline expired',result.stderr)
                self.assertNotIn(b'"complete":true',result.stdout)

if __name__=='__main__':
    unittest.main()
