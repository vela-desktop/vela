# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""P5 coordinator, acceptance and archive tests. No real sessions or host changes."""

import contextlib
import copy
import errno
import io
import json
import signal
from types import SimpleNamespace
import unittest
from unittest.mock import patch

from vela_bench import BenchError, campaign, cli, desktop, measurements, platform_workloads, series, suite
from vela_bench.archive import atomic_json, read_json
from vela_bench.discovery import file_hash
from vela_bench.model import fingerprint
from vela_bench.report import compare_archives, compare_results


def fake_result(phase, track, *, unsupported=None, value=10):
    """Controller doubles only. The individual raw auditors have dedicated tests."""
    module = {"client": measurements, "desktop": desktop, "platform": platform_workloads}[track]
    names = suite.scenarios(phase, track)
    data = {"status": "passed", "method": module.VERSION, "spec": module.SPEC, "phase": phase,
            "uid": 1001, "failures": [], "family_complete": False}
    device = {"vendor_id": 1, "device_id": 2, "drm_major": 226, "drm_minor": 128, "driver_id": 1,
              "driver_version": 2, "api_version": 3, "timestamp_period_ns": 1, "timestamp_valid_bits": 64, "uid": 1001}
    producer = {"device": dict(device, sync_fd_source="semaphore", queue_family=1, compute_only_queue=True),
                "submitted": 10, "completed": 10, "presented": 9, "discarded": 0,
                "gpu_duration_ms": {"p50": 150, "p95": 154, "max": 156}}
    gpu = {"source": dict(device, queue_family=0, graphics_queue=True),
           "kind": "gpu", "jobs": 100, "timestamp_span_fraction": 0.9}
    cpu = {"source": {"allowed_cpus": 2, "workers": [{"cpu": 0, "pid": 41}, {"cpu": 1, "pid": 42}]},
           "kind": "cpu", "worker_count": 2, "mean_worker_cpu_fraction": .9}
    if track == "desktop":
        if phase == "slow-apps":
            data["loads"] = {"explicit": {"metrics": producer}, "implicit": {"metrics": copy.deepcopy(producer)},
                             "gpu": {"metrics": gpu}, "cpu": {"metrics": cpu}}
        data["actions"] = [{"id": name, "metrics": {"first_observed_response_lower_ms": 3,
                            "first_observed_response_upper_ms": 22, "maximum_capture_gap_ms": 140},
                            "captures": [{"image_file": "sample.png"}]} for name in names]
        return data
    data["scenarios"] = {}
    if phase == "scaling":
        data.update(corpus_uid=1001, corpus_inventory={},
                    corpus_availability={tool: {"status": "unsupported" if tool == unsupported else "supported"}
                                         for tool in suite.TOOLKITS})
    if phase == "slow-apps":
        data["contention_uid"] = 1001
    distribution = {"p50": value, "p95": value + 1, "max": value + 7, "samples": 100}
    for name in names:
        sample = {}
        if phase in ("responsiveness", "slow-apps"):
            sample["input"] = dict.fromkeys(("injection_to_presentation_lower_ms", "injection_to_presentation_upper_ms",
                                             "injection_to_client_receipt_ms", "client_receipt_to_presentation_ms"),
                                            distribution)
        if phase in ("motion", "slow-apps"):
            sample["motion"] = {"presentation_intervals_ms": distribution, "submission_to_presentation_ms": distribution,
                                "presented": 600, "submitted": 600, "discarded": 0, "gaps_over_1_5_refresh_periods": 2}
        if phase == "slow-apps" and name in ("explicit", "implicit"):
            sample["producer"] = copy.deepcopy(producer)
        if phase == "slow-apps" and name in ("cpu", "gpu"):
            sample["contention"] = cpu if name == "cpu" else gpu
        if phase == "scaling":
            if name.startswith(f"corpus-{unsupported}-"):
                continue
            sample.update(metrics={"offscreen_pixels": 0, "different_pixels": 17}, image_file="sample.png")
        if phase == "overhead":
            energy = {k: {"status": "unsupported", "reason": "no meter"} for k in ("system-energy", "component-energy")}
            sample["resources"] = {"cpu_seconds": 2.5, "cpu_percent_one_logical_cpu": 3.2,
                                   "session_pss_mib_median": 42, "pss_mib_median": 44, "samples": 30,
                                   "energy": energy, "workload": {"verified_actions": 24}}
            if name == "local-application":
                sample["resources"]["workload"] = {"method": "qt-table-local-v1", "verified_steps": 48,
                                                   "font_sha256": "f"*64, "toolkit_version": "6.9.2"}
        data["scenarios"][name] = sample
    return data


def fixture(*, fast=True, phases=None, targets=("vela", "plasma"), unsupported=None, sync=False, environment=None):
    context = {"uid": 1001, "corpus_inventory": {},
               "environment": {"kernel": "test", "packages": {"status": "observed", "manager": "rpm",
                                                             "versions": {"glibc": "2.42-1", "qt6-qtbase": "6.10",
                                                                          "libwayland-client": "1.24",
                                                                          "mesa-vulkan-drivers": "26.3"}}},
               "targets": {t: {"components": {"shell": {"sha256": "1" * 64}}} for t in targets},
               "launcher_files": {"tool": "a" * 64}}
    if environment is not None:
        context["environment"] = environment
    plan = campaign.execution_selection(context, list(targets), case="suite", fast=fast, seed=0,
                                        phases=phases, exercise=False, vela_sync_test=sync)
    plan["context"] = context
    blocks = []
    for item in plan["blocks"]:
        result = fake_result(item["phase"], item["track"], unsupported=unsupported, value=10 + item["repetition"])
        key = "desktop_observation" if item["track"] == "desktop" else "measurements"
        blocks.append(dict(item, status="complete", audit={"status": "passed", key: result}))
    return plan, blocks


