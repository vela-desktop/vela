# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Synthetic audited block shapes. No sessions, device access or live sampling."""

import copy
import unittest

from vela_bench import BenchError, series


def distribution(value, count):
    return {"samples": count, "p50": value, "p95": value + 1, "max": value + 2}


def latency(lower=10, upper=15, count=100):
    return {"injection_to_presentation_lower_ms": distribution(lower, count),
            "injection_to_presentation_upper_ms": distribution(upper, count),
            "client_receipt_to_presentation_ms": distribution(7, count),
            "injection_to_client_receipt_ms": distribution(4, count),
            "injection_interval_ms": distribution(1, count), "actions": count, "failed_actions": 0}


def motion(shown=600, gaps=0, value=16):
    return {"presented": shown, "discarded": 600 - shown, "submitted": 600, "gaps_over_1_5_refresh_periods": gaps,
            "presentation_intervals_ms": distribution(value, shown - 1),
            "submission_to_presentation_ms": distribution(value, shown)}


def block(phase, track, data, rep=1, target="vela"):
    audit = {"desktop_observation": data} if track == "desktop" else {"measurements": {"scenarios": data}}
    return dict(phase=phase, track=track, target=target, status="complete", repetition=rep, audit=audit)


def response(rep, lower, upper, target="vela"):
    return block("responsiveness", "client", {"neutral": {"input": latency(lower, upper)}}, rep, target)


def action(name, delay):
    return {"id": name, "captures": [{}, {}, {}], "metrics": {
        "first_observed_response_lower_ms": delay, "first_observed_response_upper_ms": delay + 8,
        "first_observed_stable_state_lower_ms": delay + 10, "first_observed_stable_state_upper_ms": delay + 20,
        "maximum_capture_gap_ms": 24}}


def by_key(rows):
    return {(r["scenario"], r["metric"]): r for r in rows}


