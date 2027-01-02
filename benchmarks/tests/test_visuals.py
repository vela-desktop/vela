# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Static report views over the same block summaries as the CLI."""

import unittest

from test_suite import fixture
from vela_bench import suite, visuals


def render(plan, blocks, traces=(), curves=(), edges=None):
    return visuals.sections(dict(suite.summarize(plan, blocks), plan=plan, blocks=blocks), traces, curves, edges)


class StaticViews(unittest.TestCase):
    def test_animation_and_collector_costs_keep_separate_denominators(self):
        plan, blocks = fixture(phases=["overhead"], targets=["vela"])
        scenes = blocks[0]["audit"]["measurements"]["scenarios"]
        scenes["active-animation"]["resources"].update(cpu_seconds=1.8, elapsed_seconds=40,
            workload=dict(presented=900, discarded=900, submitted=1800))
        scenes["idle"]["resources"].update(collector_cpu_seconds=.5, collector_children_cpu_seconds=.75)
        text = render(plan, blocks)
        self.assertIn("<td>Vela</td><td>40</td><td>1.8</td><td>900</td><td>900</td><td>2</td>", text)
        self.assertIn("<td>idle</td><td>Vela</td><td>0.5</td><td>0.75</td>", text)
        self.assertIn("Transport observations can overlap", text)

    def test_selected_phases_and_bound_endpoints(self):
        plan, blocks = fixture(phases=["responsiveness"], targets=["plasma"], fast=False)
        for b in blocks:
            if b["track"] == "client":
                sample = b["audit"]["measurements"]["scenarios"]["neutral"]["input"]
                hi = sample["injection_to_presentation_upper_ms"]
                sample["injection_to_presentation_upper_ms"] = dict(hi, p95=hi["p95"] + 2.5)
        text = render(plan, blocks)
        self.assertIn('id="b1"', text)
        self.assertIn("<strong>[13, 15.5]</strong>", text)
        self.assertIn("Plasma", text)
        self.assertNotIn("Vela", text)
        self.assertNotIn('id="b2"', text)
        self.assertNotIn("<script", text)
        self.assertIn("Alt+Tab", text)

    def test_motion_strip_uses_intervals_and_keeps_repetition_identity(self):
        plan, blocks = fixture(phases=["motion"], targets=["vela"], fast=False)
        samples = blocks[0]["audit"]["measurements"]["scenarios"]["neutral"]["motion"]
        samples["presentation_intervals_ms"] = dict(samples["presentation_intervals_ms"], samples=99)
        trace = dict(target="vela", phase="motion", scenario="neutral", repetition=3, intervals=[10, 30, 20] * 40)
        text = render(plan, blocks, [trace, dict(trace, scenario="implicit", intervals=[999])])
        self.assertIn("<td>Vela</td><td>12</td><td>—</td>", text)
        self.assertIn("R3</b> · 50.00 fps · 30 ms peak", text)
        self.assertIn("peak at interval 2", text)
        self.assertNotIn("999 ms peak", text)
        self.assertNotIn("<polyline", render(plan, blocks))

    def test_latency_curves_preserve_bounds_and_require_eligible_blocks(self):
        plan, blocks = fixture(phases=["responsiveness"], fast=False)
        curves = []
        for b in blocks:
            if b["track"] == "client":
                lo = (2, 1, 4)[b["repetition"] - 1]
                curves.append(dict(target=b["target"], phase="responsiveness", scenario="neutral",
                                   repetition=b["repetition"], percentiles=[[lo, lo + 1]] * 95))
        text = render(plan, blocks, curves=curves)
        self.assertIn("Vela · solid", text)
        self.assertIn("Plasma · dashed", text)
        self.assertEqual(text.count("<polyline"), 4)
        self.assertIn("614,98.00", text)
        self.assertIn("614,58.00", text)
        self.assertNotIn("<polyline", render(plan, blocks, curves=curves[:-1]))
        first = blocks[0]["audit"]["measurements"]["scenarios"]["neutral"]["input"]
        first["injection_to_presentation_lower_ms"]["samples"] = 99
        self.assertNotIn("<polyline", render(plan, blocks, curves=curves))

    def test_load_strip_follows_the_worst_load(self):
        plan, blocks = fixture(phases=["slow-apps"], fast=False)
        clients = [b["audit"]["measurements"]["scenarios"] for b in blocks if b["track"] == "client"]
        for scenarios in clients:
            for sample in scenarios.values():
                sample["motion"]["gaps_over_1_5_refresh_periods"] = 0
                sample["motion"]["presentation_intervals_ms"] = dict(sample["motion"]["presentation_intervals_ms"], mean=10)
        traces = [dict(target="vela", phase="slow-apps", scenario=mode, repetition=1, intervals=[10, peak])
                  for mode, peak in (("implicit", 111), ("cpu", 222), ("gpu", 333))]
        clients[0]["gpu"]["motion"]["presentation_intervals_ms"]["mean"] = 12.5
        text = render(plan, blocks, traces)
        self.assertIn("No load produced a long interval", text)
        self.assertIn("333 ms peak", text)
        self.assertIn("<td>80</td><td>0 / 0 / 0</td>", text)
        # One stall in one block outranks a slower load without any stall.
        clients[-1]["cpu"]["motion"]["gaps_over_1_5_refresh_periods"] = 1
        text = render(plan, blocks, traces)
        self.assertIn("Frame pacing under load · CPU contention", text)
        self.assertIn("222 ms peak", text)
        self.assertNotIn("111 ms peak", text)
        self.assertNotIn("333 ms peak", text)

    def test_load_strip_does_not_rank_unavailable_rates(self):
        plan, blocks = fixture(phases=["slow-apps"], targets=["vela"])
        scenarios = next(b["audit"]["measurements"]["scenarios"] for b in blocks if b["track"] == "client")
        for sample in scenarios.values():
            motion = sample["motion"]
            motion.update(presented=100, discarded=500, gaps_over_1_5_refresh_periods=0)
            motion["presentation_intervals_ms"] = dict(motion["presentation_intervals_ms"], samples=99, mean=16)
        traces = [dict(target="vela", phase="slow-apps", scenario=mode, repetition=1, intervals=[16] * 99)
                  for mode in ("cpu", "gpu", "explicit", "implicit")]
        text = render(plan, blocks, traces)
        self.assertNotIn("lowest effective rate", text)
        self.assertIn("No load has enough intervals", text)
        self.assertIn("99 intervals", text)

        # A single eligible load can be identified without ranking the others.
        gpu = scenarios["gpu"]["motion"]
        gpu.update(presented=101, discarded=499)
        gpu["presentation_intervals_ms"]["samples"] = 100
        traces[1]["intervals"].append(16)
        text = render(plan, blocks, traces)
        self.assertIn("Frame pacing under load · GPU contention", text)
        self.assertIn("62.50 fps", text)
        self.assertNotIn("lowest effective rate", text)

    def test_load_rate_tiebreak_requires_every_desktop_and_repetition(self):
        plan, blocks = fixture(phases=["slow-apps"], fast=False)
        traces = [dict(target="vela", phase="slow-apps", scenario=mode, repetition=1, intervals=[mean] * 100)
                  for mode, mean in (("cpu", 20), ("gpu", 10))]
        short = {}
        for block in blocks:
            if block["track"] != "client":
                continue
            for mode, sample in block["audit"]["measurements"]["scenarios"].items():
                motion = sample["motion"]
                mean = 20 if mode == "cpu" else 10
                count = 100
                if block["target"] == "plasma" and block["repetition"] == 2:
                    short[mode] = motion
                    count = 99
                motion.update(presented=count + 1, discarded=599 - count, gaps_over_1_5_refresh_periods=0)
                motion["presentation_intervals_ms"] = dict(motion["presentation_intervals_ms"], samples=count, mean=mean)

        # Vela has a rate for every load. Plasma lacks one repetition per load.
        text = render(plan, blocks, traces)
        self.assertIn("This trace is an example", text)
        self.assertNotIn("eligible load", text)

        # Only GPU has complete rates across both desktops, even though Vela's CPU rate is lower.
        gpu = short["gpu"]
        gpu.update(presented=101, discarded=499)
        gpu["presentation_intervals_ms"]["samples"] = 100
        text = render(plan, blocks, traces)
        self.assertIn("Frame pacing under load · GPU contention", text)
        self.assertIn("eligible load", text)

        # A long interval still takes priority over complete frame rates.
        short["cpu"]["gaps_over_1_5_refresh_periods"] = 1
        text = render(plan, blocks, traces)
        self.assertIn("Frame pacing under load · CPU contention", text)
        self.assertIn("highest share of long intervals", text)

    def test_matched_effect_uses_control_in_each_block(self):
        plan, blocks = fixture(phases=["slow-apps"], targets=["vela"], fast=False)
        for b in blocks:
            if b["track"] == "client":
                scenarios = b["audit"]["measurements"]["scenarios"]
                scenarios["gpu"]["degradation"] = {"animation_gap_count_delta": 0}
                scenarios["implicit"]["motion"]["gaps_over_1_5_refresh_periods"] = int(b["repetition"] == 3)
                loaded, control = [(9, 8), (25, 30), (19, 3)][b["repetition"] - 1]
                for name, value in (("gpu", loaded), ("gpu-control", control)):
                    sample = scenarios[name]["input"]
                    for key in ("injection_to_presentation_lower_ms", "injection_to_presentation_upper_ms"):
                        sample[key] = dict(sample[key], p95=value)
        text = render(plan, blocks)
        self.assertIn("<td>[8, 8]</td><td>[19, 19]</td><td>[1, 1]</td>", text)
        self.assertIn("Explicit sync", text)
        self.assertIn("Implicit sync", text)
        self.assertIn("CPU contention", text)
        self.assertIn("<td>0 / 0 / 1</td>", text)

    def test_scaling_uses_visible_area_and_keeps_isolated_errors(self):
        plan, blocks = fixture(phases=["scaling"], targets=["vela"], fast=False)
        for b in blocks:
            for name, sample in b["audit"]["measurements"]["scenarios"].items():
                spike = b["repetition"] == 2 and name == "175-snap-left"
                sample["metrics"] = {"checked_pixels": 1000, "different_pixels": 9 if spike else 0,
                                     "offscreen_pixels": 100 if spike else 0}
        text = render(plan, blocks)
        self.assertIn("<td>175%</td><td>Vela</td><td>0%</td><td>1%</td>", text)
        # Without the captures the location stays unknown, never zero.
        self.assertIn("<td>—</td><td>1 / 75</td>", text)
        self.assertIn("<td>None</td><td>0 / 75</td>", text)
        edges = {("vela", "175-snap-left"): {"sides": {"bottom": 3, "right": 1}, "border": 15}}
        self.assertIn("<td>bottom 3 · right 1</td><td>1 / 75</td>", render(plan, blocks, edges=edges))
        self.assertIn("<td>Native pattern</td><td>Vela</td><td>n/a</td><td>10%</td>", text)
        self.assertIn("<td>qt-xwayland</td><td>Vela</td><td>—</td>", text)

    def test_optional_energy_is_source_specific_and_escaped(self):
        plan, blocks = fixture(phases=["overhead"], targets=["vela"])
        self.assertIn("No energy source has complete readings", render(plan, blocks))
        energy = blocks[0]["audit"]["measurements"]["scenarios"]["idle"]["resources"]["energy"]
        energy["system-energy"] = dict(status="valid", source="<meter>", method="test", energy_j=12.5)
        text = render(plan, blocks)
        self.assertIn("system/&lt;meter&gt;/test/energy_j</td><td>12.5</td><td>J", text)
        self.assertNotIn("<meter>", text)
