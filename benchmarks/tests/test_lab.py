# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Private lab schedule, immutable checkpoints, failure recovery and labelling."""
import contextlib
import io
import json
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

import lab
from test_corpus import inventory
from test_diagnostics import encode, stream
from vela_bench import BenchError
from vela_bench.archive import atomic_json, read_json


class PrivateIdentities(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.binaries = {"tools/vela-bench-probe": "1" * 64}
        self.enterContext(patch("private_renderer.audit", return_value={"status": "observed"}))

    def test_repeated_loads_require_the_same_vcpus_and_vulkan_queue_per_series(self):
        from test_suite import fixture
        _, blocks = fixture(phases=["slow-apps"])
        client, desktop = blocks[:2]
        identities = {}
        lab.check_workloads(identities, client)
        lab.check_workloads(identities, desktop)
        data = client["audit"]["measurements"]["scenarios"]
        workers = data["cpu"]["contention"]["source"]["workers"]
        workers[0]["pid"] += 12
        lab.check_workloads(identities, client)
        for item, field in ((workers[0], "cpu"), (data["gpu"]["contention"]["source"], "queue_family"),
                            (data["implicit"]["producer"]["device"], "queue_family")):
            with self.subTest(field=field), patch.dict(item, {field: 6}):
                with self.assertRaisesRegex(BenchError, "placement client"):
                    lab.check_workloads(identities, client)
                other = dict(client, target="plasma")
                lab.check_workloads(identities.copy(), other)

    def test_scaling_description_and_application_runtime_must_match(self):
        from test_suite import fixture
        _, blocks = fixture(phases=["scaling", "overhead"])
        scaling = next(b for b in blocks if b["phase"] == "scaling")
        idle = next(b for b in blocks if b["phase"] == "overhead" and b["target"] == scaling["target"])
        tools = inventory()
        scaling["audit"]["measurements"]["corpus_inventory"] = tools
        qt = tools["qt-wayland"]["description"]
        work = idle["audit"]["measurements"]["scenarios"]["local-application"]["resources"]["workload"]
        qt.update(font_sha256=work["font_sha256"], toolkit_version=work["toolkit_version"],
                  local_workload=work["method"])
        identities = {}
        lab.check_workloads(identities, scaling)
        lab.check_workloads(identities, idle)
        for key in ("method", "font_sha256", "toolkit_version"):
            with self.subTest(key=key), patch.dict(work, {key:"changed"}), self.assertRaisesRegex(BenchError, "application"):
                lab.check_workloads(identities, idle)
        revised = dict(tools, **{"gtk-wayland": dict(tools["gtk-wayland"], binary_sha256="e"*64)})
        with patch.dict(scaling["audit"]["measurements"], corpus_inventory=revised), self.assertRaisesRegex(BenchError, "corpus"):
            lab.check_workloads(identities, scaling)

    def test_control_identity_and_exit_status_match_the_plan_and_raw_stream(self):
        block = lab.schedule(["vela"], ["motion"], True, 0)[0]
        atomic_json(self.root / "development-scope.json", {"physical_acceptance": False})
        atomic_json(self.root / "selftest-result.json", {
            "status": "passed", "target": "vela", "physical_acceptance": False,
            "controls": [*lab.SCENARIOS, "input", "input-capture", "input-delay"],
            "real_user_manager": True, "cleanup_verified": True})
        for label, delay in lab.SCENARIOS.items():
            raw = encode(stream(lab.FRAMES, delay))
            (self.root / f"vela-{label}.jsonl").write_text(raw)
            atomic_json(self.root / f"vela-{label}.json", {
                "status": "complete", "target": "vela", "returncode": 0, "scenario": label,
                "frames": lab.FRAMES, "client_delay_ms": delay, "probe_sha256": "1" * 64,
                "metrics": lab.parse_probe(raw, delay=delay)})
        calibration = {"target": "vela", "method": "test",
                       "metrics": {"method": "test", "injection_to_presentation_upper_ms": {"p50": 5}}}
        self.enterContext(patch("lab.calibration_evidence", return_value={"input": calibration}))
        self.assertEqual(lab.audit_case(block, self.root, self.binaries)["control_p50_ms"], {"input": 5})
        with self.assertRaisesRegex(BenchError, "vela-bench-probe"):
            lab.audit_case(block, self.root, {})
        path = self.root / "vela-baseline.json"
        original = read_json(path)
        for key, value in (("target", "plasma"), ("scenario", "client-delay"), ("returncode", 1),
                           ("returncode", False), ("client_delay_ms", 40), ("frames", 10),
                           ("probe_sha256", "2" * 64), ("probe_sha256", None), ("metrics", {})):
            with self.subTest(key=key, value=value), self.assertRaises(BenchError):
                atomic_json(path, {**original, key: value})
                lab.audit_case(block, self.root, self.binaries)
        atomic_json(path, original)
        calibration["target"] = "plasma"
        with self.assertRaisesRegex(BenchError, "calibration"):
            lab.audit_case(block, self.root, self.binaries)

    def test_full_scaling_checks_each_tool_against_the_frozen_build(self):
        block = lab.schedule(["plasma"], ["scaling"], True, 0)[1]
        atomic_json(self.root / "development-scope.json",
                    {"physical_acceptance": False, "mode": "full", "profile": {}})
        tools = inventory()
        for index, tool in enumerate(sorted(set(lab.corpus.CASES.values()))):
            self.binaries["tools/" + tool] = str(index) * 64
        for item in tools.values():
            item["binary_sha256"] = self.binaries["tools/" + item["tool"]]
        result = {"corpus_inventory": tools, "corpus_availability": {"browser-wayland": {"status": "unsupported"}}}
        self.enterContext(patch("p4_fixture.audit", return_value=result))
        self.enterContext(patch("lab.suite.case_coverage", return_value=dict.fromkeys(block["primary_cases"], "valid")))
        self.enterContext(patch("lab.series.statistics_by_block", return_value=[]))
        self.assertEqual(lab.audit_case(block, self.root, self.binaries)["toolkits"], result["corpus_availability"])
        for case, item in tools.items():
            with self.subTest(case=case), patch.dict(item, binary_sha256="b" * 64), \
                    self.assertRaisesRegex(BenchError, item["tool"]):
                lab.audit_case(block, self.root, self.binaries)
        del self.binaries["tools/vela-bench-corpus-web"]
        with self.assertRaisesRegex(BenchError, "vela-bench-corpus-web"):
            lab.audit_case(block, self.root, self.binaries)


class PrivateLab(unittest.TestCase):
    def setUp(self):
        stack = self.enterContext(contextlib.ExitStack())
        self.root = Path(stack.enter_context(tempfile.TemporaryDirectory()))
        self.folder = self.root / "evidence"
        self.out = stack.enter_context(contextlib.redirect_stdout(io.StringIO()))
        self.err = stack.enter_context(contextlib.redirect_stderr(io.StringIO()))
        self.binaries = {"tools/vela-bench-probe": "1" * 64}
        self.identity = stack.enter_context(patch("lab.environment", return_value={
            "source_fingerprint": "abcd", "binaries": self.binaries}))
        snapshot = lab.activity.snapshot
        stack.enter_context(patch("lab.activity.snapshot", side_effect=lambda: snapshot(self.root)))
        self.privileges = stack.enter_context(patch("lab.os.geteuid", return_value=1000))
        self.launch = stack.enter_context(patch("lab.private_run", side_effect=self.fake_launch))
        self.check = stack.enter_context(patch("lab.audit_case", side_effect=self.fake_audit))
        self.failed_block = None
        self.fatal = False

    def fake_launch(self, block, folder, build):
        self.assertTrue(folder.is_dir())
        (folder / "test.log").write_text("started\n")
        if self.fatal:
            raise lab.selftest.CleanupError("could not check owned slice")
        if block["id"] == self.failed_block:
            raise BenchError("instrument <failed>")
        (folder / "evidence").mkdir()
        atomic_json(folder / "evidence" / "raw.json", {"phase": block["phase"]})

    def fake_audit(self, block, path, binaries, *, identities):
        self.assertEqual(binaries, self.binaries)
        self.assertEqual(read_json(path / "raw.json"), {"phase": block["phase"]})
        renderer = {"status": "observed", "renderer": "fixture"}
        if block["phase"] == "controls":
            return {"control_p50_ms": {"input": 5}, "renderer": renderer}
        return {"profile": {"mode": "1920x1080"}, "case_status": dict.fromkeys(block["primary_cases"], "valid"),
                "series": [], "metric_gaps": [], "renderer": renderer, "primary_complete": True}

    def fresh(self):
        return lab.main(["--output", str(self.folder), "--fast", "--target", "vela", "--phase", "motion"])

    def test_activity_is_outside_the_private_session_and_reopened(self):
        self.assertEqual(self.fresh(), 0)
        plan = read_json(self.folder / "plan.json")
        self.assertEqual(plan["activity_method"], lab.activity.METHOD)
        self.assertIn("No thermal zones available", (self.folder / "report.html").read_text())
        first = self.folder / plan["blocks"][0]["id"]
        sample = first / "attempt-1" / "activity.json"
        data = read_json(sample)
        self.assertEqual(set(data), set(lab.activity.SESSION))
        data["after-session"]["begin_ns"] = data["before-session"]["end_ns"]
        atomic_json(sample, data)
        record = read_json(first / "complete.json")
        record["files"] = lab.digests(sample.parent)
        atomic_json(first / "complete.json", record)
        with self.assertRaisesRegex(BenchError, "activity"):
            lab.verify(self.folder)

    def test_resume_and_audit_compare_repetitions_with_the_original_workload(self):
        workload = "first"

        def verify(block, path, binaries, *, identities):
            if block["track"] == "client":
                if identities.setdefault("workload", workload) != workload:
                    raise BenchError("changed input")
            return self.fake_audit(block, path, binaries, identities=identities)

        self.check.side_effect = verify
        self.failed_block = "motion-vela-r3"
        self.assertEqual(lab.main(["--output", str(self.folder), "--target", "vela", "--client-only",
                                   "--phase", "motion"]), 1)
        self.failed_block = None

        def different(block, path, binaries, *, identities):
            nonlocal workload
            workload = "other" if block["repetition"] == 3 else "first"
            return verify(block, path, binaries, identities=identities)

        self.check.side_effect = different
        self.assertEqual(lab.main(["--resume", str(self.folder)]), 1)
        self.assertIn("changed input", lab.verify(self.folder)["failed"]["motion-vela-r3"]["error"])
        self.check.side_effect = verify
        workload = "first"
        self.assertEqual(lab.main(["--resume", str(self.folder)]), 0)
        self.check.side_effect = different
        with self.assertRaisesRegex(BenchError, "changed input"):
            lab.verify(self.folder)

    def test_schedule_and_fixed_commands(self):
        self.assertEqual(lab.main(["--plan", "--fast"]), 0)
        order = json.loads(self.out.getvalue())["order"]
        self.assertEqual(len(order), 18)
        self.assertEqual(order[0], "controls-vela-r1")
        self.launch.assert_not_called()
        self.identity.assert_not_called()
        full = lab.schedule(["vela", "plasma"], list(lab.MEASUREMENTS), False, 1)
        self.assertEqual(len(full), 54)
        self.assertEqual(len({b["id"] for b in full}), 54)
        self.assertEqual(len(lab.schedule(["plasma"], ["overhead"], True, 0)), 2)
        commands = {b["id"]: lab.launch(b, self.root)[0] for b in full}
        for target in ("vela", "plasma"):
            for phase in ("responsiveness", "motion", "slow-apps"):
                self.assertIn("--p2-" + phase, commands[f"{phase}-{target}-r1"])
                self.assertIn(phase, commands[f"desktop-{phase}-{target}-r1"])
            self.assertIn("--resources", commands[f"overhead-{target}-r1"])
        self.assertIn("--full", commands["scaling-plasma-r1"])
        for value in (True, -1, 2**32):
            with self.assertRaises(BenchError):
                lab.schedule(["vela"], ["motion"], True, value)

    def test_no_physical_acceptance_and_tamper_detection(self):
        self.assertEqual(self.fresh(), 0)
        data = lab.verify(self.folder)
        self.assertTrue(data["virtual_matrix_complete"])
        for field in ("physical_acceptance", "full_suite_complete", "performance_comparison_available"):
            self.assertIs(data[field], False)
        self.assertEqual(lab.main(["--audit", str(self.folder)]), 0)
        self.assertEqual(self.launch.call_count, 3)
        self.assertIn("Physical acceptance", (self.folder / "report.html").read_text())
        self.assertIn("gap in this client stream", (self.folder / "report.html").read_text())
        folder = self.folder / "motion-vela-r1" / "attempt-1"
        (folder / "evidence" / "raw.json").write_text("{}")
        for mode in ("--audit", "--resume"):
            self.assertEqual(lab.main([mode, str(self.folder)]), 2)
        self.assertIn("Changed evidence", self.err.getvalue())
        self.assertEqual(self.launch.call_count, 3)

    def test_sensitivity_profile_is_explicit_and_never_part_of_default_results(self):
        baseline = lab.schedule(["vela"], ["slow-apps"], False, 0, client_only=True)
        diagnostic = lab.schedule(["vela"], ["slow-apps"], False, 0, client_only=True, vela_sync_test=True)
        self.assertEqual(len(baseline), 6)
        for normal, probe in zip(baseline, diagnostic):
            self.assertEqual(normal["id"], probe["id"])
            self.assertNotIn("--vela-sync-test", lab.launch(normal, self.root)[0])
            self.assertIn("--vela-sync-test", lab.launch(probe, self.root)[0])
        for target, phase, client in (("plasma", "motion", True), ("vela", "motion", False),
                                      ("vela", "overhead", True)):
            with self.assertRaises(BenchError):
                lab.schedule([target], [phase], True, 0, client_only=client, vela_sync_test=True)
        self.assertEqual(lab.main(["--output", str(self.folder), "--target", "vela", "--client-only",
                                   "--fast", "--phase", "motion", "--vela-sync-test"]), 0)
        self.assertTrue(lab.verify(self.folder)["selection"]["vela_sync_test"])
        self.assertIn("Diagnostic Vela session", (self.folder / "report.html").read_text())

    def test_measurements_wait_for_this_repetitions_controls(self):
        self.failed_block = "controls-vela-r1"
        self.assertEqual(self.fresh(), 1)
        self.assertEqual(self.launch.call_count, 1)
        self.assertFalse(lab.verify(self.folder)["accepted"])
        self.failed_block = None
        self.assertEqual(lab.main(["--resume", str(self.folder)]), 0)
        self.assertEqual(self.launch.call_count, 4)

    def test_retry_failed_block_only(self):
        self.failed_block = "motion-vela-r1"
        self.assertEqual(self.fresh(), 1)
        self.assertEqual(self.launch.call_count, 3)
        data = lab.verify(self.folder)
        self.assertEqual(list(data["failed"]), [self.failed_block])
        self.assertFalse(data["virtual_matrix_complete"])
        self.assertNotIn("<failed>", (self.folder / "report.html").read_text())
        atomic_json(self.folder / "summary.json", dict(data, failed={}))
        with self.assertRaisesRegex(BenchError, "summary"):
            lab.verify(self.folder)
        self.failed_block = None
        self.assertEqual(lab.main(["--resume", str(self.folder)]), 0)
        self.assertEqual(self.launch.call_count, 4)
        verified = lab.verify(self.folder)
        self.assertEqual(verified["failed"], {})
        self.assertEqual(verified["accepted"]["motion-vela-r1"]["attempt"], 2)
        self.assertTrue((self.folder / "motion-vela-r1/attempt-1/failed.json").is_file())

    def test_interrupt_records_auditable_partial_work_and_retries_only_the_unfinished_block(self):
        def stop(block, directory, build):
            self.fake_launch(block, directory, build)
            if block["track"] == "client":
                raise KeyboardInterrupt

        self.launch.side_effect = stop
        self.assertEqual(self.fresh(), 130)
        self.assertEqual(self.launch.call_count, 2)
        partial = lab.verify(self.folder)
        self.assertFalse(partial["virtual_matrix_complete"])
        self.assertEqual(list(partial["accepted"]), ["controls-vela-r1"])
        self.assertEqual(partial["failed"], {"motion-vela-r1": {"attempt": 1, "error": "Interrupted by operator"}})
        self.assertIn("Interrupted by operator", (self.folder/"report.html").read_text())
        events = [json.loads(row) for row in (self.folder/"events.jsonl").read_text().splitlines()]
        self.assertEqual(events[-1]["event"], "interrupted")
        self.launch.side_effect = self.fake_launch
        self.assertEqual(lab.main(["--resume", str(self.folder)]), 0)
        self.assertEqual(self.launch.call_count, 4)
        data = lab.verify(self.folder)
        self.assertTrue(data["virtual_matrix_complete"])
        self.assertEqual(data["accepted"]["controls-vela-r1"], partial["accepted"]["controls-vela-r1"])
        self.assertEqual(data["accepted"]["motion-vela-r1"]["attempt"], 2)
        self.assertEqual(data["accepted"]["desktop-motion-vela-r1"]["attempt"], 1)
        self.assertTrue((self.folder/"motion-vela-r1/attempt-1/failed.json").is_file())

    def test_cleanup_error_aborts_following_launches(self):
        self.fatal = True
        self.assertEqual(self.fresh(), 2)
        self.assertEqual(self.launch.call_count, 1)
        self.assertEqual(list(lab.verify(self.folder)["failed"]), ["controls-vela-r1"])

    def test_resume_rebuilds_missing_partial_summary_without_repeating_unsupported_work(self):
        def partial(block, *args, **kwargs):
            result = self.fake_audit(block, *args, **kwargs)
            if block["track"] == "client":
                result["primary_complete"] = False
                result["case_status"][block["primary_cases"][0]] = "unsupported"
            return result

        self.check.side_effect = partial
        self.assertEqual(self.fresh(), 1)
        (self.folder / "summary.json").unlink()
        (self.folder / "report.html").unlink()
        self.launch.reset_mock()
        self.assertEqual(lab.main(["--resume", str(self.folder)]), 1)
        self.launch.assert_not_called()
        self.assertFalse(lab.verify(self.folder)["virtual_matrix_complete"])
        self.assertTrue((self.folder / "report.html").exists())

    def test_identity_change_and_incompatible_summary(self):
        self.assertEqual(self.fresh(), 0)
        self.identity.return_value = {"source_fingerprint": "changed"}
        self.assertEqual(lab.main(["--resume", str(self.folder)]), 2)
        self.assertIn("Build, sources or environment changed", self.err.getvalue())
        self.assertEqual(lab.main(["--audit", str(self.folder)]), 0)
        plan = read_json(self.folder / "plan.json")
        plan["blocks"].pop()
        plan["fingerprint"] = lab.fingerprint({k: v for k, v in plan.items() if k != "fingerprint"})
        atomic_json(self.folder / "plan.json", plan)
        with self.assertRaisesRegex(BenchError, "selection"):
            lab.verify(self.folder)
        self.assertEqual(self.launch.call_count, 3)

    def test_new_path_and_unprivileged_user_required(self):
        self.folder.mkdir()
        self.assertEqual(self.fresh(), 2)
        self.privileges.return_value = 0
        with self.assertRaises(SystemExit):
            self.fresh()
        self.launch.assert_not_called()