class ClientStatistics(unittest.TestCase):
    def test_injection_uses_opposing_endpoints_and_independent_observed_ranges(self):
        blocks = [response(i, value, value + 5) for i, value in enumerate((12, 9, 10), 1)]
        blocks += [response(i, value, value + 7, "plasma") for i, value in enumerate((15, 11, 12), 1)]
        rows = series.statistics_by_block(blocks)
        self.assertIn(("neutral", "injection_to_presentation_upper_ms/p95"), by_key(rows))
        comparisons, excluded = series.contrasts(rows, rows, "vela", "plasma", 3)
        self.assertFalse(excluded)
        by_metric = {row["metric"]: row for row in comparisons}
        key = "injection_to_presentation_ms/p50"
        self.assertEqual(by_metric[key]["left"], [10, 15])
        self.assertEqual(by_metric[key]["right"], [12, 19])
        self.assertEqual(by_metric[key]["right_minus_left"], [-3, 9])
        self.assertEqual(by_metric[key]["right_minus_left_range"], [-6, 13])
        self.assertIsNone(by_metric[key]["relative_percent"])
        self.assertNotIn("injection_to_presentation_upper_ms/p50", by_metric)
        self.assertNotIn("injection_to_presentation_lower_ms/p50", by_metric)
        self.assertNotIn("injection_to_client_receipt_ms/p50", by_metric)
        self.assertIn("client_receipt_to_presentation_ms/p50", by_metric)

    def test_single_block_keeps_resolution_without_between_run_spread(self):
        rows = series.statistics_by_block([response(1, 1, 4), response(1, 6, 7, "plasma")])
        changes, _ = series.contrasts(rows, rows, "vela", "plasma", 1)
        point = by_key(changes)["neutral", "injection_to_presentation_ms/p95"]
        self.assertEqual(point["right_minus_left"], [2, 6])
        self.assertIsNone(point["right_minus_left_range"])

    def test_tail_budget_is_per_distribution_per_block(self):
        producer = dict(gpu_duration_ms=distribution(150, 5), submitted=5, completed=5, presented=5, discarded=0)
        data = {"explicit": {"producer": producer, "motion": motion(2, 1)}}
        gaps = []
        rows = by_key(series.statistics_by_block([block("slow-apps", "client", data)], gaps=gaps))
        self.assertEqual(rows["explicit", "motion/discarded"]["median"], 598)
        self.assertEqual(rows["explicit", "motion/gap_fraction"]["median"], 1)
        self.assertEqual(rows["explicit", "presentation_intervals_ms/max"]["blocks"][0]["samples"], 1)
        self.assertEqual(rows["explicit", "gpu_duration_ms/p50"]["median"], 150)
        for key in ("presentation_intervals_ms/p95", "submission_to_presentation_ms/p95", "gpu_duration_ms/p95"):
            self.assertNotIn(("explicit", key), rows)
        self.assertEqual({gap["samples"] for gap in gaps}, {1, 2, 5})
        self.assertTrue(all(g["status"] == "unsupported" and "100" in g["reason"] for g in gaps))

    def test_loaded_minus_control_uses_both_budgets_and_propagates_uncertainty(self):
        for low_n_on in ("none", "loaded", "control"):
            with self.subTest(low_n_on=low_n_on):
                left = 99 if low_n_on == "control" else 100
                right = 99 if low_n_on == "loaded" else 100
                data = {"cpu-control": {"input": latency(4, 8, left), "motion": motion(left + 1, 2, 16)},
                        "cpu": {"input": latency(7, 11, right), "motion": motion(right + 1, 6, 23),
                                "contention": {"worker_count": 8, "mean_worker_cpu_fraction": .75},
                                "degradation": {"animation_gap_count_delta": 4, "input_p50_upper_delta_ms": 3}}}
                gaps = []
                rows = by_key(series.statistics_by_block([block("slow-apps", "client", data)], gaps=gaps))
                key = "loaded_minus_control/"
                effect = rows["cpu", key + "injection_to_presentation_ms/p50"]
                self.assertEqual(effect["median"], [-1, 7])
                self.assertEqual(effect["blocks"][0]["control_samples"], left)
                self.assertEqual(effect["blocks"][0]["samples"], right)
                self.assertEqual(rows["cpu", key + "animation_p50_interval_delta_ms"]["median"], 7)
                self.assertAlmostEqual(rows["cpu", key + "animation_gap_fraction_delta"]["median"], 6/right - 2/left)
                self.assertEqual(rows["cpu", "contention/worker_count"]["median"], 8)
                for metric in ("injection_to_presentation_ms/p95", "animation_p95_interval_delta_ms"):
                    if low_n_on == "none":
                        self.assertIn(("cpu", key + metric), rows)
                        self.assertFalse(gaps)
                    else:
                        self.assertNotIn(("cpu", key + metric), rows)
                        self.assertEqual(by_key(gaps)["cpu", key + metric]["control_samples"], left)
                self.assertNotIn(("cpu", key + "input_p50_upper_delta_ms"), rows)

    def test_missing_p95_never_pools_or_compares_incomplete_repetitions(self):
        blocks = [block("motion", "client", {"neutral": {"motion": motion(100 if rep == 3 else 101)}}, rep)
                  for rep in (1, 2, 3)]
        gaps = []
        rows = series.statistics_by_block(blocks, gaps=gaps)
        metric = "presentation_intervals_ms/p95"
        self.assertEqual(by_key(rows)["neutral", metric]["independent_blocks"], 2)
        self.assertEqual([(g["repetition"], g["metric"]) for g in gaps], [(3, metric)])
        _, omitted = series.contrasts(rows, rows, "vela", "vela", 3)
        self.assertIn(("neutral", metric), by_key(omitted))

    def test_unknown_budget_retains_median_and_surfaces_gaps_on_both_sides(self):
        data = latency()
        for field in ("injection_to_presentation_lower_ms", "injection_to_presentation_upper_ms"):
            del data[field]["samples"]
        blocks = [block("responsiveness", "client", {"neutral": {"input": data}}, target=t)
                  for t in ("vela", "plasma")]
        gaps = []
        rows = series.statistics_by_block(blocks, gaps=gaps)
        changes, _ = series.contrasts(rows, rows, "plasma", "vela", 1)
        self.assertIn(("neutral", "injection_to_presentation_ms/p50"), by_key(changes))
        self.assertNotIn(("neutral", "injection_to_presentation_ms/p95"), by_key(changes))
        self.assertEqual({gap["target"] for gap in gaps}, {"vela", "plasma"})
        self.assertTrue(all(gap["samples"] is None for gap in gaps))

    def test_checkpoint_batch_order_and_invalid_inputs(self):
        blocks = [response(i, v, v + 3) for i, v in enumerate([8, 1, 6], 1)]
        original = copy.deepcopy(blocks)
        rows = series.statistics_by_block(blocks)
        batches = [series.statistics_by_block([b]) for b in reversed(blocks)]
        self.assertEqual(series.combine_series(batches), rows)
        self.assertEqual(blocks, original)
        with self.assertRaises(BenchError):
            series.combine_series([batches[0], batches[0]])
        with self.assertRaises(BenchError):
            series.statistics_by_block([response(1, 20, 10)])
        for bad in (True, -3, 0, 0.1, 99):
            with self.subTest(bad=bad), self.assertRaises(BenchError):
                data = latency()
                data["injection_to_presentation_upper_ms"]["samples"] = bad
                series.statistics_by_block([block("responsiveness", "client", {"neutral": {"input": data}})])