class Coverage(unittest.TestCase):
    def test_tail_status_uses_distribution_count_instead_of_frame_count(self):
        for n in (None, 1, 99):
            self.assertIn("p95 unavailable", campaign.tail_status({"samples": n, "p95": 90}))
        self.assertEqual(campaign.tail_status({"samples": 100, "p95": 19.5}), "p95 19.500 ms (n=100)")

    def test_missing_package_evidence_preserves_measurements_but_blocks_comparison(self):
        for env in ({}, {"packages": {"status": "unavailable"}}):
            plan, blocks = fixture(phases=["responsiveness"], environment=env)
            data = suite.summarize(plan, blocks)
            self.assertTrue(data["selection_complete"])
            self.assertTrue(data["series"])
            self.assertFalse(data["runtime_packages_observed"])
            self.assertFalse(data["performance_comparison_available"])

    def test_exact_five_family_matrix_fast_and_normal(self):
        for fast in (True, False):
            plan, blocks = fixture(fast=fast)
            data = suite.summarize(plan, blocks)
            self.assertTrue(data["selection_complete"])
            self.assertTrue(data["full_suite_complete"])
            self.assertIs(data["replicated_selection"], not fast)
            self.assertEqual(len(blocks), 16 if fast else 48)
            self.assertTrue(all(b["independent_blocks"] == (1 if fast else 3) for b in data["series"]))
            self.assertEqual(len(data["case_status"]["scaling-vela-r1"]), 125)
            self.assertEqual(len(data["case_status"]["desktop-slow-apps-plasma-r1"]), 24)
            self.assertEqual(data["case_status"]["overhead-vela-r1"]["idle/system-energy"], "unsupported")
            self.assertEqual(data["valid_repetitions"]["plasma"]["scaling"]["platform"]["100-opened"], 1 if fast else 3)
            self.assertTrue(data["desktop_comparison"]["differences"])
            self.assertFalse(any(row["scenario"] == "launcher-0" for row in data["series"]))

    def test_gap_in_one_native_block_prevents_full_coverage(self):
        plan, blocks = fixture(fast=False)
        for stage, status in (("not-run", "not-run"), ("failed", "failed"), ("interrupted", "invalid")):
            item = next(b for b in blocks if b["id"] == "desktop-motion-plasma-r2")
            item.update(status=stage, audit={})
            data = suite.summarize(plan, blocks)
            self.assertFalse(data["full_suite_complete"])
            self.assertFalse(data["performance_comparison_available"])
            self.assertEqual(data["case_status"][item["id"]]["window-drag"], status)
            self.assertEqual(data["valid_repetitions"]["plasma"]["motion"]["desktop"]["window-drag"], 2)

    def test_gpu_identity_matches_between_workloads_and_targets(self):
        plan, blocks = fixture(phases=["slow-apps"])
        data = suite.summarize(plan, blocks)
        self.assertTrue(data["consistent_load_device"])
        loads = blocks[1]["audit"]["desktop_observation"]["loads"]
        load = loads["gpu"]["metrics"]
        for mode in ("explicit", "implicit"):
            loads[mode]["metrics"]["device"]["driver_version"] = 99
        load["source"]["driver_version"] = 99
        data = suite.summarize(plan, blocks)
        self.assertFalse(data["consistent_load_device"])
        self.assertFalse(data["performance_comparison_available"])
        load["source"] = dict(load["source"], api_version=1)
        with self.assertRaisesRegex(BenchError, "Vulkan"):
            suite.summarize(plan, blocks)

    def test_b3_placement_is_stable_per_track_and_distinct_from_the_lab_gpu_identity(self):
        plan, blocks = fixture(phases=["slow-apps"], fast=False)
        for i, block in enumerate(blocks):
            if block["track"] == "desktop":
                source = block["audit"]["desktop_observation"]["loads"]["cpu"]["metrics"]["source"]
                for worker in source["workers"]:
                    worker["cpu"] += 2
                    worker["pid"] += 10 * i
        data = suite.summarize(plan, blocks)
        self.assertTrue(data["performance_comparison_available"])
        self.assertTrue(data["replicated_selection"])
        client = blocks[0]
        device = data["load_devices"][client["id"]]
        self.assertEqual(device["placement"]["worker_cpus"], [0, 1])
        self.assertEqual(device["placement"]["queues"]["explicit"]["queue_family"], 1)
        self.assertEqual(device["placement"]["queues"]["gpu"]["queue_family"], 0)
        self.assertNotIn("placement", suite.gpu_identity(client))
        loads = blocks[-1]["audit"]["desktop_observation"]["loads"]
        loads["cpu"]["metrics"]["source"]["workers"][0]["cpu"] = 5
        data = suite.summarize(plan, blocks)
        self.assertFalse(data["consistent_load_device"])
        self.assertFalse(data["replicated_selection"])
        self.assertFalse(data["performance_comparison_available"])
        self.assertTrue(data["series"])

    def test_b3_queue_changes_are_detected_for_each_mode(self):
        for mode in ("explicit", "implicit", "gpu"):
            plan, blocks = fixture(phases=["slow-apps"])
            sample = blocks[0]["audit"]["measurements"]["scenarios"][mode]
            queue = sample["contention"]["source"] if mode == "gpu" else sample["producer"]["device"]
            queue["queue_family"] = 7
            with self.subTest(mode=mode):
                data = suite.summarize(plan, blocks)
                self.assertFalse(data["consistent_load_device"])
                self.assertFalse(data["performance_comparison_available"])

    def test_subset_and_diagnostic_flags_are_independent(self):
        plan, blocks = fixture(phases=["responsiveness"], sync=True)
        data = suite.summarize(plan, blocks)
        self.assertTrue(data["selection_complete"])
        self.assertFalse(data["full_suite_complete"])
        self.assertEqual(data["families"]["motion"], "not-selected")
        self.assertFalse(data["performance_comparison_available"])

    def test_unsupported_corpus_cannot_hide_behind_pattern_success(self):
        plan, blocks = fixture(unsupported="browser-wayland")
        data = suite.summarize(plan, blocks)
        self.assertEqual(data["families"]["scaling"], "incomplete")
        self.assertEqual(data["case_status"]["scaling-vela-r1"]["corpus-browser-wayland-125-restored"], "unsupported")
        self.assertEqual(data["case_status"]["scaling-vela-r1"]["125-restored"], "valid")
        self.assertFalse(data["selection_complete"])

    def test_rehashing_cannot_remove_a_track_or_a_required_case(self):
        for mutation in ("omit", "shrink", "duplicate-action", "counter"):
            plan, blocks = fixture(phases=["motion"])
            if mutation == "duplicate-action":
                actions = blocks[1]["audit"]["desktop_observation"]["actions"]
                actions[-1] = actions[0]
            elif mutation == "omit":
                for rows in (blocks, plan["blocks"], plan["execution"]["blocks"]):
                    rows.pop(1)
            elif mutation == "counter":
                plan["execution"]["repetitions"] = 3
            else:
                plan["blocks"][1]["primary_cases"].pop()
            execution = plan["execution"]
            execution.pop("fingerprint")
            execution["fingerprint"] = fingerprint(execution)
            with self.subTest(mutation=mutation), self.assertRaises(BenchError):
                suite.summarize(plan, blocks)

    def test_reopen_complete_p2_v4_schedule_but_reject_mixed_methods_and_specs(self):
        for fault in (None, "mixed", "spec"):
            plan, blocks = fixture(fast=False, phases=["motion"])
            spec = measurements.SPEC_V4
            execution = plan["execution"]
            for rows in (plan["blocks"], execution["blocks"], blocks):
                for block in rows:
                    if block["track"] != "client" or (fault == "mixed" and block["target"] == "vela"):
                        continue
                    block.update(workload=spec["version"], measurement_spec=measurements.SPEC if fault == "spec" else spec)
                    if "audit" in block:
                        block["audit"]["measurements"].update(method=spec["version"], spec=spec)
            execution.pop("fingerprint")
            execution["fingerprint"] = fingerprint(execution)
            with self.subTest(fault=fault):
                if fault is None:
                    self.assertTrue(suite.summarize(plan, blocks)["selection_complete"])
                else:
                    with self.assertRaisesRegex(BenchError, "fixed desktop-suite matrix"):
                        suite.summarize(plan, blocks)

    def test_environment_loader_identity_and_mixed_workload_cannot_be_substituted(self):
        for change in ("context", "profile", "mixed", "instrument"):
            plan, blocks = fixture(fast=False, phases=["motion"])
            if change == "context":
                plan["context"]["environment"]["kernel"] = "different"
            elif change == "profile":
                plan["execution"]["vela_runtime_environment"] = {"VELA_SCANOUT": "0"}
            elif change == "instrument":
                plan["context"]["launcher_files"].clear()
            else:
                for rows in (plan["blocks"], plan["execution"]["blocks"], blocks):
                    rows[0]["workload"] = "p2-neutral-client-v3"
                blocks[0]["audit"]["measurements"]["method"] = "p2-neutral-client-v3"
            execution = plan["execution"]
            execution.pop("fingerprint")
            execution["fingerprint"] = fingerprint(execution)
            with self.subTest(change=change), self.assertRaises(BenchError):
                suite.summarize(plan, blocks)

    def test_aggregate_keeps_intervals_and_suppresses_near_zero_ratios(self):
        plan, blocks = fixture(phases=["responsiveness"], fast=False)
        rows = suite.summarize(plan, blocks)["series"]
        self.assertEqual(next(r["median"] for r in rows if r["metric"].endswith("upper_ms/p50")), 12)
        for row in rows:
            if not row["interval"]:
                row["median"] = 0.001
        differences, excluded = series.contrasts(rows, rows, "vela", "plasma", 3)
        self.assertFalse(excluded)
        self.assertTrue(all(row["relative_percent"] is None for row in differences))
        interval = next(r for r in differences if r["metric"] == "first_observed_response")
        self.assertEqual(interval["right_minus_left"], [-19, 19])
        with self.assertRaises(BenchError):
            series.statistics_by_block([blocks[0], blocks[0]])


