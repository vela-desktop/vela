# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Interrupt the controller at each boundary of a simulated PID 1 handoff."""

from contextlib import ExitStack, redirect_stderr, redirect_stdout
import errno
import fcntl
import io
import os
import signal
from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

from vela_bench import BenchError, pilot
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

    def test_ctrl_c_survives_stop_and_manual_recovery_errors(self):
        for fault in ("stop", "recover"):
            self.commands.clear()
            self.run_id = ("a" if fault == "stop" else "b") * 32
            self.directory = self.layout.base / "pilots" / self.run_id
            self.interrupt = "start"
            self.stop_stage = None

            def operation(argv, **kwargs):
                result = self.operation(argv, **kwargs)
                if fault == "stop" and argv[1] == "stop":
                    raise BenchError("stop failed")
                return result

            self.host.run.side_effect = operation
            self.recover.side_effect = OSError("recover failed")
            with self.subTest(fault=fault), redirect_stderr(io.StringIO()) as errors:
                # The previous unresolved pilot would correctly refuse a new start.
                self.active.unlink(missing_ok=True)
                self.cancel()
                self.assertIn("interrupted", errors.getvalue().lower())
                self.assertIn(fault + " failed", errors.getvalue())
                self.assertEqual(self.commands[-2:], ["start", "stop"])
                self.assertEqual(self.state()["stage"], "restoring")
                self.assertTrue(self.state()["operator_cancelled"])

    def test_stop_error_keeps_the_controller_failure(self):
        def operation(argv, **kwargs):
            result = self.operation(argv, **kwargs)
            if argv[1] == "start":
                raise BenchError("start timed out")
            if argv[1] == "stop":
                raise BenchError("stop timed out")
            return result

        self.host.run.side_effect = operation
        self.stop_stage = None
        with self.assertRaisesRegex(BenchError, "start timed out.*stop timed out"):
            pilot.begin(self.host, ["vela"], layout=self.layout, countdown=False, assume_yes=True,
                        run_id=self.run_id, campaign_run_id="c" * 32)
        self.assertEqual(self.commands[-2:], ["start", "stop"])
        self.assertEqual(self.state()["stage"], "restoring")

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
        reported = []
        with patch.object(pilot, 'print', side_effect=notify, create=True) as output:
            self.cancel(on_recovery_error=reported.append)
        self.assertEqual(self.commands[-1], 'stop')
        output.assert_any_call('restoration failed', file=pilot.sys.stderr)
        self.assertEqual(reported, ['restoration failed'])
        self.recover.assert_not_called()

    def test_terminal_operator_cancellation_retains_cleanup_failures(self):
        def finish_worker(message, **kwargs):
            if message.startswith("Pilot evidence:"):
                pilot.update(self.directory, self.state(), "cleanup-failed", result="failed",
                             operator_cancelled=True, cleanup_errors=["profile reset failed"])

        reported = []
        with patch.object(pilot, "print", side_effect=finish_worker, create=True):
            self.cancel(on_recovery_error=reported.append)
        self.assertEqual(reported, ["profile reset failed"])
        self.assertNotIn("stop", self.commands)

    def test_cancelled_probe_skips_reporting_incomplete_measurements(self):
        state = dict(stage="cancelled", operator_cancelled=True, cleanup_errors=[])
        with patch.object(pilot, "pilot_results", side_effect=BenchError("truncated stream")) as report:
            self.assertEqual(pilot._print_terminal_status(self.directory, state, True), 130)
        report.assert_not_called()

    def test_terminal_cancellation_survives_unwritable_output(self):
        for index, stream in enumerate(("stderr", "stdout")):
            self.run_id = f"{index:032x}"
            self.directory = self.layout.base / "pilots" / self.run_id
            reported, warnings = [], []

            def notify(message, **kwargs):
                if message.startswith("Pilot evidence:"):
                    pilot.update(self.directory, self.state(), "cleanup-failed", result="failed",
                                 operator_cancelled=True, error="Interrupted by operator",
                                 cleanup_errors=["panel restore failed", "profile reset failed"])
                elif kwargs.get("file") is pilot.sys.stderr:
                    if stream == "stderr":
                        raise OSError(errno.ENOSPC, "disk full")
                    warnings.append(message)
                elif stream == "stdout" and self.directory.exists():
                    raise ValueError("closed stream")

            with self.subTest(stream=stream), patch.object(pilot, "print", side_effect=notify, create=True):
                self.active.unlink(missing_ok=True)
                self.cancel(on_recovery_error=reported.append)
                self.assertEqual(reported, ["panel restore failed", "profile reset failed"])
                self.assertNotIn("stop", self.commands)
                if stream == "stdout":
                    self.assertEqual(warnings, ["Interrupted by operator", *reported])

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

        reported = []
        with patch.object(pilot, 'print', side_effect=notify, create=True):
            self.cancel(on_recovery_error=reported.append)
        self.assertIn("restoration could not be verified", " ".join(reported))
        self.assertEqual(self.commands[-1], 'start')
        self.recover.assert_not_called()

    def test_lost_pointer_still_requires_evidence_from_the_original_worker(self):
        self.directory.mkdir()
        state = {"run_id": self.run_id, "stage": "queued", "restore_required": False, "cleanup_errors": []}
        atomic_json(self.directory / "state.json", state)
        for pointer in (None, {}, {"run_id": "b" * 32}):
            with self.subTest(pointer=pointer):
                if pointer is not None:
                    atomic_json(self.active, pointer)
                errors = pilot._stop_after_error(self.host, self.layout, PILOT_UNIT, self.directory)
                self.assertIn("restoration could not be verified", " ".join(errors))
        self.finish("cleanup-failed")
        self.assertEqual(pilot._stop_after_error(self.host, self.layout, PILOT_UNIT, self.directory),
                         ["restoration failed"])
        self.finish("failed")
        self.assertEqual(pilot._stop_after_error(self.host, self.layout, PILOT_UNIT, self.directory), [])
        self.assertEqual(self.commands, [])
        self.recover.assert_not_called()

    def test_repeated_ctrl_c_cannot_cancel_stop_or_its_fallback(self):
        previous = signal.getsignal(signal.SIGINT)
        self.stop_stage = None

        def again():
            self.assertEqual(signal.getsignal(signal.SIGINT), signal.SIG_IGN)
            signal.raise_signal(signal.SIGINT)

        def operation(argv, **kwargs):
            if argv[1] == "stop":
                again()
            return self.operation(argv, **kwargs)

        def recovery(*args, **kwargs):
            again()
            self.recover_stopped(*args, **kwargs)

        self.host.run.side_effect = operation
        self.recover.side_effect = recovery
        self.cancel(cancel_requested=lambda: self.commands[-1:] == ["start"])
        self.assertEqual(self.commands.count('stop'), 1)
        self.recover.assert_called_once()
        self.assertEqual(self.state()['stage'], 'failed')
        self.assertEqual(signal.getsignal(signal.SIGINT), previous)

    def test_polled_cancellation_does_not_repeat_supervised_cleanup(self):
        self.cancel(cancel_requested=Mock(side_effect=[False, False, False, True]))
        self.assertEqual(self.commands.count('stop'), 1)
        self.recover.assert_not_called()

    def test_cancellation_while_waiting_for_handoff_does_not_publish_a_request(self):
        self.cancel(cancel_requested=Mock(side_effect=[False, True]))
        self.assertEqual(self.commands, [])
        self.assertFalse(self.active.exists())
        self.assertFalse(self.directory.exists())

    def test_cancellation_during_reset_revokes_the_queue_before_start(self):
        def cancelled():
            return "reset-failed" in self.commands

        self.cancel(cancel_requested=cancelled)
        self.assertEqual(self.commands, ["show", "reset-failed"])
        self.assertEqual(self.state()["stage"], "cancelled")
        self.assertTrue(self.state()["operator_cancelled"])
        self.recover.assert_not_called()

    def assert_handoff_locked(self, *_):
        fd = os.open(self.directory.parent, os.O_RDONLY | os.O_DIRECTORY)
        try:
            with self.assertRaises(BlockingIOError):
                fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        finally:
            os.close(fd)

    def test_stop_and_launch_exclude_new_handoffs_without_blocking_stop_post(self):
        def operation(argv, **kwargs):
            if argv[1] in ("start", "stop"):
                self.assert_handoff_locked()
            return self.operation(argv, **kwargs)

        self.host.run.side_effect = operation
        self.cancel(cancel_requested=Mock(side_effect=[False, False, False, True]))
        self.assertEqual(self.commands[-2:], ["start", "stop"])

    def test_competing_campaign_cannot_hold_up_an_active_session_stop(self):
        self.directory.mkdir()
        atomic_json(self.active, {"run_id": self.run_id})
        atomic_json(self.directory / "state.json", {"stage": "measure", "run_id": self.run_id})
        with (control_lock(self.layout),
              patch.object(pilot, "control_lock", side_effect=AssertionError("waited behind live worker")),
              self.assertRaisesRegex(BenchError, "active/incompletely restored")):
            pilot.begin(self.host, ["vela"], layout=self.layout, countdown=False, assume_yes=True,
                        run_id="b" * 32, campaign_run_id="c" * 32)
        self.assertTrue(pilot._stop_owned_unit(self.host, self.layout, PILOT_UNIT, self.run_id))
        self.assertEqual(self.commands, ["stop"])
        self.assertEqual(self.state()["stage"], "failed")

    def test_manual_recovery_excludes_launch_from_worker_check_to_completion(self):
        self.inactive.side_effect = self.assert_handoff_locked
        self.recover.side_effect = self.assert_handoff_locked
        with (patch.object(pilot, "Layout", return_value=self.layout), patch.object(pilot, "require_root"),
              patch.object(pilot, "Host", return_value=self.host), patch.object(pilot, "state_directory"),
              patch.object(pilot, "read_json", return_value={"stage": "failed"})):
            self.assertEqual(pilot.launcher_main(["recover"]), 0)
        self.inactive.assert_called_once_with(self.host)
        self.recover.assert_called_once_with(self.host)

    def test_controller_errors_wait_for_owned_worker_cleanup(self):
        for fault in ("print", "read", "show", "start"):
            self.commands.clear()
            self.run_id = {"print": "a", "read": "b", "show": "c", "start": "d"}[fault] * 32
            self.directory = self.layout.base / "pilots" / self.run_id

            def notify(message, **kwargs):
                if fault == "print" and message.startswith("Pilot evidence:"):
                    raise BrokenPipeError("simulated failure")

            def operation(argv, **kwargs):
                if fault == "show" and argv[1:3] == ["show", PILOT_UNIT]:
                    raise BenchError("simulated failure")
                result = self.operation(argv, **kwargs)
                if fault == "start" and argv[1] == "start":
                    raise BenchError("simulated failure")
                return result

            def read(path):
                if fault == "read" and path == self.directory / "state.json" and self.commands[-1] == "start":
                    raise BenchError("simulated failure")
                return read_json(path)

            self.host.run.side_effect = operation
            pilot.time.monotonic.side_effect = [0, 0, 3, 3]
            with (self.subTest(fault=fault), patch.object(pilot, "print", side_effect=notify, create=True),
                  patch.object(pilot, "read_json", side_effect=read),
                  self.assertRaisesRegex((BenchError, OSError), "simulated failure")):
                pilot.begin(self.host, ["vela"], layout=self.layout, countdown=False, assume_yes=True,
                            run_id=self.run_id, campaign_run_id="c" * 32)
            self.assertEqual(self.commands[-2:], ["start", "stop"])
            self.assertEqual(self.state()["stage"], "failed")
