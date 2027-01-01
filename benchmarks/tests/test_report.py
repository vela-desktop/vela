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
from vela_bench import BenchError, measurements, pixels, presentation, report, report_data
from vela_bench.archive import atomic_json
from vela_bench.discovery import file_hash


class Report(unittest.TestCase):
    def test_curves_stop_at_the_tail_budget_and_exclude_warmup(self):
        rows, injections = input_rows()
        audit = measurements.input_metrics(rows, injections, profile={"mode": {"refresh_mhz": 60000}})
        next(r for r in rows if r.get("event") == "presented" and r["frame"] == 2)["presentation_ns"] += 200000
        bounds = report_data._latencies(rows, injections, audit)
        self.assertEqual([len(values) for values in bounds], [measurements.INPUT_SAMPLES] * 2)
        points = report_data._percentiles(bounds)
        self.assertEqual(len(points), 95)
        for q in (50, 95):
            for i, key in enumerate(("lower", "upper")):
                self.assertAlmostEqual(points[q-1][i], audit[f"injection_to_presentation_{key}_ms"][f"p{q}"])
        self.assertFalse(report_data._latencies(rows, injections[:-1], audit))
        for sample, events in ((dict(audit, warmup_actions=0), injections),
                               (dict(audit, actions=99), injections),
                               (audit, injections + injections[-1:])):
            with self.assertRaisesRegex(BenchError, "measurement budget"):
                report_data._latencies(rows, events, sample)
        injections[-1]["before_monotonic_ns"] -= 3000
        with self.assertRaisesRegex(BenchError, "Input curve"):
            report_data._latencies(rows, injections, audit)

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

    def test_historical_package_flags_cannot_enable_unsupported_deltas(self):
        from vela_bench.explorer import render_explorer
        data = archive("motion")
        self.assertTrue(data["performance_comparison_available"])
        data["plan"]["context"]["environment"]["packages"]["versions"] = {"glibc": "2.42"}
        self.assertFalse(report.desktop_differences(data))
        text = render(data)
        self.assertIn("Partial runtime inventory", text)
        self.assertNotIn("Vela minus Plasma", text)
        explorer, _ = render_explorer(data, [])
        self.assertIn("No desktop comparisons", explorer)
        self.assertNotIn('id="overlay"', explorer)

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

    def test_two_presentations_cannot_qualify_an_effective_frame_rate(self):
        def losses(blocks):
            sample = blocks[0]["audit"]["measurements"]["scenarios"]["neutral"]["motion"]
            sample.update(presented=2, discarded=598, gaps_over_1_5_refresh_periods=0,
                          window_monotonic_ns=[1_000_000_000, 11_000_000_000],
                          presentation_intervals_ms=dict(sample["presentation_intervals_ms"], samples=1, mean=16))
        data = archive("motion", targets=["vela"], change=losses)
        keys = {row["metric"]: row["median"] for row in report.measured_series(data)}
        self.assertNotIn("motion/effective_fps", keys)
        self.assertEqual(keys["motion/presented_fraction"], 2/600)
        self.assertEqual(keys["motion/observation_seconds"], 10)
        text = render(data)
        self.assertIn("Presented 2 / 600", text)
        self.assertIn("fps withheld", text)
        self.assertNotIn("62.5 fps", text)

    def test_header_counts_every_animation_and_names_the_slowest(self):
        def stalls(blocks):
            for block in blocks:
                if block["track"] == "client":
                    for name, sample in block["audit"]["measurements"]["scenarios"].items():
                        hit = name == ("cpu" if block["target"] == "plasma" else "gpu-control") and block["repetition"] == 2
                        sample["motion"]["gaps_over_1_5_refresh_periods"] = 9 if hit else 0
                        intervals = sample["motion"]["presentation_intervals_ms"]
                        sample["motion"]["presentation_intervals_ms"] = dict(intervals, mean=20 if hit else 10)

        header = render(archive("slow-apps", fast=False, change=stalls)).split("</aside>")[0].split("<aside>")[1]
        self.assertIn("Long frame intervals · four loads and their controls", header)
        self.assertIn("Plasma<span><b>9</b> / 14,376", header)
        self.assertIn("B3 controls alone · 0 / 7,188", header)
        self.assertIn("Slowest block 50 fps · CPU contention", header)
        self.assertIn("Vela<span><b>9</b> / 14,376", header)
        self.assertIn("B3 controls alone · 9 / 7,188", header)
        self.assertIn("Slowest block 50 fps · GPU contention control", header)
        motion = render(archive("motion", targets=["vela"]))
        self.assertIn("Long frame intervals · no load<", motion)
        self.assertNotIn("B3 controls alone", motion)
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
        # Implicit sync has one gap. Three other loads and all four controls keep two per block.
        self.assertIn("<b>43</b> / 14,376", render(first))
        result = compare(first, target="vela")
        document = presentation.comparison_html(result)
        for quantile in ("p50", "p95"):
            chart = document.split(f"<h3>Input latency · {quantile} · ms</h3>")[1].split("</div></div>")[0]
            for load in ("Implicit sync", "Explicit sync", "CPU contention", "GPU contention"):
                self.assertIn(f"<b>{load}</b>", chart)
            self.assertEqual((chart.count("<span>First</span>"), chart.count("<span>Second</span>")), (4, 4))
        rates = [r for r in result["targets"]["vela"]["metrics"] if r["metric"] == "motion/effective_fps"]
        self.assertEqual(rates[0]["left"], 40)
        self.assertEqual(rates[0]["left_range"], [20, 100])
        self.assertEqual(rates[0]["relative_percent"], 0)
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

    def test_withheld_comparison_names_each_changed_condition(self):
        first = archive("motion", targets=["vela"])
        second = archive("motion", targets=["vela"], environment={**first["plan"]["context"]["environment"], "kernel": "new"})
        second["plan"]["context"]["launcher_files"] = {"tool": "b" * 64, "other": "c" * 64}
        second["plan"]["context"]["local_application"] = {"font_sha256": "d" * 64}
        for block in second["plan"]["blocks"]:
            block["workload"] = "next-method"
            block["measurement_spec"] = dict(block["measurement_spec"], extra=1)
        result = compare(first, second)
        changes = {row["condition"]: row["change"] for row in result["condition_changes"]}
        self.assertEqual(changes["environment.kernel"], "test → new")
        self.assertEqual(changes["Installed benchmark files"], "2 changed")
        self.assertEqual(changes["installation.local_application"], "not recorded → recorded")
        self.assertIn({"condition": "Measurement method · motion", "change": f"{measurements.VERSION} → next-method"},
                      result["condition_changes"])
        self.assertFalse(any("settings" in name for name in changes))
        document = presentation.comparison_html(result)
        self.assertIn("<td>environment.kernel</td><td>test → new</td>", document)
        self.assertNotIn("What differs", presentation.comparison_html(compare(first)))
        rows = [dict(field=f"environment.packages.p{i}", left=1, right=2) for i in range(4)]
        self.assertEqual(report.condition_changes(rows), [{"condition": "environment.packages", "change": "4 changed values"}])

    def test_changed_outcomes_precede_the_full_table(self):
        def slower(blocks):
            for block in blocks:
                if block["track"] == "client":
                    motion = block["audit"]["measurements"]["scenarios"]["neutral"]["motion"]
                    motion["presentation_intervals_ms"] = dict(motion["presentation_intervals_ms"], p50=40)

        first = archive("motion", targets=["vela"], fast=False)
        document = presentation.comparison_html(compare(first, archive("motion", targets=["vela"], fast=False, change=slower)))
        section = document.split("<h3>What changed</h3>")[1].split("All matched measurements")[0]
        self.assertIn("1 of ", section)
        self.assertIn("on average with 3 blocks per side", section)
        self.assertIn("presentation_intervals_ms/p50</td><td>1 of 1</td><td>1 higher</td><td>neutral</td><td>12</td><td>40", section)
        self.assertNotIn("What changed", presentation.comparison_html(compare(archive("motion", targets=["vela"]))))

    def test_expected_separations_keep_the_fractional_upper_bound(self):
        data = archive("motion", targets=["vela"], fast=False)
        row = next(r for r in compare(data)["targets"]["vela"]["metrics"] if r["metric"] == "motion/discarded")
        for n, bound in ((1, "0.1"), (19, "1.9"), (777, "77.7")):
            section = presentation._release_changes([dict(row, scenario=str(i)) for i in range(n)])
            self.assertIn(f"up to {bound} on average", section)
            self.assertIn("exchangeable", section)

    def test_close_measurements_remain_distinct_in_comparison_tables(self):
        data = archive("motion", targets=["vela"], fast=False)
        outcome = compare(data)["targets"]["vela"]
        row = next(r for r in outcome["metrics"] if r["metric"] == "presentation_intervals_ms/p95")
        a, b = 1.7504835589941974, 1.75
        row.update(left=a, right=b, left_range=[a, a], right_range=[b, b], right_minus_left=b-a,
                   right_minus_left_range=[b-a, b-a])
        cells = "<td>1.750484</td><td>1.75</td><td>-0.0004836</td>"
        changes = presentation._release_changes([row])
        self.assertEqual(changes.count(cells), 2)
        self.assertIn(cells, presentation._release_summary(outcome))
        self.assertIn("[1.750484, 1.750484]</td><td>[1.75, 1.75]", changes)
        row.update(left=[1.2, b], right=[a, 2.0])
        self.assertIn("[1.2, 1.75]</td><td>[1.750484, 2]", presentation._delta_table([row]))

    def test_findings_and_bars_distinguish_close_latency_bounds(self):
        def latency(value):
            def change(blocks):
                for block in blocks:
                    if block["track"] == "client":
                        sample = block["audit"]["measurements"]["scenarios"]["neutral"]["input"]
                        for side in ("lower", "upper"):
                            sample[f"injection_to_presentation_{side}_ms"].update(p50=value, p95=value)
            return archive("responsiveness", targets=["vela"], fast=False, change=change)

        page = presentation.comparison_html(compare(latency(11.7504), latency(11.75)))
        self.assertIn("11.7504 ms for the first archive and 11.75 ms for the second archive", page)
        self.assertIn("<strong>[11.7504, 11.7504]</strong>", page)
        self.assertIn("<strong>[11.75, 11.75]</strong>", page)
        table = presentation._finding_table(("ms", "Control p50"), [("First", [11.7504, 11.7504]),
                                                                    ("Second", [11.75, 11.75])])
        self.assertIn("<td>[11.7504, 11.7504]</td>", table)

    def test_effective_rate_reaches_tables_and_desktop_differences(self):
        def rate(blocks):
            for block in blocks:
                if block["track"] == "client":
                    motion = block["audit"]["measurements"]["scenarios"]["neutral"]["motion"]
                    mean = 20 if block["target"] == "plasma" else 10
                    motion["presentation_intervals_ms"] = dict(motion["presentation_intervals_ms"], mean=mean)

        data = archive("motion", fast=False, change=rate)
        row = next(r for r in report.desktop_differences(data) if r["metric"] == "motion/effective_fps")
        self.assertEqual((row["left"], row["right"], row["relative_percent"]), (50, 100, 100))
        document = render(data)
        self.assertEqual(document.count("<td>motion/effective_fps</td>"), 3)
        self.assertFalse(report.desktop_differences(archive("motion", environment={}, change=rate)))

    def test_pixel_edges_separate_a_border_shadow_from_wrong_content(self):
        from unittest.mock import mock_open, patch

        width, height, corner = 300, 290, 9
        image = bytearray(b"\x20" * (width * height * 3))
        columns, rows = 280, 270
        for y in range(rows):
            for x in range(columns):
                i = 3 * ((y + 4) * width + x + 6)
                image[i:i+3] = bytes((x & 255, y & 255, ((x >> 8) & 15) * 16 + ((y >> 8) & 15)))
        for y in range(rows - 5, rows):
            for x in range(columns):
                image[3 * ((y + 4) * width + x + 6) + 1] ^= 1
        metadata = dict(event="pattern", method="coordinate-pattern-v1", protocol="wayland", viewport=True, scale120=120,
                        sequence=1, logical_width=columns, logical_height=rows, buffer_width=columns, buffer_height=rows)
        data = archive("scaling", targets=["vela"])
        block = data["blocks"][0]
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / block["id"]).mkdir()
            path = root / block["id"] / "sample.png"

            def locate():
                path.write_bytes(pixels.png_bytes(width, height, image))
                sample = dict(image_file="sample.png", metrics=pixels.pattern_metrics(path, metadata, [width, height], 1))
                scenarios = block["audit"]["measurements"]["scenarios"]
                scenarios.clear()
                scenarios["100-maximized"] = sample
                atomic_json(root / "manifest.json", {"files": {f"{block['id']}/sample.png": file_hash(path)}})
                return report_data.pixel_edges(root, data), sample

            located, _ = locate()
            self.assertEqual(located, {("vela", "100-maximized"): {"sides": {"bottom": 5}, "border": corner}})
            # A capture may grow between the archive audit and the plot read.
            raw = path.read_bytes()
            with patch.object(report_data, "_PNG_LIMIT", len(raw)):
                with patch.object(report_data.os, "fdopen", mock_open(read_data=raw)) as stream:
                    self.assertEqual(report_data.pixel_edges(root, data), located)
                    stream.return_value.read.assert_called_once_with(len(raw) + 1)
                path.write_bytes(raw + b"x")
                with self.assertRaisesRegex(BenchError, "PNG exceeds"):
                    report_data.pixel_edges(root, data)
            for x in (40, columns - 3):
                image[3 * ((100 + 4) * width + x + 6)] ^= 1
            located, sample = locate()
            self.assertEqual(located["vela", "100-maximized"]["sides"], {"bottom": 5, "left": 41, "right": 3})
            sample["metrics"]["different_pixels"] += 1
            with self.assertRaisesRegex(BenchError, "different pixels"):
                report_data.pixel_edges(root, data)
            path.write_bytes(b"changed")
            with self.assertRaisesRegex(BenchError, "changed"):
                report_data.pixel_edges(root, data)
            atomic_json(root / "manifest.json", {"files": {}})
            with self.assertRaisesRegex(BenchError, "not listed"):
                report_data.pixel_edges(root, data)
        self.assertFalse(report_data.pixel_edges("missing", data))

    def test_slow_inputs_use_the_long_interval_threshold_at_both_bounds(self):
        rows, injections = input_rows()
        shown = {r["frame"]: r for r in rows if r.get("event") == "presented"}
        frames = {r["input_id"]: r["frame"] for r in rows if r.get("event") == "commit"}
        measured = [(event, frames[i]) for i, event in enumerate(injections, 1)][measurements.INPUT_WARMUP:]
        # At 100 Hz the threshold is 15 ms. Two actions exceed it, one of them only at its upper bound.
        for event, frame in measured:
            shown[frame]["presentation_ns"] = event["after_monotonic_ns"] + 9_000_000
        for (event, frame), milliseconds in ((measured[3], 20), (measured[7], 15)):
            shown[frame]["presentation_ns"] = event["after_monotonic_ns"] + milliseconds * 1_000_000
        bounds = [[max(0, shown[f]["presentation_ns"] - e[k]) for e, f in measured]
                  for k in ("after_monotonic_ns", "before_monotonic_ns")]
        self.assertGreater(measured[7][0]["after_monotonic_ns"], measured[7][0]["before_monotonic_ns"])
        data = archive("responsiveness", targets=["vela"])
        block = next(b for b in data["blocks"] if b["track"] == "client")
        block["audit"]["measurements"]["scenarios"]["neutral"]["input"] = {
            "warmup_actions": measurements.INPUT_WARMUP, "actions": measurements.INPUT_SAMPLES,
            "injection_to_presentation_lower_ms": measurements.distribution(bounds[0]),
            "injection_to_presentation_upper_ms": measurements.distribution(bounds[1])}
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / block["id"]).mkdir()
            paths = [root / block["id"] / f"vela-measure-input{suffix}" for suffix in (".jsonl", ".injections.json")]
            paths[0].write_text("".join(json.dumps(row) + "\n" for row in rows))
            paths[1].write_text(json.dumps(injections))
            atomic_json(root / "manifest.json", {"files": {str(p.relative_to(root)): file_hash(p) for p in paths}})
            _, _, curves = report_data.report_context(root, dict(data, resolved_conditions={"mode": {"refresh_mhz": 100000}}))
            self.assertEqual((curves[0]["slow"], curves[0]["inputs"]), ([1, 2], measurements.INPUT_SAMPLES))
            self.assertNotIn("slow", report_data.report_context(root, data)[2][0])
