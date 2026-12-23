# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Interrupt the controller at each boundary of a simulated PID 1 handoff."""

from contextlib import ExitStack, redirect_stderr, redirect_stdout
import errno
import io
from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

from vela_bench import pilot
from vela_bench.archive import atomic_json, read_json
from vela_bench.host import Layout, PILOT_UNIT, control_lock


class PilotHandoff(unittest.TestCase):
    def setUp(self):
        stack = ExitStack()
        self.addCleanup(stack.close)
        self.layout = Layout(Path(stack.enter_context(tempfile.TemporaryDirectory())))
        self.run_id = 'a' * 32
        self.directory = self.layout.base / 'pilots' / self.run_id
        self.directory.parent.mkdir(parents=True)
        self.active = self.layout.base / 'active.json'
        self.host = Mock()
        self.host.pids.return_value = []
        self.host.run.side_effect = self.operation
        self.commands = []
        self.interrupt = None
        self.stop_stage = 'failed'

        def replace(name, **kwargs):
            return stack.enter_context(patch.object(pilot, name, **kwargs))

        replace('load_setup', return_value={'uid': 1001, 'files': {}})
        replace('require_current_home_isolation')
        replace('resolve_targets', return_value={'vela': {}})
        replace('autostart_inventory', return_value=[])
        replace('tty_preconditions', return_value={'origin_vt': 2, 'target_vt': 4})
        replace('check_account', return_value=SimpleNamespace(pw_uid=1001))
        replace('logind_sessions', return_value=[])
        replace('trusted')
        replace('Path').return_value.read_text.return_value = 'mock-boot'
        replace('time').monotonic.return_value = 1
        pilot.time.sleep.side_effect = AssertionError('unexpected polling')
        self.inactive = replace('require_workers_stopped')
        self.recover = replace('recover', side_effect=self.recover_stopped)
        stack.enter_context(redirect_stdout(io.StringIO()))

    def state(self):
        return read_json(self.directory / 'state.json')

    def finish(self, stage):
        errors = ['restoration failed'] if stage == 'cleanup-failed' else []
        pilot.update(self.directory, self.state(), stage, result='failed', cleanup_errors=errors)

    def recover_stopped(self, host, layout, *, expected_run_id):
        self.inactive.assert_called_once_with(host)
        self.assertEqual(self.commands[-1], 'stop')
        self.assertEqual(expected_run_id, self.run_id)
        with control_lock(layout):
            self.finish('failed')

    def operation(self, argv, **kwargs):
        self.assertEqual(argv[0], 'systemctl')
        command = argv[1]
        self.commands.append(command)
        if command == 'show':
            self.assertEqual(argv[2], 'display-manager.service')
            return SimpleNamespace(stdout='active')
        self.assertEqual(argv[-1], PILOT_UNIT)
        if command == self.interrupt:
            self.assertEqual(read_json(self.active), {'run_id': self.run_id})
            self.assertEqual(self.state()['stage'], 'queued')
            raise KeyboardInterrupt
        if command == 'stop':
            # ExecStopPost needs this same lock, even on a failed start.
            with control_lock(self.layout):
                if self.interrupt == 'start':
                    self.assertTrue(self.state()['operator_cancelled'])
                    self.assertEqual(self.state()['stage'], 'restoring')
                if self.stop_stage:
                    self.finish(self.stop_stage)
        else:
            self.assertIn(command, ('reset-failed', 'start'))

    def cancel(self, **options):
        try:
            status = pilot.begin(self.host, ['vela'], layout=self.layout, countdown=False, assume_yes=True,
                                 run_id=self.run_id, campaign_run_id='c' * 32, **options)
        except KeyboardInterrupt:
            self.fail("KeyboardInterrupt escaped the pilot before supervised cancellation")
        self.assertEqual(status, 130)

    def test_ctrl_c_while_publishing_pointer_leaves_no_launchable_request(self):
        def publish(path, data):
            atomic_json(path, data)
            if path == self.active:
                raise KeyboardInterrupt

        with patch.object(pilot, 'atomic_json', side_effect=publish):
            self.cancel()
        self.assertEqual(self.commands, ['show'])
        self.assertEqual(self.state()['stage'], 'cancelled')
        self.recover.assert_not_called()

    def test_ctrl_c_before_start_revokes_queue_without_stopping_a_unit(self):
        self.interrupt = 'reset-failed'
        self.cancel()
        self.assertEqual(self.commands, ['show', 'reset-failed'])
        self.assertEqual(self.state()['stage'], 'cancelled')
        self.assertTrue(self.state()['operator_cancelled'])
        self.recover.assert_not_called()

    def test_ctrl_c_during_start_stops_after_unlock_and_waits_for_cleanup(self):
        self.interrupt = 'start'
        self.cancel()
        self.assertEqual(self.commands, ['show', 'reset-failed', 'start', 'stop'])
        self.assertEqual(self.state()['stage'], 'failed')
        self.recover.assert_not_called()

    def interrupt_with_full_disk(self, operation, *, stderr_full=False):
        self.interrupt = 'start'
        original = getattr(pilot, operation)

        def write(path, data):
            if data.get('stage', data.get('event')) == 'restoring':
                # The worker may still see a queued state if the atomic
                # replacement failed. Stopping it must not depend on that write.
                self.interrupt = None
                raise OSError(errno.ENOSPC, 'disk full')
            original(path, data)

        errors = io.StringIO()
        if stderr_full:
            errors = Mock()
            errors.write.side_effect = OSError(errno.ENOSPC, 'disk full')
        with patch.object(pilot, operation, side_effect=write), redirect_stderr(errors):
            self.cancel()
        if not stderr_full:
            self.assertIn('disk full', errors.getvalue())
        self.assertEqual(self.commands, ['show', 'reset-failed', 'start', 'stop'])
        self.assertEqual(self.state()['stage'], 'failed')

    def test_ctrl_c_during_start_stops_even_when_state_write_fails(self):
        self.interrupt_with_full_disk('atomic_json')

    def test_ctrl_c_during_start_stops_even_when_journal_write_fails(self):
        self.interrupt_with_full_disk('append_event')

    def test_ctrl_c_recovers_without_stop_post_even_when_stderr_is_full(self):
        self.stop_stage = None
        self.interrupt_with_full_disk('atomic_json', stderr_full=True)
        self.recover.assert_called_once_with(self.host, self.layout, expected_run_id=self.run_id)

    def test_cancelled_start_job_without_stop_post_recovers_only_the_owned_run(self):
        self.interrupt = 'start'
        self.stop_stage = None
        self.cancel()
        self.recover.assert_called_once_with(self.host, self.layout, expected_run_id=self.run_id)
        self.assertEqual(self.state()['stage'], 'failed')

    def test_ctrl_c_after_unlock_before_first_poll_handles_cleanup_failure(self):
        def notify(message, **kwargs):
            if message.startswith('Pilot evidence:'):
                raise KeyboardInterrupt

        self.stop_stage = 'cleanup-failed'
        with patch.object(pilot, 'print', side_effect=notify, create=True) as output:
            self.cancel()
        self.assertEqual(self.commands[-1], 'stop')
        output.assert_any_call('restoration failed', file=pilot.sys.stderr)
        self.recover.assert_not_called()

    def test_stop_before_first_poll_when_pid_one_never_started_the_worker(self):
        def notify(message, **kwargs):
            if message.startswith('Pilot evidence:'):
                raise KeyboardInterrupt

        self.stop_stage = None
        with patch.object(pilot, 'print', side_effect=notify, create=True):
            self.cancel()
        self.recover.assert_called_once_with(self.host, self.layout, expected_run_id=self.run_id)

    def test_superseded_worker_is_not_stopped(self):
        def notify(message, **kwargs):
            if message.startswith('Pilot evidence:'):
                atomic_json(self.active, {'run_id': 'b' * 32})
                raise KeyboardInterrupt

        with patch.object(pilot, 'print', side_effect=notify, create=True):
            self.cancel()
        self.assertEqual(self.commands[-1], 'start')
        self.recover.assert_not_called()

    def test_polled_cancellation_does_not_repeat_supervised_cleanup(self):
        self.cancel(cancel_requested=Mock(side_effect=[False, True]))
        self.assertEqual(self.commands.count('stop'), 1)
        self.recover.assert_not_called()