class DesktopStatistics(unittest.TestCase):
    def test_five_measured_actions_summarized_inside_each_block(self):
        blocks = []
        for rep, offset in enumerate((0, 10, 1000), 1):
            trials = [action(f"launcher-{i}", offset + i) for i in range(6)]
            trials[0] = action("launcher-0", 9000)
            other = [action(f"close-{i}", 2 * i) for i in range(6)]
            blocks.append(block("responsiveness", "desktop", {"base": {"actions": trials}, "actions": other}, rep))
        gaps = []
        rows = by_key(series.statistics_by_block(blocks, gaps=gaps))
        self.assertFalse(gaps)
        series_row = rows["launcher", "first_observed_response/p50"]
        self.assertEqual(series_row["independent_blocks"], 3)
        self.assertEqual(series_row["median"], [13, 21])
        self.assertEqual([x["samples"] for x in series_row["blocks"]], [5, 5, 5])
        self.assertEqual(rows["close", "first_observed_response/max"]["median"], [10, 18])
        self.assertEqual(rows["launcher-1", "capture_count"]["median"], 3)
        self.assertNotIn(("launcher-0", "first_observed_response"), rows)
        self.assertNotIn(("close-0", "first_observed_response"), rows)
        self.assertNotIn(("close", "first_observed_response/p95"), rows)

    def test_missing_stable_suffix_visible_without_filtering_to_successes(self):
        trials = [action(f"launcher-{i}", i) for i in range(1, 6)]
        trials[-1]["metrics"].update(first_observed_stable_state_upper_ms=None,
                                     first_observed_stable_state_lower_ms=None)
        trials.append({"id": "launched", "metrics": {"maximum_capture_gap_ms": 90}})
        gaps = []
        rows = by_key(series.statistics_by_block([block("responsiveness", "desktop", {"actions": trials})], gaps=gaps))
        self.assertNotIn(("launcher", "first_observed_stable_state/p50"), rows)
        self.assertIn(("launcher", "first_observed_response/p50"), rows)
        self.assertIn(("launcher-5", "first_observed_stable_state"), by_key(gaps))
        self.assertEqual(by_key(gaps)["launcher", "first_observed_stable_state/p50"]["samples"], 4)
        self.assertFalse(any(g["scenario"] == "launched" for g in gaps))

    def test_motion_and_paired_capture_intervals(self):
        pause = "longest_observed_unchanged_interval_upper_ms"
        drag = action("cpu-loaded-drag", 7)
        drag["metrics"].update(distance_pixels=124, unchanged_adjacent_observations=5, **{pause: 62})
        effects = {"first_observed_response_ms": {"loaded_minus_control_bounds": [-9, 18]},
                   "first_observed_stable_state_ms": {"loaded_minus_control_bounds": None},
                   "maximum_capture_gap_ms": {"loaded_minus_control": -4},
                   pause: {"control": 23, "loaded": 62}}
        data = {"actions": [drag], "paired_effects": {"cpu": {"drag": effects}}}
        gaps = []
        rows = by_key(series.statistics_by_block([block("slow-apps", "desktop", data)], gaps=gaps))
        self.assertEqual(rows["cpu-loaded-drag", pause]["median"], [0, 62])
        self.assertEqual(rows["cpu-loaded-drag", "unchanged_adjacent_observations"]["median"], 5)
        self.assertEqual(rows["cpu-drag", "loaded_minus_control/" + pause]["median"], [-23, 62])
        self.assertEqual(rows["cpu-drag", "loaded_minus_control/maximum_capture_gap_ms"]["median"], -4)
        self.assertEqual(gaps[0]["metric"], "loaded_minus_control/first_observed_stable_state_ms")
        panel = action("panel-close", 9)
        panel["metrics"][pause] = None
        gaps = []
        rows = by_key(series.statistics_by_block([block("motion", "desktop", {"actions": [panel]})], gaps=gaps))
        self.assertNotIn(("panel-close", pause), rows)
        self.assertIn(("panel-close", pause), by_key(gaps))


