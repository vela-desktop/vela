# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""English report findings over audited synthetic block statistics."""

import unittest

from test_comparison_gaps import archive, compare
from vela_bench.findings import comparison_findings, separation_by_chance, suite_findings


def latency(sample, lo, hi, count=100):
    for bound, value in (("lower", lo), ("upper", hi)):
        sample["input"][f"injection_to_presentation_{bound}_ms"] = {"samples": count, "p50": 5, "p95": value, "max": 80}


class Findings(unittest.TestCase):
    def test_order_requires_disjoint_observed_ranges_including_all_repetitions(self):
        def change(blocks):
            for block in blocks:
                if block["track"] == "client" and block["target"] == "vela":
                    sample = block["audit"]["measurements"]["scenarios"]["neutral"]
                    latency(sample, 30, 31)

        measured = archive("responsiveness", change=change, fast=False)
        observation = suite_findings(measured)[0][1]
        self.assertIn("30 to 31 ms for Vela", observation)
        self.assertIn("Vela was higher in every pairing of blocks, by 16 to 19 ms", observation)
        self.assertNotIn("%", observation)
        same = archive("responsiveness", fast=False)
        self.assertIn("inconclusive", suite_findings(same)[0][1])
        for before, after, direction in ((same, measured, "higher"), (measured, same, "lower")):
            result = compare(before, after, target="vela")
            text = comparison_findings(result["targets"]["vela"], result["replicated"])[0][1]
            self.assertIn(f"The second archive was {direction} in every pairing of blocks, by 16 to 19 ms", text)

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
        self.assertIn("Higher in every block, median change 3 to 5 ms", observations[1][1])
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
        title, text = suite_findings(archive("slow-apps", change=loaded(plasma=(28, 24), vela=(16, 20)), fast=False))[1]
        self.assertEqual(title, "Input under load · GPU contention")
        self.assertIn("Plasma had an input p95 of 28 ms in the control and 24 ms under load. "
                      "Lower in every block, median change -4 ms.", text)
        self.assertIn("Higher in every block, median change 4 ms.", text)
        self.assertIn("Vela was lower under load in every pairing of blocks, by 4 ms.", text)

        # A smaller old effect must not look like a regression in the second release.
        releases = [archive("slow-apps", targets=("vela",), change=loaded(vela=(16, after)), fast=False)
                    for after in (27, 26)]
        result = compare(*releases, target="vela")
        text = comparison_findings(result["targets"]["vela"], result["replicated"])[1][1]
        self.assertIn("The first archive had an input p95 of 16 ms in the control and 27 ms", text)
        self.assertIn("The second archive had an input p95 of 16 ms in the control and 26 ms", text)
        self.assertIn("The second archive was lower under load", text)
        single = suite_findings(archive("slow-apps", change=loaded(plasma=(28, 24), vela=(16, 20))))[1][1]
        self.assertIn("Single-pass change 4 ms.", single)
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
