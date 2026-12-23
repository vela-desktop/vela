# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Cross-check report inputs against the original client statistics."""

import base64
import hashlib
import json
from pathlib import Path
import tempfile
import unittest

from test_comparison_gaps import archive, compare, render
from test_measurements import input_rows, motion_rows
from vela_bench import BenchError, measurements, presentation, report_data
from vela_bench.archive import atomic_json
from vela_bench.discovery import file_hash


class Report(unittest.TestCase):
    def test_curves_stop_at_the_tail_budget_and_exclude_warmup(self):
        rows, injections = input_rows()
        audit = measurements.input_metrics(rows, injections)
        next(r for r in rows if r.get("event") == "presented" and r["frame"] == 2)["presentation_ns"] += 200000
        points = report_data._percentiles(rows, injections, audit)
        self.assertEqual(len(points), 95)
        for q in (50, 95):
            for i, key in enumerate(("lower", "upper")):
                self.assertAlmostEqual(points[q-1][i], audit[f"injection_to_presentation_{key}_ms"][f"p{q}"])
        self.assertFalse(report_data._percentiles(rows, injections[:-1], audit))
        for sample, events in ((dict(audit, warmup_actions=0), injections),
                               (dict(audit, actions=99), injections),
                               (audit, injections + injections[-1:])):
            with self.assertRaisesRegex(BenchError, "measurement budget"):
                report_data._percentiles(rows, events, sample)
        injections[-1]["before_monotonic_ns"] -= 3000
        with self.assertRaisesRegex(BenchError, "Input curve"):
            report_data._percentiles(rows, injections, audit)

    def test_archived_frame_order_hashes_and_journal(self):
        raw, rows = motion_rows()
        motion = measurements.motion_metrics(raw, rows, {"mode": {"refresh_mhz": 60000}})
        data = archive("motion", targets=["vela"])
        block = data["blocks"][0]
        block["audit"]["measurements"]["scenarios"]["neutral"]["motion"] = motion
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            folder = root / block["id"]
            folder.mkdir()
            path = folder / "vela-measure-neutral-motion.jsonl"
            path.write_text("".join(json.dumps(row)+"\n" for row in reversed(rows)))
            journal = root / "campaign-events.jsonl"
            start = {"wall_time": "2026-01-02T03:04:05+00:00", "boot_id": "first", "monotonic_ns": 0}
            end = dict(start, monotonic_ns=80_000_000_000)
            journal.write_text(json.dumps(start) + "\n" + json.dumps(end) + "\n")
            files = {str(f.relative_to(root)): file_hash(f) for f in (path, journal)}
            atomic_json(root / "manifest.json", {"files": files})
            timing, traces, curves = report_data.report_context(root, data)
            self.assertIn("0h 01m 20s", timing)
            self.assertNotIn("span", report_data._timing([start, dict(end, boot_id="second")]))
            self.assertFalse(curves)
            self.assertEqual(traces[0]["intervals"], [16] * 599)
            path.write_text(raw)
            with self.assertRaisesRegex(BenchError, "changed"):
                report_data.report_context(root, data)
            with self.assertRaisesRegex(BenchError, "Frame trace"):
                report_data._intervals(rows, dict(motion, warmup_frames=0))

    def test_plot_reader_keeps_the_listed_directory_open(self):
        from unittest.mock import patch
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            folder = root / "block"
            folder.mkdir()
            name = "block/client.jsonl"
            path = root / name
            path.write_text("measured block")
            files = {name: file_hash(path)}
            self.assertIsNone(report_data._evidence(root, {}, name))
            self.assertEqual(report_data._evidence(root, files, name), b"measured block")
            # The original path was checked before the directory changed.
            with patch.object(report_data, "_archived_file", return_value=path):
                original = folder.rename(root / "previous")
                folder.symlink_to(original, target_is_directory=True)
                with self.assertRaises(OSError):
                    report_data._evidence(root, files, name)

    def test_document_policy_and_package_claims(self):
        data = archive("responsiveness")
        identity = data["plan"]["context"]["targets"]
        identity["plasma"]["artifact"] = {"package": "kwin", "version": ["1", "2"], "status": "package-only"}
        identity["vela"]["artifact"] = {"status": "ambiguous-package"}
        identity["vela"]["packages"] = {"versions": {"vela": "3", "vela-git": "4"}}
        with tempfile.TemporaryDirectory() as tmp:
            presentation.render_suite(tmp, data)
            report = (Path(tmp) / "report.html").read_text()
            explorer = (Path(tmp) / "explorer.html").read_text()
        self.assertNotIn("<script", report)
        self.assertIn('href="./explorer.html"', report)
        self.assertEqual(report.count("ambiguous package inventory"), 2)
        self.assertIn("ambiguous package inventory", presentation.comparison_html(compare(data)))
        self.assertIn('href="./report.html"', explorer)
        self.assertEqual(explorer.count("<script"), 1)
        script = explorer.split("<script>")[1].split("</script>")[0]
        digest = base64.b64encode(hashlib.sha256(script.encode()).digest()).decode()
        self.assertIn(f"script-src 'sha256-{digest}'", explorer)
        self.assertIn("default-src 'none'", explorer)
        self.assertNotIn("src=", explorer)
        self.assertIn("file-mismatch", presentation._version("vela", {"artifact": {
            "package": "vela", "version": "0.3", "status": "file-mismatch"}}))

    def test_header_counts_every_animation_and_names_the_slowest(self):
        def stalls(blocks):
            for block in blocks:
                if block["track"] == "client":
                    for name, sample in block["audit"]["measurements"]["scenarios"].items():
                        hit = name == "cpu" and block["target"] == "plasma" and block["repetition"] == 2
                        sample["motion"]["gaps_over_1_5_refresh_periods"] = 9 if hit else 0
                        intervals = sample["motion"]["presentation_intervals_ms"]
                        sample["motion"]["presentation_intervals_ms"] = dict(intervals, mean=20 if hit else 10)

        header = render(archive("slow-apps", fast=False, change=stalls)).split("</aside>")[0].split("<aside>")[1]
        self.assertIn("Long frame intervals · four loads", header)
        self.assertIn("Plasma<span><b>9</b> / 7,188", header)
        self.assertIn("Slowest block 50 fps · CPU contention", header)
        self.assertIn("Vela<span><b>0</b> / 7,188", header)
        self.assertIn("Slowest block 100 fps", header)
        self.assertIn("Long frame intervals · no load<", render(archive("motion", targets=["vela"])))
        self.assertNotIn("<aside>", render(archive("overhead")))
        self.assertNotIn("<aside>", render(archive("motion", environment={})))

    def test_chance_note_accompanies_repeated_pairs_only(self):
        note = "separate completely by chance up to 10% of the time"
        repeated = archive("responsiveness", fast=False)
        self.assertIn(note, render(repeated))
        self.assertIn(note, presentation.comparison_html(compare(repeated, target="vela")))
        for data in (archive("responsiveness"), archive("responsiveness", targets=["vela"], fast=False)):
            self.assertNotIn("by chance", render(data))

    def test_independent_context_never_unlocks_an_incompatible_delta(self):
        def set_times(blocks):
            for b in blocks:
                if b["track"] == "client":
                    motion = b["audit"]["measurements"]["scenarios"]["implicit"]["motion"]
                    motion["gaps_over_1_5_refresh_periods"] = int(b["repetition"] == 3)
                    motion["presentation_intervals_ms"]["mean"] = (10, 25, 50)[b["repetition"] - 1]

        first = archive("slow-apps", fast=False, change=set_times)
        # Implicit sync has one gap. Each other load keeps two in every block.
        self.assertIn("<b>19</b> / 7,188", render(first))
        result = compare(first, target="vela")
        self.assertIn("Input latency · ms", presentation.comparison_html(result))
        rates = [r for r in result["targets"]["vela"]["metrics"] if r["metric"] == "motion/effective_fps"]
        self.assertEqual(rates[0]["left"], 40)
        self.assertEqual(rates[0]["left_range"], [20, 100])
        self.assertIsNone(rates[0]["relative_percent"])
        second = archive("slow-apps", fast=False, change=set_times)
        second["plan"]["seed"] = 1
        result = compare(first, second, target="vela")
        self.assertFalse(result["targets"]["vela"]["metrics"])
        document = presentation.comparison_html(result)
        self.assertNotIn("Key findings", document)
        self.assertNotIn("Change (%)", document)
        self.assertIn("Independent observations only", document)
        self.assertIn("0 / 0 / 1", document)
        second["stage"] = "interrupted"
        self.assertNotIn("observations", compare(first, second)["targets"]["vela"])
