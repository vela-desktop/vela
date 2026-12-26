# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import Mock, call, patch

from test_conditions import plasma
from test_corpus import inventory
from test_interactions import transcript
from vela_bench import BenchError, corpus, interactions, pilot, pixels, platform_workloads as work
from vela_bench.conditions import desired_profile
from vela_bench.host import Layout
from vela_bench.input_isolation import PARK_COMMAND


class SessionGuards(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.layout = Layout(Path(directory.name))
        self.tty = self.layout.path('sys/class/tty/tty0/active')
        self.tty.parent.mkdir(parents=True)
        self.tty.write_text('tty9\n')
        self.guard = Mock()
        self.host = Mock()
        self.keyboard = self.host.spawn.return_value
        self.record = dict(uid=1001, gid=1001, before_input=self.check,
                           output_identities={'DP-1': 'original', 'HDMI-A-1': 'secondary'})
        self.profile = desired_profile(plasma())

    def check(self):
        pilot.check_input_target(self.guard, 9, self.layout)

    def switch(self, *args):
        self.tty.write_text('tty1\n')

    def test_scaling_keeps_space_for_recovery_even_when_crops_fill_the_disk(self):
        image = self.layout.root / 'capture.png'
        crop = self.layout.root / 'crop.png'
        with patch.object(pixels.shutil, 'disk_usage') as usage:
            usage.return_value.free = 2 * pixels.CAPTURE_LIMIT - 1
            with self.assertRaisesRegex(BenchError, 'space'):
                pixels.require_capture_space(self.layout.root)
            usage.return_value.free = 2 * pixels.CAPTURE_LIMIT
            pixels.require_capture_space(self.layout.root)
            pixels.save_capture(image, b'image')
            usage.return_value.free = pixels.CAPTURE_LIMIT + 3
            with self.assertRaisesRegex(BenchError, 'space'):
                pixels.save_capture(crop, b'crop', crop=True)
        self.assertEqual(image.read_bytes(), b'image')
        self.assertFalse(crop.exists())

    def test_scaling_checks_identity_before_each_write_including_restore(self):
        expected = self.record['output_identities']
        for scale in (1.25, 1.0):
            outputs = self.profile['outputs']
            outputs[0]['scale'] = scale
            with self.subTest(scale=scale), patch.object(work, 'query_outputs', return_value=outputs), \
                    patch.object(work, 'output_identities', return_value=dict(expected, **{'DP-1': 'replacement'})), \
                    self.assertRaisesRegex(BenchError, 'monitor identities'):
                work.apply_outputs(self.host, self.record, Layout(), 'plasma', outputs)
        self.host.run.assert_not_called()

    def test_mode_loss_and_vt_change_block_writes(self):
        current = plasma()
        with patch.object(work, 'query_outputs', return_value=current), \
                patch.object(work, 'output_identities', return_value=self.record['output_identities']):
            current[0]['modes'][0]['refresh_mhz'] = 120000
            with self.assertRaisesRegex(BenchError, 'mode/refresh'):
                work.apply_outputs(self.host, self.record, Layout(), 'vela', self.profile['outputs'])
            current[0]['modes'][0]['refresh_mhz'] = 60000
            self.switch()
            with self.assertRaisesRegex(BenchError, 'active benchmark VT'):
                work.apply_outputs(self.host, self.record, Layout(), 'vela', self.profile['outputs'])
        self.host.run.assert_not_called()

    def test_hotplug_during_apply_invalidates_readback(self):
        outputs = self.profile['outputs']
        with patch.object(work, 'query_outputs', return_value=outputs), \
                patch.object(work, 'output_identities', side_effect=[self.record['output_identities'], {}]), \
                self.assertRaisesRegex(BenchError, 'during scaling'):
            work.apply_outputs(self.host, self.record, Layout(), 'plasma', outputs)
        self.host.run.assert_called_once()
        self.guard.check.assert_called_once()

    def test_vt_lost_during_display_apply_prevents_parking(self):
        with patch.object(work, 'Lines') as lines, patch.object(work.time, 'sleep'), \
                patch.object(work, 'apply_outputs', side_effect=self.switch), \
                patch.object(work, 'stop_process'), patch.object(work, 'stop_instrument'):
            lines.return_value.next.return_value = transcript()['keyboard_ready']
            with self.assertRaisesRegex(BenchError, 'active benchmark VT'):
                work.run_scaling(self.host, self.record, self.layout.root, 'vela', self.layout,
                                 self.profile, self.check, None, {})
        self.keyboard.stdin.write.assert_not_called()

    def test_corpus_checks_vt_after_settling_before_restore(self):
        record = dict(self.record, corpus_inventory=inventory())
        keyboard = Mock()
        keys = Mock()
        keys.next.side_effect = [{}, {}, AssertionError('Sent restore after losing the VT')]
        with patch.object(work, 'apply_outputs'), patch.object(work, 'STATES', ('restored',)), \
                patch.object(corpus, 'Lines') as lines, patch.object(corpus, 'stop_process'), \
                patch.object(corpus, 'stop_instrument'), patch.object(corpus, 'settle') as settle:
            lines.return_value.next.return_value = {}
            settle.side_effect = lambda process, source, step, **kw: self.switch() if step == 'action' else None
            with self.assertRaisesRegex(BenchError, 'active benchmark VT'):
                corpus.run(self.host, record, self.layout.root, 'vela', self.layout,
                           self.profile, self.check, None, {}, keyboard, keys, None)
        self.assertEqual(keyboard.stdin.write.call_args_list, [call((PARK_COMMAND+'\n').encode()), call(b'maximize\n')])

    def test_interaction_stops_on_vt_change_between_samples(self):
        source = transcript()
        first = source['actions'][0]
        keys = Mock()
        keys.next.return_value = first['injection']
        failure = self.layout.root / 'failure.json'

        def settled(lines, operation, profile, after):
            if after:
                self.switch()
                return first['pattern']
            return source['initial']

        with patch.object(interactions, 'Lines') as lines, patch.object(interactions, 'settled', settled), \
                patch.object(interactions.time, 'monotonic_ns', return_value=1), patch.object(interactions.time, 'sleep'):
            lines.return_value.records = source['pattern_events'][:2]
            with self.assertRaisesRegex(BenchError, 'active benchmark VT'):
                interactions.run(None, self.keyboard, 'vela', self.profile, source['keyboard_ready'],
                                 keys, failure, self.check)
        self.keyboard.stdin.write.assert_called_once_with(b'maximize\n')
        self.assertEqual(len(json.loads(failure.read_text())['completed_actions']), 1)
