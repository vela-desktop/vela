# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Coverage and reporting over synthetic P5 blocks, without sessions or I/O."""

import copy
from contextlib import redirect_stdout
from io import StringIO
import unittest
from unittest.mock import patch

from test_suite import fixture
from vela_bench import cli, presentation, report, suite


def archive(phase, *, change=None, **options):
    plan, blocks = fixture(phases=[phase], **options)
    if change:
        change(blocks)
    completed = all(b["status"] in ("complete", "failed") for b in blocks)
    data = suite.summarize(plan, blocks, finalized=completed)
    stage = "done" if data["selection_complete"] else "completed-with-failures" if completed else "interrupted"
    return dict(data, plan=plan, blocks=blocks, run_id="a"*32, stage=stage, execution_complete=completed,
                resolved_conditions={"mode": "native"})


def compare(left, right=None, **options):
    if right is None:
        right = copy.deepcopy(left)
    return report.compare_results(left, dict(right, run_id="b"*32), **options)


def render(data):
    with patch.object(presentation, "atomic_text") as write:
        presentation.render_suite("unused", data)
    return write.call_args.args[1]


def console(comparison):
    with patch.object(cli, "compare_archives", return_value=comparison), redirect_stdout(StringIO()) as output:
        if cli.main(["compare", "left", "right"]) != 0:
            raise AssertionError("Unexpected comparison failure")
    return output.getvalue()