class ArchiveComparison(unittest.TestCase):
    def setUp(self):
        plan, blocks = fixture(phases=["motion"], fast=False)
        self.left = dict(suite.summarize(plan, blocks), plan=plan, blocks=blocks, run_id="a"*32,
                         stage="done", execution_complete=True, resolved_conditions={"mode": "native"})
        self.right = copy.deepcopy(self.left)
        self.right["run_id"] = "b"*32

    def test_compare_matches_actual_order_of_accepted_attempts(self):
        blocks = self.left["blocks"]
        for i, block in enumerate(blocks):
            block["pilot_run_id"] = f"{i:032x}"
        events = [dict(event="block-start", block={"id": b["id"]}, pilot_run_id=b["pilot_run_id"]) for b in blocks]
        self.left["execution_order"] = campaign.execution_order(blocks, events)
        retry = [dict(events[0], pilot_run_id="a"*32), *events[1:], events[0]]
        self.right["execution_order"] = campaign.execution_order(blocks, retry)
        self.assertEqual(self.right["execution_order"][-1], blocks[0]["id"])
        self.assertFalse(compare_results(self.left, self.right)["performance_comparison_available"])
        with self.assertRaisesRegex(BenchError, "every completed"):
            campaign.execution_order(blocks, events[:-1])
        with self.assertRaisesRegex(BenchError, "Ambiguous"):
            campaign.execution_order(blocks, [*events, events[0]])

    def test_shared_partial_runtime_cannot_qualify_release_deltas(self):
        for archive in (self.left, self.right):
            archive["plan"]["context"]["environment"]["packages"]["versions"] = {"glibc": "2.42-1"}
        result = compare_results(self.left, self.right, target="vela")
        self.assertFalse(result["performance_comparison_available"])
        self.assertFalse(result["targets"]["vela"]["metrics"])

    def test_external_vela_update_allows_matched_metrics_and_surfaces_artifact_change(self):
        self.right["plan"]["context"]["targets"]["vela"]["components"]["shell"]["sha256"] = "9"*64
        result = compare_results(self.left, self.right)
        self.assertTrue(result["performance_comparison_available"])
        self.assertTrue(result["replicated"])
        self.assertFalse(result["observed_metadata_match"])
        self.assertTrue(result["targets"]["vela"]["metrics"])
        self.assertFalse(result["targets"]["plasma"]["compatible"])
        with self.assertRaises(BenchError):
            compare_results(self.left, self.right, target="gnome")

    @staticmethod
    def display_profile():
        from test_conditions import plasma
        from vela_bench.conditions import desired_profile
        outputs = plasma()
        for row in outputs:
            row["modes"].append(dict(row["modes"][0], id="slow", preferred=False, refresh_mhz=50000))
        return desired_profile(outputs)

    def test_kscreen_renumbering_and_enumeration_order_do_not_block_release_comparison(self):
        self.right["plan"]["context"]["targets"]["vela"]["components"]["shell"]["sha256"] = "9"*64
        self.left["blocks"][0]["profile"] = self.display_profile()
        profile = self.right["blocks"][0]["profile"] = self.display_profile()
        profile["outputs"].reverse()
        for row in profile["outputs"]:
            row["current_mode_id"] = row["modes"][0]["id"] = "161"
            row["modes"][1]["id"] = "159"
            row["modes"].reverse()
        before = copy.deepcopy(profile)
        result = compare_results(self.left, self.right, target="vela")
        self.assertTrue(result["performance_comparison_available"])
        self.assertEqual([d["field"] for d in result["differences"]], ["targets.vela.components.shell.sha256"])
        self.assertEqual(profile, before)

    def test_physical_output_changes_still_withhold_deltas(self):
        self.left["blocks"][0]["profile"] = self.display_profile()
        for change in ({"current_mode_id": "slow"}, {"scale": 1.5}, {"name": "DP-2"},
                       {"rotation": 2}, {"vrr": 1}, {"x": 1}, {"priority": 2}, {"enabled": False}):
            with self.subTest(change=change):
                profile = self.right["blocks"][0]["profile"] = self.display_profile()
                profile["outputs"][0].update(change)
                self.assertFalse(compare_results(self.left, self.right)["performance_comparison_available"])
        for field in ("width", "height", "refresh_mhz"):
            with self.subTest(field=field):
                profile = self.right["blocks"][0]["profile"] = self.display_profile()
                profile["outputs"][0]["modes"][1][field] += 1
                self.assertFalse(compare_results(self.left, self.right)["performance_comparison_available"])

    def test_missing_or_ambiguous_active_mode_cannot_be_normalized(self):
        for duplicate in (False, True):
            with self.subTest(duplicate=duplicate), self.assertRaisesRegex(BenchError, "mode"):
                profile = self.right["blocks"][0]["profile"] = self.display_profile()
                row = profile["outputs"][0]
                if duplicate:
                    row["modes"][1]["id"] = row["current_mode_id"]
                else:
                    row["current_mode_id"] = "unrelated"
                compare_results(self.left, self.right)

    def test_different_methods_drivers_or_conditions_withhold_deltas(self):
        for change in ("kernel", "mode", "workload", "profile", "installation", "same-run", "incomplete", "diagnostic"):
            other = copy.deepcopy(self.right)
            if change == "kernel":
                other["plan"]["context"]["environment"]["kernel"] = "different"
            elif change == "mode":
                other["resolved_conditions"]["mode"] = "new"
            elif change == "workload":
                other["plan"]["blocks"][0]["workload"] = "other"
            elif change == "profile":
                other["blocks"][1]["profile"] = {"primary": "other"}
            elif change == "installation":
                other["plan"]["context"]["launcher_files"]["tool"] = "2"*64
            elif change == "same-run":
                other["run_id"] = self.left["run_id"]
            elif change == "incomplete":
                other["selection_complete"] = False
            else:
                other["plan"]["vela_sync_test"] = True
            with self.subTest(change=change):
                result = compare_results(self.left, other)
                self.assertFalse(result["performance_comparison_available"])
                self.assertTrue(all(not t["metrics"] for t in result["targets"].values()))


