# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check the browser payload against independent blocks and approved comparisons."""

import html
import json
import unittest

from test_suite import fixture
from vela_bench import explorer, suite


def document(plan, blocks, traces=(), curves=()):
    data = suite.summarize(plan, blocks)
    data.update(plan=plan, stage="done", blocks=blocks, run_id="c" * 32, resolved_conditions={"mode": {"refresh_mhz": 120000}})
    body, script = explorer.render_explorer(data, traces, curves)
    encoded = body.split('<div hidden id="explorer-data">')[1].split('</div>')[0]
    return json.loads(html.unescape(encoded)), body, script


class Explorer(unittest.TestCase):
    def test_exact_bounds_and_only_audited_differences(self):
        plan, blocks = fixture(fast=False, phases=["responsiveness"])
        for block in blocks:
            if block["track"] == "client" and block["target"] == "plasma":
                sample = block["audit"]["measurements"]["scenarios"]["neutral"]["input"]
                sample["injection_to_presentation_lower_ms"] = dict(sample["injection_to_presentation_lower_ms"], p95=9)
        data, body, _ = document(plan, blocks)
        self.assertNotIn('id="timeline"', body)
        self.assertIn('id="overlay"', body)
        self.assertEqual(data["campaign"], "c" * 32)
        self.assertEqual(data["difference"], "Vela − Plasma")
        rows = {r["metric"]: r for r in data["rows"] if r["track"] == "client"}
        p95 = rows["injection_to_presentation_ms/p95"]
        self.assertEqual(p95["delta"], [0, 4])
        self.assertEqual(p95["values"][data["targets"].index("plasma")]["blocks"]["3"], [9, 14])
        self.assertIsNone(rows["injection_to_presentation_upper_ms/p95"]["delta"])

    def test_curves_keep_each_repetition_and_both_endpoints(self):
        plan, blocks = fixture(fast=False, phases=["responsiveness"], targets=["vela"])
        curves = [dict(target="vela", phase="responsiveness", scenario="neutral", repetition=i,
                       percentiles=[[p/100+i, p/100+i+.1] for p in range(1, 96)]) for i in (1, 2, 3)]
        data, body, _ = document(plan, blocks, curves=curves)
        self.assertIn('id="curve"', body)
        self.assertNotIn('id="timeline"', body)
        self.assertEqual(data["curves"], curves)

    def test_sparse_repetitions_do_not_shift_or_promote_to_a_comparison(self):
        plan, blocks = fixture(fast=False, phases=["motion"])
        first = next(b for b in blocks if b["id"] == "motion-vela-r1")
        first.update(status="interrupted", audit={})
        trace = dict(target="vela", phase="motion", scenario="neutral", repetition=2, intervals=[8.3, 16.7])
        data, body, _ = document(plan, blocks, [trace])
        self.assertIn("Incomplete campaign", body)
        self.assertIn('id="timeline"', body)
        self.assertEqual(data["traces"], [trace])
        self.assertEqual(data["threshold"], 12.5)
        self.assertFalse(data["difference"])
        self.assertNotIn('id="overlay"', body)
        for row in data["rows"]:
            self.assertIsNone(row["delta"])
            if row["track"] == "client":
                self.assertEqual(set(row["values"][data["targets"].index("vela")]["blocks"]), {"2", "3"})

    def test_single_target_and_empty_blocks(self):
        plan, blocks = fixture(phases=["overhead"], targets=["plasma"])
        data, body, _ = document(plan, blocks)
        self.assertIn("Single pass", body)
        self.assertEqual(data["targets"], ["plasma"])
        self.assertTrue(all(len(r["values"]) == 1 for r in data["rows"]))
        for block in blocks:
            block.update(status="failed", audit={})
        body, script = explorer.render_explorer(suite.summarize(plan, blocks), [])
        self.assertIn("No accepted measurements", body)
        self.assertFalse(script)

    def test_text_roundtrips_without_entering_html_or_code(self):
        plan, blocks = fixture(phases=["motion"], sync=True)
        _, _, original = document(plan, blocks)
        text = 'literal &amp; </div><script>unexpected</script> "quoted"'
        trace = dict(target="vela", phase="motion", scenario=text, repetition=1, intervals=[14.02])
        data, body, script = document(plan, blocks, [trace])
        self.assertIn("Diagnostic profile", body)
        self.assertNotIn("<script>", body)
        self.assertNotIn("innerHTML", script)
        self.assertEqual(data["traces"][0]["scenario"], text)
        self.assertEqual(script, original)

    def test_effective_rate_follows_the_same_eligibility(self):
        plan, blocks = fixture(fast=False, phases=["motion"])
        for block in blocks:
            if block["track"] == "client":
                motion = block["audit"]["measurements"]["scenarios"]["neutral"]["motion"]
                motion["presentation_intervals_ms"] = dict(motion["presentation_intervals_ms"],
                                                           mean=10 if block["target"] == "vela" else 20)

        def rate():
            return next(r for r in document(plan, blocks)[0]["rows"] if r["metric"] == "motion/effective_fps")

        self.assertEqual(rate()["delta"], 50)
        self.assertEqual(sorted(v["median"] for v in rate()["values"]), [50, 100])
        next(b for b in blocks if b["id"] == "motion-vela-r1").update(status="interrupted", audit={})
        self.assertIsNone(rate()["delta"])
