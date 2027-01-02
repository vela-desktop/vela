# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""English report findings over audited synthetic block statistics."""

import unittest

from test_comparison_gaps import archive, compare
from vela_bench.findings import comparison_findings, release_changes, separation_by_chance, suite_findings


def latency(sample, lo, hi, count=100, typical=5):
    for bound, value in (("lower", lo), ("upper", hi)):
        sample["input"][f"injection_to_presentation_{bound}_ms"] = {
            "samples": count, "p50": typical, "p95": value, "max": 80}


def recordings(*shares):
    return [dict(target=target, phase="responsiveness", scenario="neutral", repetition=i, inputs=100, slow=slow)
            for target, blocks in shares for i, slow in enumerate(blocks, 1)]


class Findings(unittest.TestCase):
    def test_idle_uses_rates_but_an_animation_keeps_completed_work_visible(self):
        from vela_bench.presentation import comparison_html

        def capture(seconds, presented):
            def populate(blocks):
                for block in blocks:
                    scenes = block["audit"]["measurements"]["scenarios"]
                    idle = scenes["idle"]["resources"]
                    idle.update(elapsed_seconds=seconds, cpu_seconds=seconds / 100, cpu_percent_one_logical_cpu=1,
                                collector_cpu_seconds=seconds / 50, collector_children_cpu_seconds=seconds / 25,
                                idle_control_cpu_seconds=seconds / 20, collector_transport_cpu_seconds_observed=seconds / 10)
                    idle["energy"]["system-energy"] = dict(status="valid", source="BAT0",
                        method="power_now-trapezoid", energy_j=seconds * 10, mean_power_w=10)
                    idle["energy"]["component-energy"] = dict(status="valid", domains={
                        "zone0": dict(status="valid", name="chip", energy_j=seconds * 5, mean_power_w=5)})
                    elapsed = 30 if presented == 1800 else 40
                    scenes["active-animation"]["resources"].update(elapsed_seconds=elapsed, cpu_seconds=1.8,
                        cpu_percent_one_logical_cpu=180 / elapsed, workload=dict(submitted=1800,
                        presented=presented, discarded=1800-presented))
            return archive("overhead", targets=("vela",), change=populate, fast=False)

        first, second = capture(30.66, 1800), capture(31.02, 900)
        comparison = compare(first, second)
        metrics = comparison["targets"]["vela"]["metrics"]
        idle = {r["metric"]: r["right_minus_left"] for r in metrics if r["scenario"] == "idle"}
        totals = {"cpu_seconds", "collector_cpu_seconds", "collector_children_cpu_seconds",
                  "idle_control_cpu_seconds", "collector_transport_cpu_seconds_observed"}
        self.assertTrue(totals <= {r["metric"] for r in first["series"] if r["scenario"] == "idle"})
        self.assertTrue(totals.isdisjoint(idle))
        self.assertFalse(any(key.endswith("/energy_j") for key in idle))
        self.assertEqual([delta for key, delta in idle.items() if key.endswith("/mean_power_w")], [0, 0])
        self.assertEqual(idle["cpu_percent_one_logical_cpu"], 0)
        rows = {group["metric"]: group["rows"] for group in release_changes(metrics)[0]}
        self.assertEqual(set(rows), {"cpu_percent_one_logical_cpu", "cpu_ms_per_presented_frame",
                                     "workload/presented", "workload/discarded", "elapsed_seconds"})
        self.assertEqual(rows["cpu_ms_per_presented_frame"][0]["right_minus_left"], 1)
        self.assertEqual(rows["cpu_percent_one_logical_cpu"][0]["right_minus_left"], -1.5)
        self.assertEqual(rows["workload/presented"][0]["right_minus_left"], -900)
        html = comparison_html(comparison)
        for label in ("CPU (ms/presented frame)", "Window (s)", "CPU (s)", "Presented", "Discarded"):
            self.assertIn(label, html)

    def test_paired_view_filters_idle_collector_totals_even_from_historical_differences(self):
        from vela_bench import report, series

        def collect(blocks):
            for block in blocks:
                idle = block["audit"]["measurements"]["scenarios"]["idle"]["resources"]
                seconds = 30 if block["target"] == "plasma" else 32
                idle.update(elapsed_seconds=seconds, collector_cpu_seconds=seconds / 50)

        data = archive("overhead", change=collect)
        def totals(rows):
            return [r for r in rows if r["scenario"] == "idle" and r["metric"] == "collector_cpu_seconds"]
        self.assertFalse(totals(data["desktop_comparison"]["differences"]))
        old, _ = series.contrasts(data["series"], data["series"], "plasma", "vela", 1, legacy_idle_totals=True)
        self.assertTrue(totals(old))
        data["desktop_comparison"]["differences"] = old
        self.assertFalse(totals(report.desktop_differences(data)))

    def test_animation_cost_uses_each_block_before_aggregation_including_legacy_views(self):
        from vela_bench import platform_workloads, report, series
        from test_suite import fixture
        _, blocks = fixture(phases=["overhead"], fast=False)
        for block in blocks:
            data = block["audit"]["measurements"]["scenarios"]["active-animation"]["resources"]
            cpu, presented = [(1.8, 1800), (1.8, 900), (1.5, 1500)][block["repetition"] - 1]
            data.update(cpu_seconds=cpu, workload=dict(presented=presented))
        for spec in (platform_workloads.SPEC, platform_workloads.SPEC_V10):
            for block in blocks:
                block["workload"] = block["audit"]["measurements"]["method"] = spec["version"]
            raw = series.statistics_by_block(blocks)
            metric = "cpu_ms_per_presented_frame"
            self.assertEqual(any(row["metric"] == metric for row in raw), spec == platform_workloads.SPEC)
            data = dict(blocks=blocks, series=raw)
            costs = [row for row in report.measured_series(data) if row["metric"] == metric]
            self.assertEqual([row["median"] for row in costs], [1, 1])
            self.assertEqual([sample["value"] for sample in costs[0]["blocks"]], [1, 2, 1])

    def test_order_requires_disjoint_observed_ranges_including_all_repetitions(self):
        def change(blocks):
            for block in blocks:
                if block["track"] == "client" and block["target"] == "vela":
                    sample = block["audit"]["measurements"]["scenarios"]["neutral"]
                    latency(sample, 30, 31)

        measured = archive("responsiveness", change=change, fast=False)
        observation = suite_findings(measured)[0][1]
        self.assertIn("30 to 31 ms for Vela", observation)
        self.assertIn("Vela was higher at p95 in every pairing of blocks, by 16 to 19 ms", observation)
        self.assertNotIn("%", observation)
        same = archive("responsiveness", fast=False)
        self.assertIn("inconclusive", suite_findings(same)[0][1])
        for before, after, direction in ((same, measured, "higher"), (measured, same, "lower")):
            result = compare(before, after, target="vela")
            text = comparison_findings(result["targets"]["vela"], result["replicated"])[0][1]
            self.assertIn(f"The second archive was {direction} at p95 in every pairing of blocks, by 16 to 19 ms", text)

    def test_single_pass_and_ineligible_archives(self):
        fast = archive("overhead", targets=("plasma",))
        observations = suite_findings(fast)
        self.assertIn("single pass", observations[0][1])
        self.assertIn("one logical CPU for Plasma", observations[1][1])
        self.assertNotIn("Vela", str(observations))
        self.assertFalse(suite_findings(archive("overhead", environment={})))
        self.assertFalse(suite_findings(archive("overhead", sync=True)))
        self.assertFalse(suite_findings(dict(fast, stage="interrupted")))
        self.assertFalse(comparison_findings({"compatible": False}, False))

    def test_no_p95_finding_for_missing_repetition_or_unavailable_statistic(self):
        def change(blocks):
            sample = blocks[0]["audit"]["measurements"]["scenarios"]["neutral"]
            latency(sample, 21, 22, count=99)

        for targets in (("vela",), ("plasma", "vela")):
            data = archive("responsiveness", change=change, targets=targets, fast=False)
            self.assertFalse(suite_findings(data))

    def test_matched_effect_requires_every_lower_bound_above_zero(self):
        def change(blocks):
            for block in blocks:
                if block["track"] != "client":
                    continue
                samples = block["audit"]["measurements"]["scenarios"]
                for mode in ("gpu", "cpu"):
                    samples[mode]["degradation"] = {"animation_gap_count_delta": 0}
                    latency(samples[mode + "-control"], 10, 11)
                    lo = 11 if mode == "cpu" and block["repetition"] == 2 else 30 if mode == "cpu" else 14
                    latency(samples[mode], lo, lo + 1)
                if block["repetition"] == 3:
                    samples["implicit"]["motion"].update(gaps_over_1_5_refresh_periods=300, discarded=4)

        data = archive("slow-apps", targets=("vela",), change=change, fast=False)
        observations = suite_findings(data)
        self.assertIn("Implicit sync", observations[0][0])
        self.assertIn("50.08%", observations[0][1])
        self.assertIn("4 for Vela", observations[0][1])
        self.assertNotIn("fps", observations[0][1])
        self.assertIn("GPU contention", observations[1][0])
        self.assertIn("within a block was 3 to 5 ms for Vela, higher in every block", observations[1][1])
        data["series"] = [r for r in data["series"] if r["scenario"] != "gpu"]
        self.assertNotIn("Input under load", str(suite_findings(data)))

    def test_load_effect_always_reports_both_sides(self):
        def loaded(**times):
            def change(blocks):
                for block in blocks:
                    if block["track"] == "client":
                        samples = block["audit"]["measurements"]["scenarios"]
                        samples["gpu"]["degradation"] = {"animation_gap_count_delta": 0}
                        before, after = times[block["target"]]
                        latency(samples["gpu-control"], before, before)
                        latency(samples["gpu"], after, after)
            return change

        # Vela alone slows down under load and is still the faster desktop.
        title, text, table = suite_findings(
            archive("slow-apps", change=loaded(plasma=(28, 24), vela=(16, 20)), fast=False))[1]
        self.assertEqual(title, "Input under load · GPU contention")
        self.assertIn("was -4 ms for Plasma, lower in every block; and 4 ms for Vela, higher in every block.", text)
        self.assertIn("Vela was lower at p95 under load in every pairing of blocks, by 4 ms.", text)
        self.assertEqual(table[1], [("Plasma", [5, 5], [5, 5], [28, 28], [24, 24]),
                                    ("Vela", [5, 5], [5, 5], [16, 16], [20, 20])])

        # A smaller old effect must not look like a regression in the second release.
        releases = [archive("slow-apps", targets=("vela",), change=loaded(vela=(16, after)), fast=False)
                    for after in (27, 26)]
        result = compare(*releases, target="vela")
        _, text, table = comparison_findings(result["targets"]["vela"], result["replicated"])[1]
        self.assertEqual([row[3:] for row in table[1]], [([16, 16], [27, 27]), ([16, 16], [26, 26])])
        self.assertIn("The second archive was lower at p95 under load", text)
        single = suite_findings(archive("slow-apps", change=loaded(plasma=(28, 24), vela=(16, 20))))[1][1]
        self.assertIn("The single-pass change in p95 was -4 ms for Plasma; and 4 ms for Vela.", single)
        self.assertNotIn("every", single)

    def test_long_intervals_include_the_effective_rate(self):
        def change(blocks):
            for block in blocks:
                if block["track"] == "client":
                    for name, sample in block["audit"]["measurements"]["scenarios"].items():
                        slow = name == "implicit" and block["target"] == "vela"
                        motion = sample["motion"]
                        motion["presentation_intervals_ms"] = dict(motion["presentation_intervals_ms"],
                                                                   mean=80 if slow else 12.5)

        # Equal shares of long intervals can hide very different frame rates.
        title, text = suite_findings(archive("slow-apps", change=change, fast=False))[0]
        self.assertIn("Implicit sync", title)
        self.assertIn("lowest effective rate in a block was 80 fps for Plasma and 12.5 fps for Vela", text)

    def test_chance_of_separation(self):
        self.assertAlmostEqual(separation_by_chance(3), .1)
        self.assertEqual(separation_by_chance(1), 1)

    def test_session_memory_uses_allowed_relative_change_only(self):
        def change(blocks):
            for block in blocks:
                sample = block["audit"]["measurements"]["scenarios"]["idle"]["resources"]
                sample["session_pss_mib_median"] = 20 if block["target"] == "vela" else 40

        memory = suite_findings(archive("overhead", change=change, fast=False))[0][1]
        self.assertIn("50.0% lower", memory)

    def test_scaling_uses_fractions_with_different_denominators(self):
        def change(blocks):
            for block in blocks:
                metrics = block["audit"]["measurements"]["scenarios"]["175-snap-left"]["metrics"]
                metrics.update(checked_pixels=1000 if block["target"] == "vela" else 2000, offscreen_pixels=2)

        title, text = suite_findings(archive("scaling", change=change))[0]
        self.assertIn("175-snap-left", title)
        self.assertIn("0.1% for Plasma and 0.2% for Vela", text)

    def test_tail_never_appears_without_the_typical_input(self):
        def change(blocks):
            for block in blocks:
                if block["track"] == "client":
                    slower = block["target"] == "vela"
                    for sample in block["audit"]["measurements"]["scenarios"].values():
                        latency(sample, 16 if slower else 28, 16 if slower else 28, typical=12 if slower else 11)

        data = archive("responsiveness", change=change, fast=False)
        text = suite_findings(data)[0][1]
        self.assertIn("Vela was lower at p95 in every pairing of blocks, by 12 ms", text)
        self.assertIn("Vela was higher at p50 in every pairing of blocks, by 1 ms", text)
        self.assertNotIn("share of inputs", text)
        slow = recordings(("plasma", [(12, 13), (9, 9), (20, 22)]), ("vela", [(0, 0), (1, 1), (0, 1)]))
        text = suite_findings(data, slow)[0][1]
        self.assertIn("over 1.5 refresh periods across blocks was 9 to 22% for Plasma and 0 to 1% for Vela", text)
        # A missing repetition or an unknown refresh rate must not look like a complete range.
        self.assertNotIn("share of inputs", suite_findings(data, slow[1:])[0][1])
        del slow[0]["slow"]
        self.assertNotIn("share of inputs", suite_findings(data, slow)[0][1])
        single = suite_findings(archive("responsiveness", change=change))[0][1]
        self.assertIn("A single pass measured a p95 of 28 ms for Plasma and 16 ms for Vela. A single pass measured a p50",
                      single)

    def test_launcher_result_is_reported_when_vela_is_slower(self):
        def change(blocks):
            for block in blocks:
                if block["track"] == "desktop":
                    lo, hi = (89, 327) if block["target"] == "vela" else (0, 87)
                    for action in block["audit"]["desktop_observation"]["actions"]:
                        action["metrics"].update(first_observed_stable_state_lower_ms=lo,
                                                 first_observed_stable_state_upper_ms=hi)

        findings = dict(suite_findings(archive("responsiveness", change=change, fast=False)))
        text = findings["Launcher open · stable image"]
        self.assertIn("0 to 87 ms for Plasma and 89 to 327 ms for Vela", text)
        self.assertIn("Vela was higher in every pairing of blocks", text)
        self.assertIn("opening animation", text)

    def test_border_differences_do_not_outrank_content(self):
        def change(blocks):
            for block in blocks:
                for name, sample in block["audit"]["measurements"]["scenarios"].items():
                    different = {"200-maximized": 90, "150-opened": 10}.get(name, 0) if block["target"] == "plasma" else 0
                    sample["metrics"] = {"checked_pixels": 1000, "different_pixels": different, "offscreen_pixels": 0}

        data = archive("scaling", change=change, fast=False)
        edges = {("plasma", "200-maximized"): {"sides": {"bottom": 12}, "border": 17},
                 ("plasma", "150-opened"): {"sides": {"bottom": 1, "right": 1}, "border": 13}}
        title, text = suite_findings(data, edges=edges)[0]
        self.assertIn("200-maximized", title)
        self.assertIn("For Plasma, every differing pixel lay within 12 px of the bottom window edge.", text)
        self.assertIn("does not establish a scaling error", text)
        edges["plasma", "150-opened"]["sides"]["left"] = 40
        title, text = suite_findings(data, edges=edges)[0]
        self.assertIn("150-opened", title)
        self.assertIn("reached 40 px into the window", text)
        # A comparison of summaries has no captures, but keeps the same caution.
        title, text = suite_findings(data)[0]
        self.assertIn("200-maximized", title)
        self.assertNotIn("window edge.", text)
        self.assertIn("does not establish a scaling error", text)

    def test_presentation_fraction_is_an_outcome_even_when_counts_are_bookkeeping(self):
        def losses(blocks):
            for block in blocks:
                if block["track"] == "client":
                    motion = block["audit"]["measurements"]["scenarios"]["neutral"]["motion"]
                    motion.update(presented=450, discarded=150)

        first = archive("motion", targets=["vela"], fast=False)
        second = archive("motion", targets=["vela"], fast=False, change=losses)
        metrics = compare(first, second)["targets"]["vela"]["metrics"]
        changes = {group["metric"]: group["rows"] for group in release_changes(metrics)[0]}
        self.assertEqual(changes["motion/presented_fraction"][0]["right_minus_left_range"], [-.25, -.25])
        self.assertIn("motion/discarded", changes)
        self.assertNotIn("motion/presented", changes)

    def test_release_changes_count_repeated_positions_separately_from_capture_gaps(self):
        def drag(phase, scenario, repeats, gap):
            def change(blocks):
                for block in blocks:
                    if block["track"] == "desktop":
                        actions = block["audit"]["desktop_observation"]["actions"]
                        action = next(a for a in actions if a["id"] == scenario)
                        action["captures"] *= 12
                        action["metrics"].update(unchanged_adjacent_observations=repeats,
                                                 longest_observed_unchanged_interval_upper_ms=40,
                                                 maximum_capture_gap_ms=gap)
            return archive(phase, targets=("vela",), fast=False, change=change)

        for phase, scenario in (("motion", "window-drag"), ("slow-apps", "cpu-loaded-drag")):
            with self.subTest(scenario=scenario):
                result = compare(drag(phase, scenario, 1, 20), drag(phase, scenario, 5, 21))
                changes, _, bookkeeping = release_changes(result["targets"]["vela"]["metrics"])
                self.assertEqual([c["metric"] for c in changes], ["unchanged_adjacent_observations"])
                row, = changes[0]["rows"]
                self.assertEqual((row["scenario"], row["right_minus_left_range"]), (scenario, [4, 4]))
                self.assertEqual(bookkeeping, 1)

    def test_release_changes_group_outcomes_and_set_bookkeeping_apart(self):
        def resources(memory, collector):
            def change(blocks):
                for block in blocks:
                    for name, sample in block["audit"]["measurements"]["scenarios"].items():
                        sample["resources"].update(session_pss_mib_median=memory.get(name, 42) + block["repetition"],
                                                   collector_cpu_seconds=collector)
            return change

        first = archive("overhead", targets=("vela",), change=resources({}, 1), fast=False)
        second = archive("overhead", targets=("vela",), change=resources({"idle": 90, "local-hash": 30}, 2), fast=False)
        metrics = compare(first, second)["targets"]["vela"]["metrics"]
        changes, tested, bookkeeping = release_changes(metrics)
        self.assertEqual([c["metric"] for c in changes], ["session_pss_mib_median"])
        self.assertEqual((changes[0]["higher"], changes[0]["lower"], changes[0]["tested"]), (1, 1, 5))
        self.assertEqual([r["scenario"] for r in changes[0]["rows"]], ["idle", "local-hash"])
        self.assertEqual(bookkeeping, 4)
        self.assertLess(tested, len(metrics))
        self.assertEqual(release_changes(compare(first)["targets"]["vela"]["metrics"])[0], [])
        single = compare(archive("overhead", targets=("vela",)))["targets"]["vela"]["metrics"]
        self.assertEqual(release_changes(single), ([], 0, 0))