class LocalApplicationComparison(unittest.TestCase):
    @staticmethod
    def archive(run_id, fast, *, change=None, targets=("vela", "plasma")):
        plan, blocks = fixture(phases=["overhead"], fast=fast, targets=targets)
        # Standalone B5 has no B4 corpus inventory.
        plan["context"].pop("corpus_inventory")
        for index, block in enumerate(blocks):
            scenario = block["audit"]["measurements"]["scenarios"]["local-application"]
            work = scenario["resources"]["workload"]
            work.update(pid=100 + index + ord(run_id), start_ticks=200 + index, viewport_paints=50 + index)
            if change:
                change(index, work)
        return dict(suite.summarize(plan, blocks), plan=plan, blocks=blocks, run_id=run_id*32,
                    stage="done", execution_complete=True, resolved_conditions={"mode": "native"})

    def test_polling_and_completion_driven_resource_windows_cannot_be_compared(self):
        left, right = self.archive("a", False), self.archive("b", False)
        right["plan"]["context"]["targets"]["vela"]["components"]["shell"]["sha256"] = "9"*64
        self.assertTrue(compare_results(left, right, target="vela")["performance_comparison_available"])
        old = platform_workloads.SPEC_V7
        for blocks in (left["plan"]["blocks"], left["plan"]["execution"]["blocks"], left["blocks"]):
            for block in blocks:
                block.update(workload=old["version"], measurement_spec=old)
        result = compare_results(left, right, target="vela")
        self.assertFalse(result["performance_comparison_available"])
        self.assertFalse(result["targets"]["vela"]["metrics"])
        self.assertTrue(any("workloads" in row["field"] for row in result["differences"]))

    def test_external_update_requires_same_actual_application_but_allows_new_processes(self):
        for fast in (True, False):
            left = self.archive("a", fast)
            other = self.archive("b", fast)
            other["plan"]["context"]["targets"]["vela"]["components"]["shell"]["sha256"] = "9"*64
            self.assertTrue(compare_results(left, other, target="vela")["performance_comparison_available"])
            for field, value in (("font_sha256", "d"*64), ("toolkit_version", "6.10"), ("method", "changed")):
                with self.subTest(fast=fast, field=field):
                    right = self.archive("b", fast, change=lambda i, work: work.update({field: value}))
                    result = compare_results(left, right, target="vela")
                    self.assertFalse(result["performance_comparison_available"])
                    self.assertTrue(any(row["field"].endswith("." + field) for row in result["differences"]))

    def test_within_campaign_drift_blocks_even_identically_mixed_archives(self):
        def change(index, work):
            if index == 1:
                work["font_sha256"] = "d"*64

        for fast, targets in ((True, ("vela", "plasma")), (False, ("vela",))):
            with self.subTest(fast=fast):
                left = self.archive("a", fast, change=change, targets=targets)
                right = self.archive("b", fast, change=change, targets=targets)
                self.assertTrue(left["selection_complete"])
                self.assertFalse(left["replicated_selection"])
                self.assertFalse(left["performance_comparison_available"])
                self.assertIn("font", left["desktop_comparison"]["omitted"][0]["reason"])
                result = compare_results(left, right, target="vela")
                self.assertFalse(result["performance_comparison_available"])
                self.assertIn("font", result["reason"])

    def test_missing_identity_withholds_deltas_even_when_the_omission_matches(self):
        missing = self.archive("a", True, change=lambda i, work: work.pop("font_sha256"))
        self.assertFalse(missing["performance_comparison_available"])
        self.assertFalse(compare_results(missing, dict(missing, run_id="b"*32))["performance_comparison_available"])

    def test_local_application_must_match_the_frozen_qt_tool_when_present(self):
        plan, blocks = fixture(phases=["scaling", "overhead"])
        description = {"local_workload": "qt-table-local-v1", "font_sha256": "f"*64, "toolkit_version": "6.9.2"}
        plan["context"]["corpus_inventory"]["qt-wayland"] = {"description": description}
        self.assertTrue(suite.summarize(plan, blocks)["performance_comparison_available"])
        description["toolkit_version"] = "6.9.3"
        self.assertFalse(suite.summarize(plan, blocks)["performance_comparison_available"])


