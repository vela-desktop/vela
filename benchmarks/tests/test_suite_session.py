# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Synthetic procfs, login and physical read-backs. No launcher or live seat."""

from contextlib import ExitStack
import copy
from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

from test_conditions import plasma
from vela_bench import BenchError, idle, pilot
from vela_bench.archive import atomic_json, read_json
from vela_bench.conditions import desired_profile
from vela_bench.discovery import COMPONENTS, file_hash
from vela_bench.input_isolation import POLICY
from vela_bench.host import Layout
from vela_bench.suite import RESOURCES


class PhysicalSession(unittest.TestCase):
    def setUp(self):
        area = tempfile.TemporaryDirectory()
        self.addCleanup(area.cleanup)
        self.directory = Path(area.name)
        self.proc = self.directory / "proc"
        self.host = SimpleNamespace(pids=Mock(return_value=[20, 21, 22, 23]))
        self.session = {"User": "1001", "Id": "c7", "Leader": "20", "VTNr": "5", "Seat": "seat0",
                        "Type": "wayland", "Active": "yes", "Remote": "no", "Class": "user"}

    def process(self, pid, name, *, executable=None, uid=1001, start=None):
        directory = self.proc / str(pid)
        directory.mkdir(parents=True, exist_ok=True)
        (directory / "comm").write_text(name + "\n")
        (directory / "status").write_text("Uid:\t" + "\t".join([str(uid)] * 4) + "\n")
        (directory / "stat").write_text(f"{pid} ({name}) S " + "0 " * 18 + str(start or 100 + pid))
        if executable:
            (directory / "exe").symlink_to(executable)

    def bind(self, target="vela"):
        specs = {}
        for pid, name in enumerate(COMPONENTS[target], 22):
            executable = self.directory / name
            executable.write_text(name)
            self.process(pid, name, executable=executable)
            specs[name] = {"path": str(executable), "sha256": file_hash(executable)}
        if target == "vela":
            self.process(20, "vela-supervise", executable=self.directory / "vela-compositor")
        else:
            self.process(20, "startplasma-wayland")
        self.process(21, "systemd")
        self.state = {"target": target, "target_vt": 5, "input_isolation_acquisition": "active",
                      "campaign_block": {"block": {"phase": "motion"}},
                      "suite_workload_start_ns": 6, "suite_workload_end_ns": 7,
                      "plan": {"input_policy": POLICY, "controlled_conditions": True,
                               "targets": {target: {"components": specs}}}}
        self.context = {"uid": 1001, "input_policy": POLICY, "targets": self.state["plan"]["targets"]}
        self.state["suite_identity"] = self.live()

    def live(self, *, session=None, manager=21, final=False):
        return pilot._suite_identity(self.host, self.state, 1001, session or self.session, manager, self.proc, final=final)

    def test_vela_supervisor_surviving_a_crash_does_not_hide_a_restarted_child(self):
        self.bind()
        self.assertEqual(self.state["suite_identity"]["components"]["vela-compositor"]["pid"], 22)
        with patch("vela_bench.pilot.file_hash", side_effect=AssertionError("unexpected hashing")):
            self.assertEqual(self.live(), self.state["suite_identity"])
        self.host.pids.assert_called_once_with(1001)
        (self.proc / "22/exe").unlink()
        self.process(24, "vela-compositor", executable=self.directory / "vela-compositor")
        self.host.pids.return_value = [20, 21, 23, 24]
        for final in (False, True):
            with self.subTest(final=final), self.assertRaisesRegex(BenchError, "changed"):
                self.live(final=final)

    def test_login_manager_reused_pid_and_shell_are_bound_to_the_initial_session(self):
        self.bind("plasma")
        self.process(24, "systemd")
        with self.assertRaisesRegex(BenchError, "changed"):
            self.live(manager=24)
        with self.assertRaisesRegex(BenchError, "changed"):
            self.live(session=dict(self.session, Id="c8"))
        with self.assertRaisesRegex(BenchError, "changed"):
            self.live(session=dict(self.session, Leader="24"))
        for pid in (20, 21, 22, 23):
            with self.subTest(pid=pid):
                self.process(pid, "x", start=999)
                with self.assertRaisesRegex(BenchError, "changed"):
                    self.live()
                self.process(pid, "x", uid=1002)
                with self.assertRaisesRegex(BenchError, "reserved UID"):
                    self.live()
                self.process(pid, "x")

    def test_duplicate_or_replaced_kwin_is_refused_even_when_logind_stays_active(self):
        self.bind("plasma")
        self.process(24, "kwin_wayland", executable=self.directory / "kwin_wayland")
        self.host.pids.return_value.append(24)
        with self.assertRaisesRegex(BenchError, "Ambiguous"):
            self.live(final=True)
        self.host.pids.return_value.pop()
        (self.directory / "kwin_wayland").write_text("changed")
        with self.assertRaisesRegex(BenchError, "executable differs"):
            self.live(final=True)

    def receipts(self, target="vela", *, panel=False):
        self.bind(target)
        initial = plasma()
        if panel:
            initial[0]["name"] = "eDP-1"
        profile = desired_profile(initial)
        identities = {row["name"]: {"connector": "card0-" + row["name"], "edid_sha256": "a" * 64}
                      for row in initial}
        if panel:
            brightness = dict(identities["eDP-1"], backend="sysfs-backlight", device="panel", value=45, maximum=100)
        else:
            brightness = dict(identities["DP-1"], backend="ddcutil-vcp10", bus=3, value=45, maximum=100)
        self.state["conditions_snapshot"] = {
            "source": "declared-wayland-greeter", "outputs": initial, "profile": profile, "brightness": brightness,
            "output_identities": identities, "power_sources": {"AC": "1"}, "power_profile": "balanced"}
        observed = copy.deepcopy(profile["outputs"])
        # A session-local mode ID differs even for the same physical mode.
        observed[0]["current_mode_id"] = observed[0]["modes"][0]["id"] = "local-id"
        if target == "vela":
            observed[0]["priority"] = 0
        conditions = {"status": "passed", "outputs": observed, "brightness": dict(brightness, value=100),
                      "power_profile": "performance", "power_sources": {"AC": "1"}, "output_identities": identities}
        if panel:
            conditions["brightness"]["actual"] = 100
        session = {"identity": self.live(final=True), "session": self.session, "user_manager_pid": 21,
                   "runtime": "/run/user/1001", "vela_runtime_environment": {},
                   "fixture_hidden_from_both_trees": True, "graphical_session_target": "active"}
        self.files = {f"{target}-{label}.json": copy.deepcopy(value)
                      for label, value in (("session", session), ("session-end", session), ("conditions", conditions),
                                           ("conditions-before", conditions), ("conditions-after", conditions))}
        for label, begin in (("conditions", 2), ("conditions-before", 4), ("conditions-after", 8)):
            self.files[f"{target}-{label}.json"].update(begin_monotonic_ns=begin, end_monotonic_ns=begin + 1)
        held = {"status": "held", "pid": 55, "target": target, "uid": 1001, "backend": idle.BACKENDS[target]}
        self.files[f"{target}-idle-inhibitor.json"] = {
            "policy": idle.POLICY, "held": held, "released": dict(held, status="released"),
            "acquired_ns": 1, "release_requested_ns": 10, "released_ns": 11, "returncode": 0,
            "processes": {role: {"pid": pid, "start_ticks": 123,
                                 "cgroup": "0::/user.slice/user-1001.slice/app.slice/" + idle.UNITS[role]}
                          for role, pid in (("inhibitor", 55), ("transport", 56))}}
        self.files["input-isolation.json"] = {
            "policy": POLICY, "status": "released", "error": None, "release_verified_after_worker_exit": True,
            "hotplug_events": []}
        for name, value in self.files.items():
            atomic_json(self.directory / name, value)
        self.audit()

    def audit(self, files=None):
        pilot.audit_suite_session(self.directory, self.state["target"], self.context, self.state,
                                  set(self.files) if files is None else files)

    def reject(self, name, keys, value):
        file = name + ".json"
        data = copy.deepcopy(self.files[file])
        row = data
        for key in keys[:-1]:
            row = row[key]
        row[keys[-1]] = value
        atomic_json(self.directory / file, data)
        with self.subTest(file=file, keys=keys), self.assertRaises(BenchError):
            self.audit()
        atomic_json(self.directory / file, self.files[file])

    def test_offline_session_binding_requires_both_receipts_and_unbroken_input_isolation(self):
        self.receipts()
        for file in self.files:
            with self.subTest(file=file), self.assertRaisesRegex(BenchError, "manifest"):
                self.audit(set(self.files) - {file})
        for name in ("vela-session", "vela-session-end"):
            self.reject(name, ["session", "User"], "1002")
            self.reject(name, ["session", "VTNr"], "7")
            self.reject(name, ["session", "Id"], "c8")
            self.reject(name, ["identity", "components", "vela-compositor", "start_ticks"], 500)
            self.reject(name, ["private_slice"], "fixture")
        self.reject("input-isolation", ["hotplug_events"], [{"action": "remove"}])
        self.reject("input-isolation", ["release_verified_after_worker_exit"], False)
        for keys, value in ((["held", "uid"], 1000), (["released", "pid"], 56),
                            (["processes", "inhibitor", "cgroup"], "0::/other.slice"),
                            (["released", "status"], "active"), (["acquired_ns"], 2),
                            (["returncode"], 1), (["release_requested_ns"], 9)):
            self.reject("vela-idle-inhibitor", keys, value)
        self.state["plan"].pop("input_policy")
        with self.assertRaisesRegex(BenchError, "Incomplete"):
            self.audit()

    def test_applied_and_bracketing_readbacks_require_physical_conditions(self):
        self.receipts("plasma")
        self.reject("plasma-conditions-before", ["end_monotonic_ns"], 6)
        self.reject("plasma-conditions-after", ["begin_monotonic_ns"], 3)
        for name in ("plasma-conditions", "plasma-conditions-before", "plasma-conditions-after"):
            self.reject(name, ["brightness", "value"], 45)
            self.reject(name, ["brightness", "bus"], 4)
            self.reject(name, ["power_sources", "AC"], "0")
            self.reject(name, ["power_profile"], "balanced")
            self.reject(name, ["output_identities", "DP-1", "edid_sha256"], "f" * 64)
            self.reject(name, ["outputs", 0, "scale"], 1.25)
            self.reject(name, ["outputs", 0, "modes", 0, "refresh_mhz"], 59940)
            self.reject(name, ["outputs", 0, "priority"], 0)
            self.reject(name, ["outputs", 1, "enabled"], True)
        self.state["conditions_snapshot"]["profile"]["mode"]["width"] = 800
        with self.assertRaisesRegex(BenchError, "profile"):
            self.audit()

    def test_replay_rejects_applied_panel_dimming_even_when_request_remains_at_maximum(self):
        self.receipts("plasma", panel=True)
        for name in ("plasma-conditions", "plasma-conditions-before", "plasma-conditions-after"):
            self.reject(name, ["brightness", "actual"], 99)

    def test_initially_unknown_power_preserves_applied_and_bracketing_values(self):
        from vela_bench.energy import SampledConditions
        from vela_bench.qualification import audit_pilot

        self.receipts()
        snapshot = self.state["conditions_snapshot"]
        snapshot["power_sources"] = {"AC": None}
        state = dict(stage="done", result="passed", cleanup_errors=[], conditions_restore={"status": "passed"},
                     conditions_snapshot=snapshot, plan={"instrument_calibration": False, "presentation_probe": False},
                     campaign_block={"measurement_executed": True, "block": {"phase": "overhead"}})
        atomic_json(self.directory / "state.json", state)
        result = audit_pilot(self.directory, "vela", instruments=False)
        self.assertEqual(result["observed_power_sources"], {"AC": "1"})
        for suffix in ("", "-before"):
            name = f"vela-conditions{suffix}.json"
            atomic_json(self.directory / name, dict(self.files[name], power_sources={"AC": None}))
        state["power_readbacks"] = {"vela": [{"AC": "1"}, {"AC": None}]}
        atomic_json(self.directory / "state.json", state)
        result = audit_pilot(self.directory, "vela", instruments=False)
        self.assertEqual(result["observed_power_sources"], {"AC": "1"})
        state["power_readbacks"]["vela"].append({"AC": "0"})
        atomic_json(self.directory / "state.json", state)
        self.assertEqual(audit_pilot(self.directory, "vela", instruments=False)["status"], "failed")
        sampled = SampledConditions(snapshot)
        pilot.audit_suite_session(self.directory, "vela", self.context, self.state, sampled=sampled)
        self.assertEqual(sampled.sources, {"AC": "1"})
        self.assertEqual(snapshot["power_sources"], {"AC": None})

    def test_standalone_pilot_rechecks_panel_evidence_before_overhead_and_fault_acceptance(self):
        from vela_bench.host import FAULT_UNIT
        from vela_bench.qualification import audit_pilot

        self.receipts(panel=True)
        state = dict(stage="done", result="passed", cleanup_errors=[], conditions_restore={"status": "passed"},
                     conditions_snapshot=self.state["conditions_snapshot"],
                     campaign_block={"measurement_executed": True, "block": {"phase": "overhead"}},
                     plan={"instrument_calibration": False, "presentation_probe": False})
        observed = self.files["vela-conditions.json"]
        for fault in (None, "crash"):
            if fault:
                state.update(stage="failed", result="failed", fault_injected=fault, fault_uinput_cleanup="passed",
                             unit=FAULT_UNIT, supervision={"SERVICE_RESULT": "signal"})
            atomic_json(self.directory / "state.json", state)
            for change, expected in (({}, "passed"), ({"actual": 99}, "failed"), ({"actual": True}, "failed"),
                                     ({"actual": 99, "value": 99, "maximum": 99}, "failed"), ({"value": 99}, "failed")):
                with self.subTest(fault=fault, change=change):
                    receipt = dict(observed, brightness=dict(observed["brightness"], **change))
                    atomic_json(self.directory / "vela-conditions.json", receipt)
                    result = audit_pilot(self.directory, "vela", fault, instruments=False)
                    self.assertEqual(result["status"], expected, result)
            # Older panels may report only the requested level.
            legacy = copy.deepcopy(observed)
            del legacy["brightness"]["actual"]
            atomic_json(self.directory / "vela-conditions.json", legacy)
            self.assertEqual(audit_pilot(self.directory, "vela", fault, instruments=False)["status"], "passed")

    def test_workload_records_must_fit_the_guarded_physical_window(self):
        import json
        self.receipts()
        for name, row in (("resources-idle.json", {"samples": [{"begin_monotonic_ns": 6, "end_monotonic_ns": 7}]}),
                          ("resources-idle.json", {"controller_cleanup_end_monotonic_ns": 7}),
                          ("measurements.json", {"scenarios": {"scaling": {"capture": {"begin_monotonic_ns": 6}}}}),
                          ("desktop.json", {"actions": [{"injections": [{"after_monotonic_ns": 7}]}]}),
                          ("desktop-load-cpu.jsonl", {"monotonic_ns": 6}),
                          ("measure-input.jsonl", {"input_received_monotonic_ns": 0, "monotonic_ns": 6}),
                          ("measure-neutral-motion.jsonl", {"received_monotonic_ns": 7}),
                          ("producer-explicit.jsonl", {"observed_monotonic_ns": 7})):
            with self.subTest(name=name, row=row):
                path = self.directory / ("vela-" + name)
                encoded = json.dumps(row)
                path.write_text(encoded + "\n")
                pilot.audit_suite_session(self.directory, "vela", self.context, self.state)
                path.write_text(encoded.replace(": 7", ": 8").replace(": 6", ": 5") + "\n")
                with self.assertRaisesRegex(BenchError, "outside the physical workload window"):
                    pilot.audit_suite_session(self.directory, "vela", self.context, self.state)
                path.unlink()

    def test_commit_clock_is_bounded_only_in_the_session_clock_domain(self):
        import json
        self.receipts()
        path = self.directory / "vela-measure-input.jsonl"
        self.files[path.name] = None
        for clock, stamp in ((1, 6), (2, 1_000), (1, 5), (1, 8)):
            rows = [{"event": "clock", "presentation_clock_id": clock, "monotonic_clock_id": 1},
                    {"event": "commit", "commit_clock_ns": stamp, "monotonic_ns": 7}]
            path.write_text("".join(json.dumps(row) + "\n" for row in rows))
            with self.subTest(clock=clock, stamp=stamp):
                if clock == 2 or stamp == 6:
                    self.audit()
                else:
                    with self.assertRaisesRegex(BenchError, "commit clock outside"):
                        self.audit()

    def test_uid_accounting_must_contain_the_same_desktop_in_every_sample(self):
        self.receipts()
        self.state["campaign_block"]["block"]["phase"] = "overhead"
        identity = self.state["suite_identity"]
        rows = [dict(p, classification="session") for p in
                (identity["leader"], identity["manager"], *identity["components"].values())]
        rows.extend(dict(p, classification="benchmark-guard") for p in
                    self.files["vela-idle-inhibitor.json"]["processes"].values())
        for label in RESOURCES:
            name = f"vela-resources-{label}.json"
            self.files[name] = {"uid": 1001, "samples": [{"processes": rows}, {"processes": copy.deepcopy(rows)}]}
            atomic_json(self.directory / name, self.files[name])
        self.audit()
        self.reject("vela-resources-idle", ["uid"], 1002)
        self.reject("vela-resources-idle", ["samples", 0, "processes", -1, "pid"], 57)
        self.reject("vela-resources-local-application", ["samples", 1, "processes", 2, "start_ticks"], 900)
        self.reject("vela-resources-window-interaction", ["samples", 0, "processes", 1, "classification"],
                    "benchmark-workload")

    def test_worker_writes_and_reopens_a_fresh_pair_of_physical_receipts(self):
        self.receipts()
        layout = Layout(self.directory)
        layout.home.mkdir(parents=True)
        directory = self.directory / "live"
        directory.mkdir()
        state = self.state
        state["conditions_snapshot"]["power_sources"] = {"AC": None}
        for field in ("suite_identity", "suite_workload_start_ns", "suite_workload_end_ns"):
            del state[field]
        request = {"measurement_executed": True, "workload": "synthetic",
                   "block": {"phase": "motion", "id": "motion-vela-r1", "track": "client"}}
        state.update(stage="queued", display_manager_was_active=True, campaign_block=request,
                     campaign_run_id="a" * 32, result="pending")
        state["plan"].update(instrument_calibration=True, presentation_probe=True, autostart_inventory=[])
        atomic_json(directory / "state.json", state)
        host = SimpleNamespace(run=lambda cmd, **kw: SimpleNamespace(stdout="5" if cmd[0] == "fgconsole" else "active"))
        with ExitStack() as stack:
            def replace(name, **options):
                return stack.enter_context(patch("vela_bench.pilot." + name, **options))
            for name in ("require_current_home_isolation", "create_fixture", "greeter_release_preflight",
                         "quiesce_display_manager", "stop_user", "reset_profile", "reserve_vt", "os.chown",
                         "launch_session", "observe_session", "preserve_session_log"):
                replace(name, return_value=None)
            for name, result in {
                    "load_setup": {"uid": 1001, "gid": 1001}, "state_directory": directory,
                    "snapshot_conditions": state["conditions_snapshot"], "autostart_inventory": [],
                    "logind_sessions": [], "resolve_targets": state["plan"]["targets"],
                    "prepare_profile": {}, "prepare_cursor_profile": {}, "wait_session": self.files["vela-session.json"],
                    "verify_session": self.files["vela-session-end.json"], "apply_conditions": self.files["vela-conditions.json"],
                    "run_probe": {"status": "complete"}}.items():
                replace(name, return_value=result)
            for suffix in ("", "-before", "-after"):
                sample = self.files[f"vela-conditions{suffix}.json"]
                for clock in ("begin_monotonic_ns", "end_monotonic_ns"):
                    sample[clock] *= 10
            self.files["vela-idle-inhibitor.json"].update(release_requested_ns=100, released_ns=110)
            replace("time").monotonic_ns.side_effect = [60, 70]
            stack.enter_context(patch("vela_bench.activity.time")).monotonic_ns.side_effect = [
                10, 11, 31, 32, 51, 52, 71, 72]
            replace("run_input", side_effect=[{"status": "passed", "session_accounting": {"status": "passed"},
                          "metrics": {"injection_to_presentation_upper_ms": {"p50": t}}} for t in (5, 7, 45)])
            # Only the pre-calibration verification sees the charger online.
            checks = [self.files[f"vela-conditions{suffix}.json"] for suffix in ("", "-before", "-after")]
            initial = copy.deepcopy(checks[0])
            for check in checks:
                check["power_sources"] = {"AC": None}
            replace("verify_conditions", side_effect=[initial, *checks[1:]])
            guard = replace("InputIsolation").return_value
            guard.evidence.return_value = self.files["input-isolation.json"]
            guard.error = None
            inhibitor = stack.enter_context(patch("vela_bench.idle.IdleGuard")).return_value
            inhibitor.release.side_effect = lambda: atomic_json(directory / "vela-idle-inhibitor.json",
                                                                 self.files["vela-idle-inhibitor.json"])
            stack.enter_context(patch("vela_bench.campaign.block_request", return_value=request))
            stack.enter_context(patch("vela_bench.campaign.freeze_conditions"))
            stack.enter_context(patch("vela_bench.measurements.run_workload", return_value={"status": "passed"}))
            pilot.worker(host, layout)
            inhibitor.acquire.assert_called_once()
            inhibitor.check.assert_called()
            inhibitor.release.assert_called_once()
        recorded = read_json(directory / "state.json")
        self.assertEqual(recorded["result"], "passed")
        self.assertEqual(recorded["power_readbacks"]["vela"], [{"AC": "1"}, {"AC": None}, {"AC": None}])
        self.context["launcher_files"] = {"/tools/vela_bench/activity.py": "a" * 64}
        pilot.audit_suite_session(directory, "vela", self.context, recorded)
        recorded["system_activity"]["after-workload"]["begin_ns"] = 69
        with self.assertRaisesRegex(BenchError, "activity"):
            pilot.audit_suite_session(directory, "vela", self.context, recorded)
        del recorded["system_activity"]
        with self.assertRaises(BenchError):
            pilot.audit_suite_session(directory, "vela", self.context, recorded)
