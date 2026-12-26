# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Synthetic procfs, login and physical read-backs. No launcher or live seat."""

from contextlib import ExitStack, contextmanager
import copy
from pathlib import Path
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

from test_conditions import plasma
from vela_bench import BenchError, desktop, idle, pilot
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

    def receipts(self, target="vela"):
        self.bind(target)
        initial = plasma()
        profile = desired_profile(initial)
        identities = {row["name"]: {"connector": "card0-" + row["name"], "edid_sha256": "a" * 64}
                      for row in initial}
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

    @contextmanager
    def worker_session(self, *, desktop_track=False):
        self.receipts()
        layout = Layout(self.directory)
        layout.home.mkdir(parents=True)
        directory = self.directory / "live"
        directory.mkdir()
        state = self.state
        for field in ("suite_identity", "suite_workload_start_ns", "suite_workload_end_ns"):
            del state[field]
        request = {"measurement_executed": True, "workload": "synthetic",
                   "block": {"phase": "motion", "id": "motion-vela-r1", "track": "client"}}
        if desktop_track:
            request["workload"] = desktop.VERSION
            request["block"]["track"] = "desktop"
        state.update(stage="queued", display_manager_was_active=True, campaign_block=request,
                     campaign_run_id="a" * 32, result="pending")
        state["plan"].update(instrument_calibration=True, presentation_probe=True, autostart_inventory=[])
        atomic_json(directory / "state.json", state)
        host = SimpleNamespace(run=lambda cmd, **kw: SimpleNamespace(stdout="5" if cmd[0] == "fgconsole" else "active"))
        with ExitStack() as stack:
            def replace(name, **options):
                return stack.enter_context(patch("vela_bench.pilot." + name, **options))
            for name in ("require_current_home_isolation", "create_fixture", "greeter_release_preflight",
                         "quiesce_display_manager", "reset_profile", "reserve_vt", "os.chown",
                         "launch_session", "observe_session", "preserve_session_log"):
                replace(name, return_value=None)
            stop_user = replace("stop_user", return_value=None)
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
            replace("verify_conditions", side_effect=[self.files[f"vela-conditions{suffix}.json"]
                                                       for suffix in ("", "-before", "-after")])
            guard = replace("InputIsolation").return_value
            guard.evidence.return_value = self.files["input-isolation.json"]
            guard.error = None
            inhibitor = stack.enter_context(patch("vela_bench.idle.IdleGuard")).return_value
            inhibitor.release.side_effect = lambda: atomic_json(directory / "vela-idle-inhibitor.json",
                                                                 self.files["vela-idle-inhibitor.json"])
            stack.enter_context(patch("vela_bench.campaign.block_request", return_value=request))
            stack.enter_context(patch("vela_bench.campaign.freeze_conditions"))
            stack.enter_context(patch("vela_bench.measurements.run_workload", return_value={"status": "passed"}))
            yield host, layout, directory, stop_user
            inhibitor.acquire.assert_called_once()
            inhibitor.check.assert_called()
            inhibitor.release.assert_called_once()

    def test_worker_writes_and_reopens_a_fresh_pair_of_physical_receipts(self):
        with self.worker_session() as (host, layout, directory, _):
            pilot.worker(host, layout)
        recorded = read_json(directory / "state.json")
        self.assertEqual(recorded["result"], "passed")
        self.context["launcher_files"] = {"/tools/vela_bench/activity.py": "a" * 64}
        pilot.audit_suite_session(directory, "vela", self.context, recorded)
        recorded["system_activity"]["after-workload"]["begin_ns"] = 69
        with self.assertRaisesRegex(BenchError, "activity"):
            pilot.audit_suite_session(directory, "vela", self.context, recorded)
        del recorded["system_activity"]
        with self.assertRaises(BenchError):
            pilot.audit_suite_session(directory, "vela", self.context, recorded)

    @contextmanager
    def desktop_worker(self):
        with (self.worker_session(desktop_track=True) as (host, layout, directory, stop_user),
              patch("vela_bench.desktop.prepare_scene"),
              patch("vela_bench.desktop_spool.require_session_space") as space,
              patch("vela_bench.desktop_spool.CaptureSession", autospec=True) as session,
              patch("vela_bench.desktop.run_observation", return_value={"status": "passed", "failures": []}) as observe):
            yield host, layout, directory, stop_user, session.return_value
            space.assert_called_once_with(directory, self.state["conditions_snapshot"]["profile"], "motion")
            session.assert_called_once_with(directory, "vela")
            observe.assert_called_once()
            self.assertIs(observe.call_args.kwargs["spool"], session.return_value)
            if session.return_value.finish.called:
                self.assertIs(session.return_value.finish.call_args.args[0], observe.return_value)

    def test_desktop_worker_publishes_success_after_image_finalization(self):
        with self.desktop_worker() as (host, layout, directory, _, spool):
            pilot.worker(host, layout)
            spool.finish.assert_called_once()
            spool.abort.assert_not_called()
        self.assertEqual(read_json(directory / "state.json")["result"], "passed")
        self.assertEqual(read_json(directory / "block-workload.json")["status"], "passed")

    def test_desktop_worker_reports_delayed_image_failure_after_session_stop(self):
        with self.desktop_worker() as (host, layout, directory, stop_user, spool):
            def finish(result):
                # The first stop resets the account before login. Only the second ends the session.
                self.assertEqual(stop_user.call_count, 2)
                self.assertEqual(read_json(directory / "state.json")["suite_workload_end_ns"], 70)
                self.assertEqual(read_json(directory / "block-workload.json")["status"], "pending")
                result.update(status="failed", failures=["delayed write"])
            spool.finish.side_effect = finish
            pilot.worker(host, layout)
            spool.finish.assert_called_once()
            spool.abort.assert_not_called()
        recorded = read_json(directory / "state.json")
        self.assertEqual(recorded["result"], "failed")
        self.assertEqual(recorded["lifecycle_result"], "passed")
        self.assertIn("delayed write", recorded["error"])
        self.assertEqual(read_json(directory / "block-workload.json")["status"], "failed")

    def test_desktop_worker_aborts_images_on_failed_session_stop(self):
        with self.desktop_worker() as (host, layout, directory, stop_user, spool):
            stop_user.side_effect = [None, BenchError("session still active")]
            with self.assertRaisesRegex(BenchError, "session still active"):
                pilot.worker(host, layout)
            spool.finish.assert_not_called()
            spool.abort.assert_called_once_with()
        self.assertEqual(read_json(directory / "state.json")["result"], "failed")
        self.assertEqual(read_json(directory / "block-workload.json")["status"], "failed")