class SuiteCampaign(unittest.TestCase):
    """Exercise all 16 blocks and the export boundary with instrument doubles."""

    def setUp(self):
        from test_campaign import CalibrationCampaign
        CalibrationCampaign.setUp(self)
        self.fail_plasma = False
        self.unsupported = None
        self.context = fixture()[0]["context"]
        self.context["input_policy"] = "fixture"
        self.host = SimpleNamespace(run=lambda *args, **kwargs: SimpleNamespace(stdout="--idle-inhibit"))
        for descriptor in self.context["targets"].values():
            descriptor.update(packages={"status": "observed"}, artifact={"source_revision": "a"*40},
                              binary_source_revision="a"*40)
        self.sleep = patch("vela_bench.campaign.time.sleep").start()
        self.context["environment"]["literal"] = "<script>unsafe</script>"
        self.setup["files"][str(self.layout.helper.parent / "vela-pattern")] = "fixture"
        patch("vela_bench.campaign.require_desktop_instruments").start()
        patch("vela_bench.campaign.require_load_instruments").start()
        patch("vela_bench.platform_workloads.require_window_instruments").start()
        self.qt = patch("vela_bench.platform_workloads.require_local_application",
                        return_value={"font_sha256": "f"*64, "toolkit_version": "6.9.2"}).start()
        patch("vela_bench.pilot.audit_suite_session").start()
        patch("vela_bench.corpus.describe_inventory", return_value={}).start()
        patch("vela_bench.campaign.audit_pilot", return_value={"status": "passed", "checks": {"restored": True}}).start()
        for name in ("vela_bench.workloads.audit_measurements", "vela_bench.desktop.audit_observation"):
            patch(name, side_effect=lambda path, *_: read_json(path / "fixture.json")).start()

    def fake_begin(self, host, targets, **options):
        from test_campaign import CalibrationCampaign
        CalibrationCampaign.fake_begin(self, host, targets, **options)
        path = self.layout.base / "pilots" / options["run_id"]
        target = targets[0]
        request = campaign.block_request(self.layout, options["campaign_run_id"], options["campaign_block_id"], target)
        block = request["block"]
        self.assertEqual(options["calibrate"], block["phase"] != "overhead")
        state = read_json(path / "state.json")
        descriptor = {"components": self.context["targets"][target]["components"], "binary_source_revision": None}
        plan = {"targets": {target: descriptor}, "input_policy": "fixture"}
        atomic_json(path / f"{target}-session.json", {"session": {"User": "1001"}})
        atomic_json(path / "state.json", dict(state, campaign_block=request, plan=plan,
                                              launcher_files=self.context["launcher_files"]))
        atomic_json(path / "block-workload.json", dict(request, status="passed"))
        atomic_json(path / "fixture.json", fake_result(block["phase"], block["track"], unsupported=self.unsupported))

    def run_suite(self, **params):
        with contextlib.redirect_stdout(io.StringIO()):
            return campaign.execute(self.host, case="suite", assume_yes=True, layout=self.layout,
                                    fast=params.pop("fast", True), **params)

    def export(self):
        return campaign.export_campaign(self.layout.path("exports"), campaign.latest(self.layout), self.layout)

    def test_report_regenerates_both_views_without_writing_evidence(self):
        self.assertEqual(self.run_suite(phases=["responsiveness"]), 0)
        directory = self.export()
        report = directory / "report.html"
        explorer = directory / "explorer.html"
        original = (report.read_bytes(), explorer.read_bytes())
        manifest = file_hash(directory / "manifest.json")
        self.assertNotIn("explorer.html", read_json(directory / "manifest.json")["files"])
        report.write_text("outdated")
        explorer.unlink()
        explorer.symlink_to(directory / "summary.json")
        with contextlib.redirect_stdout(io.StringIO()) as output:
            self.assertEqual(cli.main(["report", str(directory)]), 0)
        self.assertIn("explorer.html", output.getvalue())
        self.assertFalse(explorer.is_symlink())
        self.assertEqual((report.read_bytes(), explorer.read_bytes()), original)
        self.assertEqual(file_hash(directory / "manifest.json"), manifest)
        self.assertTrue(campaign.read_export(directory)["selection_complete"])
        report.write_text("last good report")
        (directory / "summary.json").write_text("{}")
        with contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(cli.main(["report", str(directory)]), 2)
        self.assertEqual(report.read_text(), "last good report")
        self.assertEqual(explorer.read_bytes(), original[1])

    def test_early_v11_collector_deltas_must_match_recomputed_values(self):
        def with_collector(host, targets, **options):
            self.fake_begin(host, targets, **options)
            path = self.layout.base / "pilots" / options["run_id"] / "fixture.json"
            result = read_json(path)
            idle = result["scenarios"]["idle"]["resources"]
            idle.update(collector_cpu_seconds=1 if targets[0] == "vela" else 2, collector_children_cpu_seconds=.5)
            atomic_json(path, result)

        self.begin.side_effect = with_collector
        def early_total(row):
            return series_default(row) and not row["metric"].startswith("collector_")

        series_default = series.idle_total
        with patch.object(series, "idle_total", early_total):
            self.assertEqual(self.run_suite(phases=["overhead"]), 0)
            directory = self.export()
        summary = read_json(directory / "summary.json")
        old = summary["desktop_comparison"]["differences"]
        totals = [row for row in old if series.idle_total(row)]
        self.assertEqual(len(totals), 2)
        current = campaign.read_export(directory)["desktop_comparison"]["differences"]
        self.assertEqual(current, [row for row in old if not series.idle_total(row)])

        for fault in ("partial", "changed"):
            altered = copy.deepcopy(summary)
            rows = altered["desktop_comparison"]["differences"]
            if fault == "partial":
                rows.remove(totals[0])
            else:
                rows[rows.index(totals[0])]["right_minus_left"] = 42
            atomic_json(directory / "summary.json", altered)
            manifest = read_json(directory / "manifest.json")
            manifest["files"]["summary.json"] = file_hash(directory / "summary.json")
            atomic_json(directory / "manifest.json", manifest)
            with self.subTest(fault=fault), self.assertRaisesRegex(BenchError, "five-family"):
                campaign.read_export(directory)

    def test_activity_in_rehashed_summary_and_checkpoint_must_match_pilot(self):
        from vela_bench import activity

        def with_activity(host, targets, **options):
            self.fake_begin(host, targets, **options)
            path = self.layout.base / "pilots" / options["run_id"] / "state.json"
            samples = {stage: activity.snapshot(self.layout.root) for stage in activity.PHYSICAL}
            atomic_json(path, dict(read_json(path), system_activity=samples))

        self.begin.side_effect = with_activity
        self.assertEqual(self.run_suite(phases=["overhead"]), 0)
        directory = self.export()
        data = campaign.read_export(directory)
        block = data["blocks"][0]
        checkpoint = f"attempts/{block['id']}-complete.json"
        complete = read_json(directory / checkpoint)
        manifest = read_json(directory / "manifest.json")
        for audit in (block["audit"], complete["audit"]):
            audit["system_activity"]["samples"]["before-workload"]["load_1m"] = 42.0
        for name, value in (("summary.json", data), (checkpoint, complete)):
            atomic_json(directory / name, value)
            manifest["files"][name] = file_hash(directory / name)
        atomic_json(directory / "manifest.json", manifest)
        with self.assertRaisesRegex(BenchError, "differs from raw pilot evidence"):
            campaign.read_export(directory)

    def test_platform_block_must_use_the_planned_qt_application_even_without_scaling(self):
        self.qt.return_value["font_sha256"] = "b" * 64
        self.assertEqual(self.run_suite(phases=["overhead"]), 1)
        saved = campaign.latest(self.layout)
        self.assertEqual(saved["measurement_blocks_executed"], 0)
        self.assertIn("planned local application", saved["blocks"][0]["error"])

    def test_complete_reopen_render_compare_and_reject_rehashed_coverage(self):
        self.assertEqual(self.run_suite(), 0)
        self.assertEqual(self.sleep.call_count, suite.COUNTDOWN)
        first = self.export()
        saved = campaign.read_export(first)
        self.assertTrue(saved["full_suite_complete"])
        self.assertEqual(len(self.calls), 16)
        self.assertFalse(saved["replicated_selection"])
        self.assertNotIn("<script>", (first / "report.html").read_text())
        self.assertIn("Vela minus Plasma", (first / "report.html").read_text())
        self.context["targets"]["vela"]["components"]["shell"]["sha256"] = "4"*64
        self.assertEqual(self.run_suite(), 0)
        second = self.export()
        comparison = compare_archives(first, second, target="vela")
        self.assertTrue(comparison["performance_comparison_available"])
        self.assertFalse(comparison["replicated"])
        output = first.parent / "comparison.html"
        with contextlib.redirect_stdout(io.StringIO()) as stdout:
            self.assertEqual(cli.main(["compare", str(first), str(second), "--target", "vela", "--json",
                                       "--output", str(output)]), 0)
        self.assertEqual(json.loads(stdout.getvalue()), comparison)
        self.assertIn("Archive comparison", output.read_text())
        for field in ("case_status", "series", "metric_gaps", "valid_repetitions", "full_suite_complete",
                      "performance_comparison_available", "runtime_packages_observed", "execution_complete",
                      "failed_blocks", "qualification"):
            altered = dict(saved)
            if field == "qualification":
                altered[field] = {"status": "passed", "checks": {}}
            else:
                del altered[field]
            atomic_json(first / "summary.json", altered)
            manifest = read_json(first / "manifest.json")
            manifest["files"]["summary.json"] = file_hash(first / "summary.json")
            atomic_json(first / "manifest.json", manifest)
            with self.subTest(field=field), self.assertRaisesRegex(BenchError, "five-family"):
                campaign.read_export(first)

    def test_completed_attempt_cannot_replace_missing_suite_checkpoint(self):
        self.assertEqual(self.run_suite(), 0)
        data = campaign.latest(self.layout)
        root = self.layout.base / "campaigns" / data["run_id"]
        directory = root / "blocks" / data["blocks"][0]["id"]
        self.assertEqual(read_json(directory / "attempt-0001.json")["status"], "complete")
        (directory / "complete.json").unlink()
        with self.assertRaisesRegex(BenchError, "Missing completion checkpoint"):
            campaign.latest(self.layout)
        # Recheck at collection even when a summary predates the loss.
        with self.assertRaisesRegex(BenchError, "Missing completion checkpoint"):
            campaign.export_campaign(self.layout.path("exports"), data, self.layout)
        manifest = root / "manifest.json"
        atomic_json(manifest, dict(read_json(manifest), stage="interrupted"))
        with self.assertRaisesRegex(BenchError, "Missing completion checkpoint"):
            self.run_suite(resume=data["run_id"])
        self.assertEqual(len(self.calls), 16)

    def test_status_verifies_checkpoint_published_while_reading_attempt(self):
        self.assertEqual(self.run_suite(phases=["overhead"]), 0)
        data = campaign.latest(self.layout)
        root = self.layout.base / "campaigns" / data["run_id"]
        manifest = root / "manifest.json"
        atomic_json(manifest, dict(read_json(manifest), stage="running"))
        directory = root / "blocks" / data["blocks"][0]["id"]
        checkpoint = directory / "complete.json"
        record = read_json(checkpoint)
        checkpoint.unlink()

        def during_publish(path):
            if path == directory / "attempt-0001.json":
                atomic_json(checkpoint, record)
            return read_json(path)

        with patch.object(campaign, "read_json", side_effect=during_publish):
            current = campaign.latest(self.layout)
        self.assertEqual(current["blocks"][0], data["blocks"][0])
        self.assertFalse(current["full_suite_complete"])

    def test_live_status_is_provisional_and_never_opens_active_evidence(self):
        counts = []

        def watch(host, targets, **options):
            run = options["campaign_run_id"]
            out = io.StringIO()
            view = io.StringIO()
            with (patch.object(cli, "require_root"), patch.object(cli, "require_current_launcher"),
                  patch.object(cli, "trusted"), patch.object(cli, "Layout", return_value=self.layout),
                  patch.object(campaign, "completion", side_effect=AssertionError("checkpoint read")),
                  patch.object(campaign, "file_hash", side_effect=AssertionError("evidence read")),
                  patch.object(campaign, "latest", side_effect=AssertionError("full audit"))):
                for as_json, stream in ((True, out), (False, view)):
                    with contextlib.redirect_stdout(stream):
                        args = SimpleNamespace(command="status", run_id=run, json=as_json)
                        self.assertEqual(cli.live_checkpoint(args), 0)
            data = json.loads(out.getvalue())
            self.assertTrue(data["provisional"])
            self.assertEqual(data["kind"], "campaign-progress")
            self.assertEqual(data["scheduled_blocks"], 4)
            self.assertEqual(data["progress"]["block"], options["campaign_block_id"])
            self.assertNotIn("full_suite_complete", data)
            self.assertIn(options["campaign_block_id"], view.getvalue())
            self.assertIn("min remaining", view.getvalue())
            counts.append(data["checkpoint_count"])
            return self.fake_begin(host, targets, **options)

        self.begin.side_effect = watch
        self.fail_plasma = True
        self.assertEqual(self.run_suite(phases=["motion"]), 1)
        run = campaign.latest(self.layout)["run_id"]
        self.assertIsNone(campaign.running_progress(self.layout, run))
        self.fail_plasma = False
        self.assertEqual(self.run_suite(phases=["motion"], resume=run), 0)
        self.assertEqual(counts, [0, 1, 2, 2, 3])
        self.assertIsNone(campaign.running_progress(self.layout, run))
        self.assertTrue(campaign.read_export(self.export())["selection_complete"])

    def test_progress_count_cannot_replace_the_final_block_audit(self):
        self.assertEqual(self.run_suite(phases=["motion"]), 0)
        run = campaign.latest(self.layout)["run_id"]
        root = self.layout.base / "campaigns" / run
        manifest = read_json(root / "manifest.json")
        self.assertEqual(manifest["checkpoint_count"], 4)
        atomic_json(root / "manifest.json", dict(manifest, stage="running", checkpoint_count=5))
        with self.assertRaisesRegex(BenchError, "checkpoint count"):
            campaign.running_progress(self.layout, run)
        atomic_json(root / "manifest.json", manifest)
        next((root / "blocks").glob("*/complete.json")).unlink()
        with self.assertRaisesRegex(BenchError, "Missing completion"):
            campaign.latest(self.layout, run_id=run)

    def test_orphaned_execution_cannot_receive_cancellation_or_claim_live_status(self):
        self.assertEqual(self.run_suite(phases=["overhead"]), 0)
        run = campaign.latest(self.layout)["run_id"]
        root = self.layout.base / "campaigns" / run
        manifest = read_json(root / "manifest.json")
        # A crash can leave the last running checkpoint and active pointer
        # in place. Even another campaign/export holding the global lock
        # cannot establish that this particular coordinator is still alive.
        atomic_json(root / "manifest.json", dict(manifest, stage="running"))
        with campaign.campaign_lock(self.layout):
            status = campaign.running_progress(self.layout, run)
            self.assertEqual(status["stage"], "orphaned")
            with self.assertRaisesRegex(BenchError, "coordinator"):
                campaign.request_cancel(run, self.layout)
        self.assertFalse(list(root.glob("cancel-*.json")))
        pilot = self.layout.base / "pilots" / ("f" * 32)
        pilot.mkdir()
        atomic_json(self.layout.base / "active.json", {"run_id": pilot.name})
        for workers, owner in ((None, run), (BenchError("running"), run), (None, "d" * 32)):
            atomic_json(pilot / "state.json", {"stage": "restoring", "campaign_run_id": owner})
            out = io.StringIO()
            with (self.subTest(workers=workers), patch.object(cli, "require_root"),
                  patch.object(cli, "require_current_launcher"), patch.object(cli, "trusted"),
                  patch("vela_bench.pilot.trusted"),
                  patch.object(cli, "Layout", return_value=self.layout), contextlib.redirect_stdout(out),
                  patch.object(cli, "require_workers_stopped", side_effect=workers)):
                self.assertEqual(cli.live_checkpoint(SimpleNamespace(command="status", run_id=run, json=True)), 1)
                status = json.loads(out.getvalue())
                self.assertEqual(status["workers_stopped"], workers is None)
                self.assertEqual("recover" in status["action"], workers is None and owner == run)

    def test_incomplete_coverage_is_a_nonzero_exit_with_a_reopenable_report(self):
        self.unsupported = "qt-xwayland"
        self.assertEqual(self.run_suite(phases=["scaling"]), 1)
        data = campaign.read_export(self.export())
        self.assertTrue(data["execution_complete"])
        self.assertFalse(data["selection_complete"])
        self.assertEqual(data["stage"], "completed-with-failures")

    def test_normal_run_reopens_all_48_blocks_including_final_repetition(self):
        self.assertEqual(self.run_suite(fast=False, seed=5), 0)
        self.assertEqual(self.sleep.call_count, suite.COUNTDOWN)
        self.assertEqual(len(self.calls), 48)
        self.assertEqual(self.calls[:4], ["plasma", "plasma", "vela", "vela"])
        data = campaign.read_export(self.export())
        self.assertTrue(data["replicated_selection"])
        self.assertTrue(data["full_suite_complete"])
        self.assertTrue(data["performance_comparison_available"])
        self.assertEqual(data["valid_repetitions"]["plasma"]["motion"]["desktop"]["panel-close"], 3)
        self.assertEqual(data["valid_repetitions"]["vela"]["overhead"]["platform"]["local-application"], 3)
        self.assertTrue(all(row["independent_blocks"] == 3 for row in data["series"]))

    def test_resume_restarts_only_the_interrupted_track(self):
        self.fail_plasma = True
        self.assertEqual(self.run_suite(phases=["motion"]), 1)
        data = campaign.latest(self.layout)
        self.assertFalse(data["execution_complete"])
        self.assertEqual(self.calls, ["vela", "vela", "plasma"])
        self.fail_plasma = False
        self.assertEqual(self.run_suite(phases=["motion"], resume=data["run_id"]), 0)
        self.assertEqual(self.calls, ["vela", "vela", "plasma", "plasma", "plasma"])
        self.assertTrue(campaign.read_export(self.export())["selection_complete"])

    def test_partial_block_start_does_not_corrupt_the_failure_record_or_resume(self):
        append = campaign.append_event

        def partial(path, event, **options):
            if event["event"] == "block-start":
                with path.open("ab") as stream:
                    stream.write(b'{"event":"block-st')
                raise OSError(errno.ENOSPC, "disk full")
            return append(path, event, **options)

        with patch.object(campaign, "append_event", side_effect=partial), self.assertRaisesRegex(OSError, "disk full"):
            self.run_suite(phases=["overhead"])
        self.begin.assert_not_called()
        run = read_json(self.layout.base / "campaign-active.json")["run_id"]
        root = self.layout.base / "campaigns" / run
        self.assertEqual(campaign.read_events(root / "events.jsonl")[-1]["event"], "campaign-failed")
        fragment, = root.glob("events-interrupted-*.txt")
        self.assertEqual(bytes.fromhex(fragment.read_text()), b'{"event":"block-st')
        self.assertEqual(self.run_suite(phases=["overhead"], resume=run), 0)
        self.assertTrue(campaign.read_export(self.export())["selection_complete"])

    def test_cancel_during_final_audit_keeps_checkpoint_and_resume_only_finalizes(self):
        real_audit = campaign.audit_block

        def cancel_on_last(*args):
            result = real_audit(*args)
            if args[1]["id"] == "desktop-motion-plasma-r1":
                campaign.request_cancel(args[2]["run_id"], self.layout)
            return result

        with patch("vela_bench.campaign.audit_block", side_effect=cancel_on_last):
            self.assertEqual(self.run_suite(phases=["motion"]), 130)
        data = campaign.latest(self.layout)
        self.assertEqual(data["stage"], "interrupted")
        self.assertFalse(data["performance_comparison_available"])
        self.assertEqual(len(self.calls), 4)
        self.assertTrue(campaign.read_export(self.export())["execution_complete"])
        with self.assertRaisesRegex(BenchError, "active running"):
            campaign.request_cancel(data["run_id"], self.layout)
        self.assertEqual(self.run_suite(phases=["motion"], resume=data["run_id"]), 0)
        self.assertEqual(len(self.calls), 4)
        after = campaign.latest(self.layout)
        self.assertEqual(after["stage"], "done")
        self.assertNotEqual(data["execution_id"], after["execution_id"])
        with self.assertRaisesRegex(BenchError, "already completed"):
            self.run_suite(phases=["motion"], resume=data["run_id"])

    def launch_overhead(self):
        from vela_bench import pilot
        execute = campaign.execute

        def local(*args, **options):
            return execute(*args, layout=self.layout, **options)

        with (patch.object(pilot, "Host", return_value=self.host), patch.object(pilot, "require_root"),
              patch.object(campaign, "execute", side_effect=local), contextlib.redirect_stdout(io.StringIO())):
            return pilot.launcher_main(["campaign", "--case", "suite", "--phase", "overhead", "--fast", "--yes"])

    def test_ctrl_c_during_final_rehash_stops_live_progress_without_repeating_work(self):
        with patch.object(campaign, "inspect_campaign", side_effect=KeyboardInterrupt):
            self.assertEqual(self.launch_overhead(), 130)
        data = campaign.latest(self.layout)
        run_id = data["run_id"]
        self.assertEqual(data["stage"], "interrupted")
        self.assertIsNone(campaign.running_progress(self.layout, run_id))
        with self.assertRaisesRegex(BenchError, "active running"):
            campaign.request_cancel(run_id, self.layout)
        self.assertTrue(campaign.read_export(self.export())["execution_complete"])
        self.assertEqual(self.run_suite(phases=["overhead"], resume=run_id), 0)
        self.assertEqual(self.calls, ["vela", "plasma"])

    def test_ctrl_c_at_checkpoint_retains_only_atomically_committed_blocks(self):
        for committed in (False, True):
            def interrupt(path, data, *, save=committed):
                if path.name != "complete.json" or save:
                    atomic_json(path, data)
                if path.name == "complete.json":
                    raise KeyboardInterrupt

            self.calls.clear()
            with self.subTest(committed=committed):
                with patch.object(campaign, "atomic_json", side_effect=interrupt):
                    self.assertEqual(self.launch_overhead(), 130)
                data = campaign.read_export(self.export())
                self.assertEqual(data["stage"], "interrupted")
                self.assertEqual(data["blocks"][0]["status"], "complete" if committed else "interrupted")
                self.assertEqual(data["blocks"][1]["status"], "not-run")
                self.assertEqual(self.run_suite(phases=["overhead"], resume=data["run_id"]), 0)
                self.assertEqual(self.calls, ["vela", "plasma"] if committed else ["vela", "vela", "plasma"])

    def test_final_integrity_failure_cannot_leave_live_progress(self):
        inspect = campaign.inspect_campaign

        def changed(directory):
            next((self.layout.base / "pilots").glob("*/sample.jsonl")).write_text("different")
            return inspect(directory)

        with patch.object(campaign, "inspect_campaign", side_effect=changed), contextlib.redirect_stderr(io.StringIO()):
            self.assertEqual(self.launch_overhead(), 2)
        run_id = read_json(self.layout.base / "campaign-active.json")["run_id"]
        self.assertIsNone(campaign.running_progress(self.layout, run_id))
        with self.assertRaisesRegex(BenchError, "evidence changed"):
            campaign.latest(self.layout)
        with self.assertRaisesRegex(BenchError, "active running"):
            campaign.request_cancel(run_id, self.layout)

    def test_ctrl_c_after_done_does_not_reopen_the_campaign(self):
        def interrupt(path, data):
            atomic_json(path, data)
            if path.name == "manifest.json" and data.get("stage") == "done":
                raise KeyboardInterrupt

        with patch.object(campaign, "atomic_json", side_effect=interrupt):
            self.assertEqual(self.launch_overhead(), 130)
        self.assertEqual(campaign.read_export(self.export())["stage"], "done")

    def test_countdown_interrupt_is_durable_and_precedes_first_launch(self):
        self.sleep.side_effect = KeyboardInterrupt
        self.assertEqual(self.run_suite(phases=["overhead"]), 130)
        self.assertFalse(self.calls)
        data = campaign.read_export(self.export())
        self.assertEqual(data["stage"], "interrupted")
        self.assertTrue(all(b["status"] == "not-run" for b in data["blocks"]))

    def test_estimate_reuses_only_matched_target_phase_and_track(self):
        plan = fixture(phases=["motion"], fast=False)[0]
        blocks = plan["blocks"]
        estimates = {("vela", "motion", "client"): [21, 33]}
        self.assertEqual(suite.remaining_seconds(blocks[:1], estimates), 27)
        self.assertEqual(suite.remaining_seconds(blocks[1:4], estimates), suite.remaining_seconds(blocks[1:4], {}))

    def test_user_cancel_during_measurement_then_resume(self):
        def cancel(host, targets, **options):
            campaign.request_cancel(options["campaign_run_id"], self.layout)
            self.assertTrue(options["cancel_requested"]())
            return 130

        self.begin.side_effect = cancel
        self.assertEqual(self.run_suite(phases=["motion"]), 130)
        data = campaign.read_export(self.export())
        self.assertEqual(data["stage"], "interrupted")
        self.assertEqual(data["blocks"][0]["status"], "interrupted")
        self.assertEqual(data["blocks"][1]["status"], "not-run")
        self.assertFalse(data["full_suite_complete"])
        self.begin.side_effect = self.fake_begin
        self.assertEqual(self.run_suite(phases=["motion"], resume=data["run_id"]), 0)
        self.assertEqual(len(self.calls), 4)

    def test_unsupported_corpus_cannot_be_retried_with_identical_tools(self):
        self.unsupported = "browser-wayland"
        self.assertEqual(self.run_suite(phases=["scaling"]), 1)
        data = campaign.latest(self.layout)
        with self.assertRaisesRegex(BenchError, "No retryable blocks"):
            self.run_suite(phases=["scaling"], resume=data["run_id"])
        self.assertEqual(len(self.calls), 2)