class PlatformStatistics(unittest.TestCase):
    def test_visible_pixel_denominator_omits_clipped_positions(self):
        def pattern(total, target):
            metrics = {"checked_pixels": total, "offscreen_pixels": 20, "different_pixels": 10,
                       "buffer_size": [20, 10], "matching_coordinate_extent_pixels": [19, 9]}
            return block("scaling", "platform", {"125-opened": {"metrics": metrics}}, target=target)

        rows = series.statistics_by_block([pattern(120, "vela"), pattern(220, "plasma")])
        row = by_key([r for r in rows if r["target"] == "vela"])["125-opened", "different_pixel_fraction"]
        self.assertEqual(row["blocks"][0]["samples"], 100)
        self.assertAlmostEqual(row["median"], .1)
        compared, omitted = series.contrasts(rows, rows, "vela", "plasma", 1)
        self.assertIn(("125-opened", "different_pixels"), by_key(omitted))
        self.assertIn(("125-opened", "offscreen_pixels"), by_key(omitted))
        self.assertAlmostEqual(by_key(compared)["125-opened", "different_pixel_fraction"]["right_minus_left"], -.05)
        common = series.statistics_by_block([pattern(120, "vela"), pattern(120, "plasma")])
        compared, omitted = series.contrasts(common, common, "vela", "plasma", 1)
        self.assertFalse(omitted)
        self.assertIn(("125-opened", "different_pixels"), by_key(compared))
        with self.assertRaises(BenchError):
            series.statistics_by_block([pattern(25, "vela")])

    def test_corpus_axes_and_clipped_surface_area(self):
        metrics = {"expected_physical_scale": [1.25, 1.25], "observed_physical_scale": [1.24, 1.26],
                   "canvas_bounds": [-2, 0, 98, 80], "offscreen_pixels": 160, "span_error_pixels": 1.7}
        data = {"corpus": {"metrics": metrics}}
        rows = by_key(series.statistics_by_block([block("scaling", "platform", data)]))
        self.assertEqual(rows["corpus", "canvas_pixels"]["median"], 8000)
        self.assertAlmostEqual(rows["corpus", "offscreen_fraction"]["median"], .02)
        self.assertAlmostEqual(rows["corpus", "observed_physical_scale/y"]["median"], 1.26)
        self.assertNotIn(("corpus", "different_pixel_fraction"), rows)

    def test_resource_sampling_costs_and_progress_preserve_scope(self):
        energy = {"system-energy": {"status": "unsupported"}, "component-energy": {"status": "valid", "domains": {
            "zone0": {"status": "valid", "name": "chip", "energy_j": 1.25, "mean_power_w": .05},
            "zone1": {"status": "unsupported", "reason": "unreadable"}}}}
        data = {"cpu_seconds": 4, "cpu_percent_one_logical_cpu": 16, "samples": 51, "elapsed_seconds": 25,
                "energy": energy, "pss_mib_median": 210, "session_pss_mib_median": 160,
                "collector_cpu_seconds": .12, "collector_transport_cpu_seconds_observed": None,
                "collector_transport_samples": 0, "collector_transport_in_uid_cpu_totals": False,
                "workload": {"verified_steps": 7, "begin_monotonic_ns": 10, "end_monotonic_ns": 2_000_000_010}}
        gaps = []
        source = block("overhead", "platform", {"app": {"resources": data}})
        rows = by_key(series.statistics_by_block([source], gaps=gaps))
        for key, value in (("samples", 51), ("elapsed_seconds", 25), ("sampling_rate_hz", 2),
                           ("cpu_seconds", 4), ("collector_cpu_seconds", .12), ("workload/elapsed_seconds", 2),
                           ("workload/verified_steps", 7), ("component/zone0/chip/energy_j", 1.25)):
            self.assertEqual(rows["app", key]["median"], value)
        self.assertNotIn(("app", "collector_transport_cpu_seconds_observed"), rows)
        self.assertEqual(by_key(gaps)["app", "collector_transport_cpu_seconds_observed"]["samples"], 0)
        self.assertEqual(by_key(gaps)["app", "component/zone1/energy_j"]["reason"], "unreadable")
        data["energy"] = "unsupported"
        legacy = series.statistics_by_block([block("overhead", "platform", {"app": {"resources": data}})])
        self.assertFalse(any(r["metric"].startswith("component/") for r in legacy))
