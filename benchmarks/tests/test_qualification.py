# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Acceptance rejects missing PID 1 recovery and irreproducible instruments."""

from contextlib import ExitStack, redirect_stdout
import copy
import io
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from vela_bench.archive import atomic_json, read_json
from vela_bench.host import FAULT_UNIT, INSTRUMENTS, Layout
from vela_bench.qualification import audit_pilot, qualification_summary, qualify


class QualificationAcceptance(unittest.TestCase):
    def test_quiet_profile_must_match_frozen_autostarts_and_exact_overrides(self):
        from vela_bench.session_profile import LEGACY_POLICY, POLICY
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            inventory = [{'name': 'arch-update-tray.desktop', 'allowed': False},
                         {'name': 'kaccess.desktop', 'allowed': True}]
            state = {'stage': 'failed', 'result': 'failed', 'cleanup_errors': [],
                'conditions_snapshot': {}, 'conditions_restore': {'status': 'passed'},
                'plan': {'desktop_profile_policy': POLICY, 'autostart_inventory': inventory},
                'fault_injected': 'crash', 'unit': FAULT_UNIT, 'supervision': {'SERVICE_RESULT': 'signal'},
                'fault_uinput_cleanup': 'passed'}
            atomic_json(directory / 'state.json', state)
            atomic_json(directory / 'vela-session.json', {'fixture_hidden_from_both_trees': True, 'graphical_session_target': 'active'})
            atomic_json(directory / 'vela-conditions.json', {'status': 'passed'})
            good = {'policy': POLICY, 'autostart_inventory': inventory, 'disabled_autostarts': ['arch-update-tray.desktop'],
                    'secret_backend': 'kwallet'}
            for key, value in ((None, None), ('policy', LEGACY_POLICY), ('autostart_inventory', []),
                               ('disabled_autostarts', ['kaccess.desktop']), ('secret_backend', 'gnome')):
                profile = copy.deepcopy(good)
                if key:
                    profile[key] = value
                atomic_json(directory / 'vela-desktop-profile.json', profile)
                with self.subTest(field=key):
                    self.assertEqual(audit_pilot(directory, 'vela', 'crash')['status'], 'passed' if key is None else 'failed')

            state['plan']['desktop_profile_policy'] = LEGACY_POLICY
            atomic_json(directory / 'state.json', state)
            legacy = dict(good, policy=LEGACY_POLICY)
            del legacy['secret_backend']
            atomic_json(directory / 'vela-desktop-profile.json', legacy)
            self.assertEqual(audit_pilot(directory, 'vela', 'crash')['status'], 'passed')

    def test_input_policy_requires_release_and_cursor_evidence_for_new_runs(self):
        from vela_bench.input_isolation import POLICY
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            atomic_json(directory / 'vela-session.json', {'fixture_hidden_from_both_trees': True, 'graphical_session_target': 'active'})
            atomic_json(directory / 'vela-conditions.json', {'status': 'passed'})
            atomic_json(directory / 'state.json', {'stage': 'failed', 'result': 'failed', 'cleanup_errors': [],
                'conditions_snapshot': {}, 'conditions_restore': {'status': 'passed'},
                'plan': {'input_policy': POLICY}, 'fault_injected': 'crash', 'unit': FAULT_UNIT,
                'supervision': {'SERVICE_RESULT': 'signal'}, 'fault_uinput_cleanup': 'passed'})
            guard = {'policy': POLICY, 'status': 'released', 'error': None, 'release_verified_after_worker_exit': True}
            for case in ('good', 'no-release', 'guard-error', 'wrong-cursor', 'never-acquired'):
                changed = copy.deepcopy(guard)
                if case == 'no-release':
                    changed['release_verified_after_worker_exit'] = False
                if case == 'guard-error':
                    changed['error'] = 'hotplug'
                if case == 'never-acquired':
                    changed['acquisition_attempted'] = False
                atomic_json(directory / 'input-isolation.json', changed)
                atomic_json(directory / 'vela-cursor-profile.json', {} if case == 'wrong-cursor' else POLICY)
                with self.subTest(case=case):
                    self.assertEqual(audit_pilot(directory, 'vela', 'crash')['status'], 'passed' if case == 'good' else 'failed')

    def test_fault_requires_pid1_result_input_cleanup_and_complete_hardware_restore(self):
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            atomic_json(directory / "vela-session.json", {"fixture_hidden_from_both_trees": True, "graphical_session_target": "active"})
            atomic_json(directory / "vela-conditions.json", {"status": "passed"})
            good = {"stage": "failed", "result": "failed", "cleanup_errors": [],
                    "conditions_snapshot": {}, "conditions_restore": {"status": "passed"},
                    "fault_injected": "crash", "unit": FAULT_UNIT, "supervision": {"SERVICE_RESULT": "signal"}, "fault_uinput_cleanup": "passed"}
            for case in ("good", "wrong-exit", "leaked-input", "restore-failed", "wrong-fault"):
                state = copy.deepcopy(good)
                if case == "wrong-exit":
                    state["supervision"]["SERVICE_RESULT"] = "success"
                elif case == "leaked-input":
                    state["fault_uinput_cleanup"] = "failed"
                elif case == "restore-failed":
                    state["conditions_restore"]["status"] = "failed"
                elif case == "wrong-fault":
                    state["fault_injected"] = "hang"
                atomic_json(directory / "state.json", state)
                with self.subTest(case=case):
                    self.assertEqual(audit_pilot(directory, "vela", "crash")["status"], "passed" if case == "good" else "failed")

    def test_independent_block_variation_cannot_be_hidden_by_complete_execution(self):
        def block(value):
            return {"target": "vela", "status": "complete", "fault": None, "profile": {"mode": {"refresh_mhz": 60000}},
                    "audit": {"status": "passed", "calibration": {"input": {"metrics": {"injection_to_presentation_upper_ms": {"p50": value}}}}}}
        blocks = [block(5), block(50)] + [{"target": "vela", "status": "complete", "fault": fault, "audit": {"status": "passed"}}
                                               for fault in ("crash", "hang")]
        result = qualification_summary(blocks, ["vela"])
        self.assertEqual(result["status"], "pending")
        self.assertFalse(result["checks"]["vela/A-A-repeatability"])
        self.assertEqual(result["repeatability"]["vela"]["p50_range_ms"], 45)
        self.assertFalse(result["performance_comparison_available"])