class ComparisonGaps(unittest.TestCase):
    def test_conflicting_online_values_after_identical_unknown_snapshots_block_comparison(self):
        left = archive("overhead")
        left["resolved_conditions"]["power_sources"] = {"AC": None}
        left["blocks"][0]["audit"]["observed_power_sources"] = {"AC": "1"}
        right = copy.deepcopy(left)
        self.assertTrue(compare(left, right, target="vela")["performance_comparison_available"])
        right["blocks"][0]["audit"]["observed_power_sources"]["AC"] = "0"
        result = compare(left, right, target="vela")
        self.assertFalse(result["performance_comparison_available"])
        self.assertIn("observed_power_sources.AC", [row["field"] for row in result["differences"]])

    def test_external_update_requires_unchanged_b3_placement_even_when_counts_match(self):
        from test_contention import load_rows
        from vela_bench import contention

        def loaded(cpus, family):
            def change(blocks):
                for block in blocks:
                    rows = load_rows()
                    for worker in rows[0]["workers"]:
                        worker["cpu"] = cpus[worker["worker"]]
                    for sample in rows[1:-1]:
                        sample["cpu"] = cpus[sample["worker"]]
                    desktop = block["track"] == "desktop"
                    metrics = contention.metrics(rows, "cpu", [1_100_000_000, 12_200_000_000], 1001, capture=desktop)
                    if desktop:
                        loads = block["audit"]["desktop_observation"]["loads"]
                        loads["cpu"]["metrics"] = metrics
                        loads["implicit"]["metrics"]["device"]["queue_family"] = family
                    else:
                        block["audit"]["measurements"]["scenarios"]["cpu"]["contention"] = metrics
            return archive("slow-apps", targets=["vela"], change=change)

        baseline = loaded([0, 1], 1)
        for cpus, family, changed in (([2, 3], 1, "worker_cpus"), ([0, 1], 2, "queue_family")):
            with self.subTest(changed=changed):
                other = loaded(cpus, family)
                self.assertTrue(other["consistent_load_device"])
                result = compare(baseline, other)
                self.assertFalse(result["performance_comparison_available"])
                self.assertFalse(result["targets"]["vela"]["metrics"])
                self.assertTrue(any(row["field"].endswith(changed) for row in result["differences"]))

    def test_optional_sources_missing_on_both_sides_preserve_scoped_metrics(self):
        left = archive("overhead")
        comparison = compare(left, target="vela")
        self.assertTrue(comparison["performance_comparison_available"])
        outcome = comparison["targets"]["vela"]
        self.assertTrue(any(row["metric"] == "cpu_seconds" for row in outcome["metrics"]))
        self.assertFalse(any(row["unit"] in ("J", "W") for row in outcome["metrics"]))
        for side in ("left", "right"):
            cases = outcome["case_gaps"][side]
            self.assertEqual(len(cases), 20)
            self.assertTrue(all(c["status"] == "unsupported" and c["scope"] == "optional"
                                and c["target"] == "vela" and c["repetition"] == 1 for c in cases))
            self.assertEqual({c["reason"] for c in cases}, {"no meter", "No qualified session GPU counter"})
            self.assertEqual(comparison["coverage"][side]["families"]["motion"], "not-selected")
        html = presentation.comparison_html(comparison)
        # Both selected and filtered-out desktops remain visible for each archive.
        self.assertEqual(html.count("idle/system-energy"), 4)
        self.assertEqual(html.count("local-hash/gpu-memory"), 4)
        self.assertIn("Left archive", html)
        self.assertIn("Right archive", html)
        self.assertIn("No qualified session GPU counter", render(left))

    def test_filtered_or_unshared_desktops_preserve_optional_and_statistical_gaps(self):
        def missing(blocks):
            block = next(b for b in blocks if b["target"] == "plasma")
            sample = block["audit"]["measurements"]["scenarios"]["local-application"]["resources"]
            sample["energy"]["system-energy"]["reason"] = "BAT0 sampling failed"
            sample.update(collector_transport_in_uid_cpu_totals=True, collector_transport_samples=0)

        left = archive("overhead", change=missing)
        for right, target in ((archive("overhead"), "vela"), (archive("overhead", targets=["vela"]), None)):
            with self.subTest(target=target):
                result = compare(left, right, target=target)
                self.assertEqual(list(result["targets"]), ["vela"])
                self.assertEqual(result["performance_comparison_available"], target == "vela")
                coverage = result["coverage"]["left"]
                self.assertEqual(len(coverage["other_optional_gaps"]), 20)
                self.assertEqual(len(coverage["other_metric_gaps"]), 2)
                for key in ("other_optional_gaps", "other_metric_gaps"):
                    self.assertEqual({row["target"] for row in coverage[key]}, {"plasma"})
                for text in (console(result), presentation.comparison_html(result)):
                    self.assertEqual(text.count("BAT0 sampling failed"), 1)
                    self.assertIn("registered collector transport was never observed alive", text)
        unfiltered = compare(left)
        self.assertFalse(unfiltered["coverage"]["left"]["other_metric_gaps"])
        self.assertFalse(unfiltered["coverage"]["left"]["other_optional_gaps"])

    def test_b5_application_mismatch_blocks_comparative_charts_and_explains_why(self):
        def changed(blocks):
            sample = blocks[0]["audit"]["measurements"]["scenarios"]["local-application"]
            sample["resources"]["workload"]["font_sha256"] = "a"*64

        self.assertIn("<meter ", render(archive("overhead")))
        data = archive("overhead", change=changed)
        self.assertFalse(data["performance_comparison_available"])
        html = render(data)
        self.assertNotIn('<section class="chart">', html)
        self.assertIn(suite.APPLICATION_MISMATCH, html.split('<h2 id="coverage">')[0])
        self.assertIn("cpu_percent_one_logical_cpu", html)

    def test_one_sided_energy_is_unmatched_with_an_explicit_source_reason(self):
        def battery(blocks):
            resources = blocks[0]["audit"]["measurements"]["scenarios"]["idle"]["resources"]
            resources["energy"]["system-energy"] = {
                "status": "valid", "source": "BAT0", "method": "energy_now-delta", "energy_j": 30, "mean_power_w": 1}

        left = archive("overhead", targets=["vela"])
        right = archive("overhead", targets=["vela"], change=battery)
        outcome = compare(left, right)["targets"]["vela"]
        self.assertTrue(outcome["compatible"])
        self.assertIn("idle/system-energy", {r["case"] for r in outcome["case_gaps"]["left"]})
        self.assertNotIn("idle/system-energy", {r["case"] for r in outcome["case_gaps"]["right"]})
        self.assertEqual({row["unit"] for row in outcome["omitted"]}, {"J", "W"})
        output = console(compare(left, right, target="vela"))
        self.assertIn("left · case gaps · 20", output)
        self.assertIn("right · case gaps · 19", output)
        self.assertIn("Unmatched or incomplete metric series · 2", output)
        self.assertIn("No qualified session GPU counter", output)

    def test_unavailable_energy_preserves_individual_domain_reasons(self):
        def denied(blocks):
            resources = blocks[0]["audit"]["measurements"]["scenarios"]["idle"]["resources"]
            resources["energy"]["component-energy"] = {
                "status": "unsupported", "reason": "no usable powercap zones",
                "domains": {"zone-1": {"status": "unsupported", "reason": "permission denied"}}}

        data = archive("overhead", targets=["vela"], change=denied)
        for html in (render(data), presentation.comparison_html(compare(data))):
            self.assertIn("zone-1 (permission denied)", html)

    def test_toolkit_capability_reasons_survive_incomplete_comparison(self):
        def missing(blocks):
            item = blocks[0]["audit"]["measurements"]["corpus_availability"]["qt-xwayland"]
            item["reason"] = "not-installed"

        left = archive("scaling", targets=["vela"], unsupported="qt-xwayland", change=missing)
        comparison = compare(left, archive("scaling", targets=["vela"]))
        self.assertFalse(comparison["performance_comparison_available"])
        gaps = comparison["targets"]["vela"]["case_gaps"]
        self.assertEqual(len(gaps["left"]), 25)
        self.assertFalse(gaps["right"])
        self.assertTrue(all(r["scope"] == "primary" and r["reason"] == "not-installed" for r in gaps["left"]))
        self.assertIn("corpus-qt-xwayland-125-restored", presentation.comparison_html(comparison))
        self.assertIn("not-installed", render(left))
        output = console(comparison)
        self.assertIn("left · case gaps · 25", output)
        self.assertIn("25 × primary · unsupported · not-installed", output)
        self.assertIn("corpus-qt-xwayland-", output)

    def test_failure_interruption_and_missing_work_are_distinct_and_escaped(self):
        def failed(blocks):
            blocks[0].update(status="failed", audit={}, error="failed <probe>")
            blocks[1].update(status="interrupted", audit={}, error="cancelled")
            blocks[2].update(status="not-run", audit={})

        data = archive("motion", change=failed)
        comparison = compare(data)
        self.assertFalse(comparison["performance_comparison_available"])
        gaps = [r for t in comparison["targets"].values() for r in t["case_gaps"]["left"]]
        self.assertEqual({r["status"] for r in gaps}, {"failed", "invalid", "not-run"})
        self.assertEqual({r["reason"] for r in gaps}, {"failed <probe>", "cancelled", "Block did not run"})
        for html in (render(data), presentation.comparison_html(comparison)):
            self.assertNotIn("<probe>", html)
            self.assertIn("failed &lt;probe&gt;", html)

    def test_target_filter_still_explains_blocked_matrix_on_another_target(self):
        def unsupported(blocks):
            plasma = next(b for b in blocks if b["target"] == "plasma")
            plasma.update(status="failed", audit={}, error="Plasma session failed")

        left = archive("motion", change=unsupported)
        comparison = compare(left, archive("motion"), target="vela")
        self.assertFalse(comparison["performance_comparison_available"])
        self.assertEqual(list(comparison["targets"]), ["vela"])
        self.assertFalse(comparison["targets"]["vela"]["case_gaps"]["left"])
        self.assertEqual(comparison["coverage"]["left"]["other_primary_gaps"][0]["target"], "plasma")
        self.assertIn("Plasma session failed", presentation.comparison_html(comparison))
        self.assertIn("left · other targets missing required cases", console(comparison))
        self.assertIn("Plasma session failed", console(comparison))

    def test_independent_qualification_stays_separate_from_per_block_acceptance(self):
        data = archive("motion")
        data["qualification"] = {"status": "not-requested"}
        data["blocks"][0]["audit"]["checks"] = {"measurement_raw_evidence": True}
        html = render(data)
        self.assertIn("A/A qualification was not requested", html)
        self.assertIn("measurement_raw_evidence", html)
        self.assertEqual(compare(data)["coverage"]["left"]["qualification"], "not-requested")

    def test_unknown_inventory_blocks_charts_and_deltas_without_losing_statistics(self):
        for env in ({"kernel": "test"}, {"kernel": "test", "packages": {"status": "unavailable"}},
                    {"kernel": "test", "packages": {"manager": "rpm", "status": "observed", "versions": {}}}):
            with self.subTest(env=env):
                data = archive("motion", environment=env)
                html = render(data)
                self.assertIn("Runtime package inventory was unavailable", html)
                self.assertNotIn('<section class="chart">', html)
                self.assertIn("presentation_intervals_ms/p50", html)
                self.assertFalse(data["performance_comparison_available"])
                self.assertFalse(compare(dict(data, runtime_packages_observed=True))["performance_comparison_available"])
                # Absence of the derived marker must never imply an observed package inventory.
                data.pop("runtime_packages_observed")
                result = compare(data)
                self.assertFalse(result["performance_comparison_available"])
                self.assertIn("Runtime package inventory was unavailable", result["reason"])

    def test_gaps_preserve_both_observation_counts_when_series_is_absent(self):
        data = archive("motion")
        data["metric_gaps"] = [{"target": "vela", "phase": "motion", "track": "client", "scenario": "neutral",
                                "repetition": 1, "metric": "presentation_intervals_ms/p95", "status": "unsupported",
                                "samples": 102, "control_samples": 97, "reason": "insufficient observations"}]
        html = presentation.comparison_html(compare(data, target="vela"))
        self.assertEqual(html.count("insufficient observations"), 2)
        self.assertIn("<td>102</td><td>97</td>", html)
        self.assertIn("<td>unsupported</td>", html)
        output = console(compare(data, target="vela"))
        self.assertIn("left · unavailable statistics · 1", output)
        self.assertIn("right · unavailable statistics · 1", output)
        self.assertEqual(output.count("insufficient observations"), 2)

    def test_panel_temporal_gap_covers_pause_and_repeat_count_once_per_side(self):
        pause = "longest_observed_unchanged_interval_upper_ms"
        repeat = "unchanged_adjacent_observations"

        def insufficient(blocks):
            for block in blocks:
                if block["track"] == "desktop":
                    actions = block["audit"]["desktop_observation"]["actions"]
                    panel = next(a for a in actions if a["id"] == "panel-open")
                    panel["metrics"].update({pause: None, repeat: None})

        data = archive("motion", change=insufficient)
        original = copy.deepcopy(data["metric_gaps"])
        self.assertEqual(render(data).count(repeat), 2)
        result = compare(data, target="vela")
        for side in ("left", "right"):
            for gaps in (result["targets"]["vela"]["metric_gaps"][side], result["coverage"][side]["other_metric_gaps"]):
                panel = [(r["metric"], r["unit"]) for r in gaps if r["metric"] in (pause, repeat)]
                self.assertCountEqual(panel, [(repeat, "count"), (pause, "ms")])
        self.assertEqual(presentation.comparison_html(result).count(repeat), 4)
        self.assertEqual(data["metric_gaps"], original)

    def test_only_complete_distributions_get_charts_and_bounds_keep_both_endpoints(self):
        def small_sample(blocks):
            motion = blocks[0]["audit"]["measurements"]["scenarios"]["neutral"]["motion"]
            motion["presentation_intervals_ms"] = dict(motion["presentation_intervals_ms"], samples=99)

        data = archive("motion", fast=False, change=small_sample)
        html = render(data)
        self.assertNotIn("Animation interval · p95", html)
        self.assertIn("p95 requires at least", html)
        self.assertIn("presentation_intervals_ms/p95", html)
        bounds = render(archive("responsiveness"))
        self.assertIn("Input to presentation · p95 bounds", bounds)
        self.assertNotIn("<meter ", bounds)

    def test_malformed_identity_and_other_execution_modes_withhold_comparisons(self):
        for change in ("digest", "mode", "inventory"):
            left = archive("motion", targets=["vela"])
            right = copy.deepcopy(left)
            if change == "digest":
                right["plan"]["context"]["targets"]["vela"]["components"]["shell"]["sha256"] = "unknown"
            elif change == "mode":
                right["plan"]["case"] = "measure"
            else:
                right["runtime_packages_observed"] = False
            with self.subTest(change=change):
                self.assertFalse(compare(left, right)["performance_comparison_available"])