class LiveCLI(unittest.TestCase):
    def setUp(self):
        self.run_id = "1" * 32
        self.enterContext(patch("vela_bench.cli.trusted"))
        self.enterContext(patch("vela_bench.cli.require_root"))
        self.enterContext(patch("vela_bench.cli.require_current_launcher"))
        self.out = self.enterContext(contextlib.redirect_stdout(io.StringIO()))
        self.enterContext(contextlib.redirect_stderr(io.StringIO()))

    def test_original_calibration_order_survives_sorted_json(self):
        for case in ("all", "calibrate", "calibration", "crash", "hang"):
            for seed in (0, 1):
                for targets in (["vela", "plasma"], ["plasma", "vela"]):
                    context = {"targets": {"plasma": {}, "vela": {}}}
                    plan = campaign.execution_selection(context, targets, case=case, seed=seed,
                                                        fast=False, phases=None, exercise=False)
                    plan["context"] = context
                    with (self.subTest(case=case, seed=seed, targets=targets),
                          patch("vela_bench.campaign.latest", return_value={"plan": plan, "stage": "interrupted"}),
                          patch("vela_bench.cli.run_calibration_campaign", return_value=0) as run):
                        self.assertEqual(cli.main(["resume", self.run_id, "--yes"]), 0)
                        self.assertEqual(run.call_args.args[1:4], (targets, case, seed))

    def test_running_status_displays_mode_and_planned_repetitions(self):
        for fast, mode, repetitions in ((True, "fast", 1), (False, "normal", 3)):
            plan = fixture(fast=fast, phases=["overhead"])[0]
            manifest = {"stage": "running", "checkpoint_count": 0, "execution_id": "2" * 32}
            block = plan["blocks"][0]["id"]
            manifest["progress"] = {"block": block, "target_version": "test", "attempt": 1,
                                    "elapsed_seconds": 60, "estimated_remaining_seconds": 300}
            with (self.subTest(mode=mode), patch.object(campaign, "campaign_header", return_value=(plan, manifest)),
                  patch.object(campaign, "_coordinator_alive", return_value=True),
                  patch.object(campaign, "latest", side_effect=AssertionError("full audit"))):
                output = io.StringIO()
                with contextlib.redirect_stdout(output):
                    self.assertEqual(cli.main(["status", self.run_id, "--json"]), 0)
                data = json.loads(output.getvalue())
                self.assertEqual(data["mode"], mode)
                self.assertEqual(data["planned_repetitions"], repetitions)
                output = io.StringIO()
                with contextlib.redirect_stdout(output):
                    self.assertEqual(cli.main(["status", self.run_id]), 0)
                self.assertIn(f"{mode} · {repetitions} repetition", output.getvalue())
                self.assertEqual(output.getvalue().count(block), 1)

    def test_status_report_cancel_and_resume_suite_by_id(self):
        plan = fixture(phases=["motion"], sync=True, targets=["vela"])[0]
        with (patch("vela_bench.campaign.latest", return_value={"plan": plan, "stage": "interrupted"}) as latest,
              patch("vela_bench.campaign.running_progress", return_value=None),
              patch("vela_bench.cli.run_calibration_campaign", return_value=0) as run):
            self.assertEqual(cli.main(["status", self.run_id, "--json"]), 0)
            self.assertEqual(json.loads(self.out.getvalue()), latest.return_value)
            self.assertEqual(cli.main(["resume", self.run_id, "--yes"]), 0)
            original = run.call_args.args[0]
            self.assertEqual(original.resume, self.run_id)
            self.assertTrue(original.vela_sync_test)
            self.assertTrue(original.fast)
            self.assertEqual(run.call_args.kwargs["phases"], ["motion"])
            self.assertEqual(run.call_args.args[2], "suite")
            latest.return_value["stage"] = "done"
            self.assertEqual(cli.main(["resume", self.run_id]), 2)
        with patch("vela_bench.cli.export_latest_campaign") as export:
            self.assertEqual(cli.main(["report", self.run_id, "--json"]), 0)
            self.assertEqual(export.call_args.kwargs, {"run_id": self.run_id, "as_json": True})
        with patch("vela_bench.campaign.request_cancel") as cancel:
            self.assertEqual(cli.main(["cancel", self.run_id]), 0)
            self.assertEqual(cancel.call_args.args[0], self.run_id)
            self.assertEqual(cli.main(["cancel", "different"]), 2)
            cancel.assert_called_once()

    def test_interruption_exports_its_own_run_and_execution(self):
        args = cli.parser().parse_args(["resume", self.run_id, "--yes"])
        args.resume = self.run_id
        with (patch("vela_bench.cli.subprocess.call", return_value=130) as run,
              patch("vela_bench.cli.export_latest_campaign") as export):
            self.assertEqual(cli.run_calibration_campaign(args, ["vela"], "suite"), 130)
            command = run.call_args.args[0]
            self.assertEqual(export.call_args.kwargs["run_id"], self.run_id)
            self.assertEqual(export.call_args.kwargs["execution_id"], command[command.index("--execution-id") + 1])

    def test_early_interruption_preserves_signal_handler_and_interruption_status(self):
        original = signal.getsignal(signal.SIGINT)
        args = cli.parser().parse_args(["run", "--phase", "motion"])
        with (patch("vela_bench.cli.subprocess.call", return_value=130),
              patch("vela_bench.cli.export_latest_campaign", side_effect=BenchError("no checkpoint"))):
            self.assertEqual(cli.run_calibration_campaign(args, ["vela"], "suite"), 130)
        self.assertIs(signal.getsignal(signal.SIGINT), original)