class QualificationExecution(unittest.TestCase):
    def setUp(self):
        stack = ExitStack()
        self.addCleanup(stack.close)
        self.layout = Layout(Path(stack.enter_context(tempfile.TemporaryDirectory())))
        (self.layout.base / "pilots").mkdir(parents=True)
        self.tools = {str(self.layout.helper.parent / name): "sha" for name in INSTRUMENTS}
        stack.enter_context(patch("vela_bench.qualification.load_setup", return_value={"files": self.tools}))
        stack.enter_context(patch("vela_bench.qualification.require_workers_stopped"))
        stack.enter_context(patch("vela_bench.qualification.trusted"))
        stack.enter_context(patch("vela_bench.qualification.require_uinput"))
        stack.enter_context(patch("vela_bench.pilot.tty_preconditions", return_value={"origin_vt": 2}))
        stack.enter_context(patch("vela_bench.pilot.resolve_targets", return_value={"vela": {"identity": "fixture"}}))
        stack.enter_context(redirect_stdout(io.StringIO()))
        self.begin = stack.enter_context(patch("vela_bench.pilot.begin", side_effect=self.run_pilot))
        self.audit = stack.enter_context(patch("vela_bench.qualification.audit_pilot", return_value={
            "status": "passed",
            "checks": {"quiet_desktop_profile": True, "physical_input_released": True, "transparent_cursor_profile": True},
            "calibration": {"input": {"metrics": {"injection_to_presentation_upper_ms": {"p50": 5}}}},
        }))

    def run_pilot(self, host, targets, *, run_id, fault, **options):
        from vela_bench.input_isolation import POLICY as INPUT_POLICY
        from vela_bench.session_profile import POLICY as PROFILE_POLICY
        pilot = self.layout.base / "pilots" / run_id
        pilot.mkdir()
        atomic_json(pilot / "state.json", {
            "launcher_files": self.tools,
            "plan": {"targets": {"vela": {"identity": "fixture"}}, "autostart_inventory": [],
                     "desktop_profile_policy": PROFILE_POLICY, "input_policy": INPUT_POLICY},
            "conditions_snapshot": {"profile": {"primary": "DP-1", "mode": {"refresh_mhz": 60000}},
                                    "brightness": {}, "output_identities": {}, "power_sources": {}},
        })
        return 1 if fault else 0

    def summary(self):
        (summary,) = (self.layout.base / "qualifications").glob("*/summary.json")
        return read_json(summary)

    def test_fixed_suite_reuses_display_conditions_but_not_pilots(self):
        self.assertEqual(qualify(None, ["vela"], assume_yes=True, layout=self.layout), 0)
        calls = [call.kwargs for call in self.begin.call_args_list]
        self.assertEqual([call["fault"] for call in calls], [None, None, "crash", "hang"])
        self.assertEqual(len({call["run_id"] for call in calls}), 4)
        self.assertIsNone(calls[0]["expected_conditions"])
        self.assertIsNotNone(calls[1]["expected_conditions"])
        self.assertEqual(calls[1]["expected_conditions"]["primary"], "DP-1")
        self.assertTrue(all(call["expected_conditions"] == calls[1]["expected_conditions"] for call in calls[1:]))
        self.assertEqual(self.summary()["qualification"]["status"], "passed")

    def test_qualification_rejects_power_change_across_a_reading_gap(self):
        self.audit.side_effect = [dict(self.audit.return_value, observed_power_sources={"AC": value})
                                  for value in ("1", None, "0", "1")]
        self.assertEqual(qualify(None, ["vela"], assume_yes=True, layout=self.layout), 1)
        self.assertEqual(self.begin.call_count, 3)
        self.assertIn("Power source changed", self.summary()["error"])

    def test_cancelled_pilot_stops_before_other_pilots(self):
        self.begin.side_effect = None
        self.begin.return_value = 130
        self.assertEqual(qualify(None, ["vela"], assume_yes=True, layout=self.layout), 130)
        self.assertEqual(self.begin.call_count, 1)
        self.audit.assert_not_called()
        report = self.summary()
        self.assertEqual(report["stage"], "interrupted")
        self.assertEqual(report["blocks"][0]["status"], "interrupted")

    def test_cancelled_pilot_keeps_unverified_recovery_in_the_summary(self):
        def interrupt(*args, **kwargs):
            kwargs["on_recovery_error"]("worker stop timed out")
            return 130
        self.begin.side_effect = interrupt
        self.assertEqual(qualify(None, ["vela"], assume_yes=True, layout=self.layout), 130)
        self.begin.assert_called_once()
        block = self.summary()["blocks"][0]
        self.assertEqual(block["status"], "interrupted")
        self.assertEqual(block["cleanup_errors"], ["worker stop timed out"])

    def test_failed_acceptance_preserves_first_failure_and_stops(self):
        self.audit.return_value = {"status": "failed"}
        self.assertEqual(qualify(None, ["vela"], assume_yes=True, layout=self.layout), 1)
        self.assertEqual(self.begin.call_count, 1)
        report = self.summary()
        self.assertEqual(report["stage"], "failed")
        self.assertEqual(report["blocks"][0]["audit"]["status"], "failed")

    def test_repeatability_failure_stops_before_fault_pilots(self):
        p50s = iter([5, 50])
        self.audit.side_effect = lambda *args, **kwargs: {
            "status": "passed",
            "checks": {"quiet_desktop_profile": True, "physical_input_released": True, "transparent_cursor_profile": True},
            "calibration": {"input": {"metrics": {"injection_to_presentation_upper_ms": {"p50": next(p50s)}}}},
        }
        self.assertEqual(qualify(None, ["vela"], assume_yes=True, layout=self.layout), 1)
        self.assertEqual(self.begin.call_count, 2)
        self.assertIn("repeatability", self.summary()["error"])

    def test_fault_audit_rejects_wrong_crash_signal_and_unverified_hang(self):
        with tempfile.TemporaryDirectory() as temporary:
            directory = Path(temporary)
            atomic_json(directory / "vela-session.json", {"fixture_hidden_from_both_trees": True, "graphical_session_target": "active"})
            atomic_json(directory / "vela-conditions.json", {"status": "passed"})
            base = {"stage": "failed", "result": "failed", "cleanup_errors": [],
                    "conditions_snapshot": {}, "conditions_restore": {"status": "passed"},
                    "unit": FAULT_UNIT, "fault_uinput_cleanup": "passed"}
            atomic_json(directory / "state.json", {**base, "fault_injected": "crash",
                                                   "supervision": {"SERVICE_RESULT": "signal", "EXIT_STATUS": "TERM"}})
            self.assertEqual(audit_pilot(directory, "vela", "crash")["status"], "failed")
            atomic_json(directory / "state.json", {**base, "fault_injected": "hang",
                                                   "supervision": {"SERVICE_RESULT": "timeout"}})
            self.assertEqual(audit_pilot(directory, "vela", "hang")["status"], "failed")
            atomic_json(directory / "state.json", {**base, "fault_injected": "hang", "fault_hang_verified": True,
                                                   "supervision": {"SERVICE_RESULT": "timeout"}})
            self.assertEqual(audit_pilot(directory, "vela", "hang")["status"], "passed")
            missing_cleanup = {k: v for k, v in base.items() if k != "cleanup_errors"}
            atomic_json(directory / "state.json", {**missing_cleanup, "fault_injected": "hang", "fault_hang_verified": True,
                                                   "supervision": {"SERVICE_RESULT": "timeout"}})
            self.assertEqual(audit_pilot(directory, "vela", "hang")["status"], "failed")


if __name__ == "__main__":
    unittest.main()
