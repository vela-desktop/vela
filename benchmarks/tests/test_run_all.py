# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Combined CLI sequencing; root/TTY/process boundaries are fixtures only."""
import contextlib
import io
import json
import signal
from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

from vela_bench import BenchError, cli
from vela_bench.host import Layout, campaign_lock
from test_core import host


def complete(failed=False, case='suite', run_id=None):
    return {'stage': 'completed-with-failures' if failed else 'done',
            'execution_complete': True, 'selection_complete': not failed, 'full_suite_complete': not failed,
            'plan': {'case':case}, 'run_id':run_id}


class RunAll(unittest.TestCase):
    def setUp(self):
        self.folder = tempfile.TemporaryDirectory()
        self.addCleanup(self.folder.cleanup)
        self.layout = Layout(Path(self.folder.name))
        self.layout.base.mkdir(parents=True)
        self.previous = self.layout.base / 'pilots' / ('a'*32)
        self.previous.mkdir(parents=True)
        self.stage('done')
        (self.layout.base / 'active.json').write_text(json.dumps({'run_id':self.previous.name}))
        self.layout.record.write_text(json.dumps({'status':'ready'}))
        (self.layout.base / 'campaign-active.json').write_text(json.dumps({'run_id':'0'*32}))
        self.commands = []
        self.lifecycle = []
        self.statuses, self.results = [0], [complete()]
        self.recovery_status = 0
        self.publish_recovery = True
        self.native = SimpleNamespace(run=lambda *args, **kwargs: SimpleNamespace(stdout='2\n'), pids=lambda uid:[])
        self.stack = contextlib.ExitStack()
        self.addCleanup(self.stack.close)
        def patched(name, **options):
            return self.stack.enter_context(patch(name, **options))
        patched('vela_bench.cli.discover', return_value=host())
        patched('vela_bench.cli.require_root')
        patched('vela_bench.cli.Layout', return_value=self.layout)
        patched('vela_bench.cli.Host', return_value=self.native)
        self.tty = patched('vela_bench.cli.tty_preconditions', return_value={'origin_vt':2, 'origin_session':'test'})
        self.update = patched('vela_bench.cli.update_launcher', side_effect=lambda host:self.lifecycle.append('update'))
        self.trust = patched('vela_bench.cli.trusted')
        patched('vela_bench.pilot.trusted')
        self.workers = patched('vela_bench.cli.require_workers_stopped')
        patched('vela_bench.cli.require_current_launcher')
        self.setup = patched('vela_bench.cli.load_setup', return_value={'uid':1001,'files':{str(self.layout.helper):'hash'}})
        patched('vela_bench.campaign.context', return_value=host())
        self.preflight = patched('vela_bench.campaign.require_selection_instruments')
        patched('vela_bench.cli.subprocess.call', side_effect=self.call)
        self.reader = patched('vela_bench.cli.subprocess.run', side_effect=self.result)
        self.export = patched('vela_bench.cli.export_campaign', return_value=Path(self.folder.name))
        self.stack.enter_context(patch.dict('os.environ', {'SUDO_UID':'', 'SUDO_GID':''}))

    def stage(self, stage):
        (self.previous / 'state.json').write_text(json.dumps({'run_id':self.previous.name, 'stage':stage}))

    def call(self, command, **options):
        self.commands.append(command)
        if command[-1] == 'recover':
            self.lifecycle.append('recover')
            self.assertEqual(command, ['/usr/bin/python3', '-I', str(self.layout.helper), 'recover'])
            self.assertEqual(options['env'], cli.SAFE_ENV)
            if not self.recovery_status and self.publish_recovery:
                self.stage('failed')
            return self.recovery_status
        self.lifecycle.append('campaign')
        status=self.statuses.pop(0)
        if status in (0,1) and self.results and isinstance(self.results[0],dict):
            result = self.results[0]
            result['run_id'] = result['run_id'] or command[command.index('--run-id') + 1]
            result['execution_id'] = command[command.index('--execution-id') + 1]
            result['plan'].setdefault('blocks', self.preflight.call_args.args[-1]['blocks'])
            (self.layout.base / 'campaign-active.json').write_text(json.dumps({'run_id': result['run_id']}))
        return status

    def result(self, command, **options):
        self.assertEqual(command[3], 'campaign-results')
        for flag in ('--run-id', '--execution-id'):
            self.assertEqual(command[command.index(flag) + 1],
                             self.commands[-1][self.commands[-1].index(flag) + 1])
        return SimpleNamespace(returncode=0, stdout=json.dumps(self.results.pop(0)))

    def invoke(self, *args):
        self.output = io.StringIO()
        with contextlib.redirect_stdout(self.output), contextlib.redirect_stderr(io.StringIO()):
            return cli.main(['run-all', *args])

    def test_default_preview_schedules_all_48_blocks_without_mutations(self):
        self.assertEqual(self.invoke('--dry-run'), 0)
        plan = json.loads(self.output.getvalue())
        self.assertEqual((plan['repetitions'], plan['measure']['blocks'], plan['observe']['blocks']), (3,30,18))
        self.assertEqual(plan['total_blocks'], 48)
        self.assertEqual(plan['case_counts']['scaling'], {'primary': 750, 'optional': 0, 'blocks': 6})
        self.assertEqual(plan['case_counts']['overhead'], {'primary': 30, 'optional': 120, 'blocks': 6})
        self.assertGreater(plan['countdown_seconds'], 0)
        self.assertEqual(plan['timeout_per_block_seconds'], 900)
        self.assertEqual(self.invoke('--dry-run', '--fast'), 0)
        self.assertEqual(json.loads(self.output.getvalue())['total_blocks'], 16)
        self.update.assert_not_called()
        self.assertFalse(self.commands)

    def test_one_start_updates_recovers_preflights_both_and_runs_in_order(self):
        with patch('builtins.input', return_value='START') as authorize:
            self.assertEqual(self.invoke(), 0)
        authorize.assert_called_once()
        self.update.assert_called_once()
        self.assertEqual(self.commands[0][-1], 'recover')
        self.assertEqual(len(self.commands), 2)
        self.assertEqual([cmd[cmd.index('--case')+1] for cmd in self.commands[1:]], ['suite'])
        self.assertTrue(all('--yes' in cmd and '--fast' not in cmd for cmd in self.commands[1:]))
        self.assertEqual([call.args[-1]['case'] for call in self.preflight.call_args_list], ['suite'])
        plan = self.preflight.call_args.args[-1]
        self.assertEqual(len(plan['blocks']), 48)
        self.assertEqual(sum(b['track'] == 'desktop' for b in plan['blocks']), 18)
        self.assertEqual(self.export.call_count, 1)

    def test_full_archive_audit_and_report_retry_have_no_short_pilot_timeout(self):
        self.assertEqual(self.invoke('--yes'), 0)
        data = self.export.call_args.args[1]
        self.reader.side_effect = None
        self.reader.return_value = SimpleNamespace(returncode=0, stdout=json.dumps(data))
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(cli.main(['report', data['run_id']]), 0)
        self.assertEqual(self.export.call_count, 2)
        self.assertEqual(self.reader.call_count, 2)
        for call in self.reader.call_args_list:
            command = call.args[0]
            self.assertEqual(command[3], 'campaign-results')
            self.assertEqual(command[command.index('--run-id') + 1], data['run_id'])
            self.assertIsNone(call.kwargs.get('timeout'))
        self.reader.return_value = SimpleNamespace(returncode=1, stderr='pilot unavailable')
        with self.assertRaisesRegex(BenchError, 'pilot unavailable'):
            cli.export_latest_pilot(self.layout.helper, self.layout.path('exports'))
        self.assertEqual(self.reader.call_args.kwargs['timeout'], 20)

    def test_interrupted_pilot_requires_authorization_then_recovery_before_update(self):
        self.stage('restoring')
        with patch('builtins.input', return_value='no'):
            self.assertEqual(self.invoke(), 2)
        self.assertEqual(self.lifecycle, [])
        self.workers.assert_not_called()
        with patch('builtins.input', return_value='START') as authorize:
            self.assertEqual(self.invoke(), 0)
        authorize.assert_called_once()
        self.workers.assert_called_once_with(self.native)
        self.trust.assert_any_call(self.layout.helper)
        self.assertEqual(self.lifecycle, ['recover', 'update', 'campaign'])

    def test_cleanup_failure_can_install_recovery_fixes_before_retrying(self):
        self.stage('cleanup-failed')
        self.assertEqual(self.invoke('--yes'), 0)
        self.assertEqual(self.lifecycle, ['update', 'recover', 'campaign'])

    def test_ctrl_c_during_recovery_finishes_cleanup_and_cancels_the_authorized_run(self):
        original = signal.getsignal(signal.SIGINT)
        finished = []

        def interrupt(command, **options):
            self.assertEqual(command[-1], "recover")
            signal.raise_signal(signal.SIGINT)
            signal.raise_signal(signal.SIGINT)
            status = self.call(command, **options)
            finished.append(status)
            return status

        for stage, status, published, expected in (("restoring", 0, True, 130),
                                                   ("cleanup-failed", 0, True, 130),
                                                   ("restoring", 2, False, 2),
                                                   ("restoring", 0, False, 2)):
            self.lifecycle.clear()
            self.preflight.reset_mock()
            finished.clear()
            self.stage(stage)
            self.recovery_status = status
            self.publish_recovery = published
            with self.subTest(stage=stage, status=status, published=published), \
                    patch("vela_bench.cli.subprocess.call", side_effect=interrupt):
                self.assertEqual(self.invoke("--yes"), expected)
                self.assertEqual(finished, [status])
                self.assertEqual(self.lifecycle, ["update", "recover"] if stage == "cleanup-failed" else ["recover"])
                self.assertEqual(signal.getsignal(signal.SIGINT), original)
                self.preflight.assert_not_called()

    def test_cleanup_failure_with_a_residual_uid_is_recovered_before_refresh(self):
        self.stage('cleanup-failed')
        self.native.pids = lambda uid:[212] if uid==1001 else []
        self.assertEqual(self.invoke('--yes'), 0)
        self.assertEqual(self.lifecycle, ['recover', 'update', 'campaign'])

    def test_cleanup_failure_with_a_residual_runtime_is_recovered_before_refresh(self):
        self.stage('cleanup-failed')
        self.layout.path('run/user/1001').mkdir(parents=True)
        self.assertEqual(self.invoke('--yes'), 0)
        self.assertEqual(self.lifecycle, ['recover', 'update', 'campaign'])

    def test_recovery_after_refresh_also_requires_confirmed_restoration(self):
        self.stage('cleanup-failed')
        self.publish_recovery = False
        self.assertEqual(self.invoke('--yes'), 2)
        self.assertEqual(self.lifecycle, ['update', 'recover'])
        self.preflight.assert_not_called()

    def test_interrupted_launcher_update_is_completed_before_cleanup_retry(self):
        self.stage('cleanup-failed')
        self.layout.record.write_text(json.dumps({'status':'updating'}))
        self.assertEqual(self.invoke('--yes'), 0)
        self.assertEqual(self.lifecycle, ['update', 'recover', 'campaign'])
        self.setup.assert_called_once()

    def test_active_worker_or_concurrent_campaign_blocks_recovery_and_update(self):
        self.stage('measure')
        with campaign_lock(self.layout):
            self.assertEqual(self.invoke('--yes'), 2)
        self.workers.side_effect = BenchError('active worker')
        self.assertEqual(self.invoke('--yes'), 2)
        self.assertEqual(self.lifecycle, [])
        self.preflight.assert_not_called()

    def test_unverified_previous_code_or_pilot_identity_cannot_start_recovery(self):
        self.stage('queued')
        self.setup.side_effect = BenchError('installed file changed')
        self.assertEqual(self.invoke('--yes'), 2)
        self.setup.side_effect = None
        self.setup.return_value['files'] = {}
        self.assertEqual(self.invoke('--yes'), 2)
        self.setup.return_value['files'] = {str(self.layout.helper):'hash'}
        (self.previous/'state.json').write_text(json.dumps({'run_id':'b'*32,'stage':'queued'}))
        self.assertEqual(self.invoke('--yes'), 2)
        self.assertEqual(self.lifecycle, [])

    def test_nonzero_or_unconfirmed_recovery_never_replaces_the_pending_launcher(self):
        self.stage('snapshot')
        self.publish_recovery = False
        self.recovery_status = 130
        self.assertEqual(self.invoke('--yes'), 130)
        self.recovery_status = 0
        self.assertEqual(self.invoke('--yes'), 2)
        self.assertEqual(self.lifecycle, ['recover', 'recover'])
        self.preflight.assert_not_called()

    def test_eof_never_updates_recovers_or_starts_campaigns(self):
        with patch('builtins.input', side_effect=EOFError):
            self.assertEqual(self.invoke(), 2)
        self.update.assert_not_called()
        self.assertFalse(self.commands)

    def test_sync_profile_is_previewed_forwarded_and_bound_to_unified_result(self):
        self.assertEqual(self.invoke('--vela-sync-test', '--dry-run'), 0)
        preview = json.loads(self.output.getvalue())
        self.assertEqual(preview['total_blocks'], 48)
        self.assertEqual(preview['vela_runtime_environment'], {'VELA_SCANOUT':'0','VELA_READY_WAIT':'0'})
        for result in self.results:
            result['plan']['vela_sync_test'] = True
        self.assertEqual(self.invoke('--vela-sync-test', '--yes'), 0)
        self.assertTrue(all('--vela-sync-test' in command for command in self.commands[1:]))
        self.assertNotIn('--vela-sync-test', self.commands[0])
        self.assertTrue(all(call.args[-1]['vela_sync_test'] for call in self.preflight.call_args_list))

    def test_normal_result_cannot_satisfy_sync_profile(self):
        self.assertEqual(self.invoke('--vela-sync-test', '--yes'), 2)
        self.assertEqual(len(self.commands), 2)

    def test_recovered_failures_stay_nonzero_in_one_archive(self):
        self.statuses = [1]
        self.results = [complete(True)]
        self.assertEqual(self.invoke('--yes'), 1)
        self.assertEqual(len(self.commands), 2)
        self.assertEqual(self.export.call_count, 1)

    def test_interruption_incomplete_restore_or_missing_result_cannot_pass(self):
        for status, result in ((130,None), (1,dict(complete(True), stage='interrupted')),
                               (1,dict(complete(True), execution_complete=False)), (0,None),
                               (1,complete()), (0,dict(complete(), full_suite_complete=False)),
                               (0,complete(case='measure')), (0,dict(complete(),plan={'case':'suite','blocks':[]}))):
            with self.subTest(status=status, result=result):
                self.commands.clear()
                self.statuses, self.results = [status], [result]
                self.assertNotEqual(self.invoke('--yes'), 0)
                self.assertEqual(len(self.commands), 2)

    def test_previous_campaign_export_cannot_count_as_current_results(self):
        self.statuses=[1]
        self.results=[complete(True,run_id='0'*32)]
        self.assertEqual(self.invoke('--yes'),2)
        self.assertEqual(len(self.commands),2)

    def test_failed_recovery_or_missing_p3_instruments_stop_before_measurements(self):
        self.recovery_status = 2
        self.assertEqual(self.invoke('--yes'), 2)
        self.assertEqual(len(self.commands), 1)
        self.commands.clear()
        self.recovery_status = 0
        def inspect(*args):
            if any(b['track'] == 'desktop' for b in args[-1]['blocks']):
                raise BenchError('missing P3 scene')
        self.preflight.side_effect = inspect
        self.assertEqual(self.invoke('--yes'), 2)
        self.assertEqual(len(self.commands), 1)

    def test_changed_caller_session_prevents_measurements(self):
        original = {'origin_vt':2, 'origin_session':'test'}
        self.tty.side_effect = [original,dict(original,origin_session='replacement')]
        self.assertEqual(self.invoke('--yes'), 2)
        self.assertEqual(len(self.commands), 1)

    def test_first_setup_without_a_previous_pilot_skips_recovery(self):
        (self.layout.base / 'active.json').unlink()
        self.assertEqual(self.invoke('--yes'), 0)
        self.assertEqual(len(self.commands), 1)
        self.assertTrue(all('campaign' in cmd for cmd in self.commands))
