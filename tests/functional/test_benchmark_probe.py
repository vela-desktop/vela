# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Real protocol traffic on an isolated headless compositor, not a DRM benchmark."""

import json
import subprocess
from pathlib import Path
import sys
import tempfile
import time
import unittest

from harness import Session, tool

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "benchmarks"))
from vela_bench.diagnostics import parse_probe
from vela_bench.desktop_pixels import evidence
from vela_bench.calibration import Lines


class BenchmarkPresentationProbe(unittest.TestCase):
    def stop(self, process):
        if process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=3)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=3)
        for stream in (process.stdin, process.stdout, process.stderr):
            if stream is not None:
                stream.close()
    def probe(self, session, frames, delay=0):
        result = subprocess.run([tool("vela-bench-probe"), "--frames", str(frames), "--delay-ms", str(delay),
                                 "--timeout", "5"], env=session.client_env, text=True, capture_output=True, timeout=8)
        self.assertEqual(result.returncode, 0, result.stderr + "\n" + result.stdout)
        metrics = parse_probe(result.stdout, frames=frames, delay=delay)
        self.assertEqual(metrics["frames"], frames)
        self.assertEqual(metrics["scope"], "diagnostic-client-only")
        records = [json.loads(line) for line in result.stdout.splitlines()]
        summary = records[-1]
        metadata = next(row for row in records if row["event"] == "probe")
        self.assertEqual(metadata["display_protocol"], "wayland")
        self.assertEqual(metadata["window_protocol"], "xdg-shell")
        self.assertEqual(metadata["buffer_backend"], "wl_shm")
        self.assertEqual(summary["event"], "summary")
        self.assertTrue(summary["complete"])
        self.assertEqual(summary["committed"], frames)
        self.assertEqual(summary["presented"] + summary["discarded"], frames)
        self.assertGreater(summary["presented"], 0)
        commits = [x for x in records if x["event"] == "commit"]
        terminal = [x for x in records if x["event"] in ("presented", "discarded")]
        self.assertEqual([x["frame"] for x in commits], list(range(1, frames + 1)))
        self.assertEqual(sorted(x["frame"] for x in terminal), list(range(1, frames + 1)))
        for row in terminal:
            if row["event"] == "presented":
                self.assertGreaterEqual(row["presentation_ns"], row["commit_clock_ns"])
        return records

    def test_each_submission_has_matching_feedback_and_clock_identity(self):
        with Session(size="800x600@60") as session:
            records = self.probe(session, 12)
            clocks = [x for x in records if x["event"] == "clock"]
            self.assertEqual(len(clocks), 1)
            self.assertIsInstance(clocks[0]["presentation_clock_id"], int)
            commits = [x["commit_clock_ns"] for x in records if x["event"] == "commit"]
            self.assertTrue(all(a < b for a, b in zip(commits, commits[1:])))

    def test_known_client_delay_is_recorded_without_relabeling_it_gpu_delay(self):
        with Session(size="800x600@60") as session:
            records = self.probe(session, 3, delay=150)
            metadata = next(x for x in records if x["event"] == "probe")
            self.assertEqual(metadata["scope"], "diagnostic-client-only")
            self.assertEqual(metadata["delay_requested_ms"], 150)
            delays = [x["delay_elapsed_ns"] for x in records if x["event"] == "commit"]
            self.assertEqual(len(delays), 3)
            self.assertTrue(all(value >= 150_000_000 for value in delays))

    def test_input_fixture_maps_raw_f24_to_distinct_presented_frames(self):
        # This checks the client with Vela's headless debug transport. It is
        # deliberately not a claim that the real uinput/DRM path is qualified.
        with Session(size="800x600@60") as session:
            anchor = subprocess.Popen([tool('vela-input'),'sleep','10000'],env=session.client_env,
                stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
            self.addCleanup(self.stop,anchor)
            probe = subprocess.Popen([tool("vela-bench-probe"), "--inputs", "3", "--timeout", "6"],
                env=session.client_env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0)
            self.addCleanup(self.stop, probe)
            lines=Lines(probe)
            while lines.next(time.monotonic()+6).get('event')!='input-ready':
                pass
            sender = subprocess.Popen([tool("vela-input"), "keycode", "194", "sleep", "150",
                "keycode", "194", "sleep", "150", "keycode", "194", "sleep", "100"],
                env=session.client_env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            self.addCleanup(self.stop, sender)
            while lines.next(time.monotonic()+9).get('event')!='summary':
                pass
            output, errors = probe.communicate(timeout=3)
            _, sender_errors = sender.communicate(timeout=3)
            self.assertEqual(sender.returncode, 0, sender_errors)
            self.assertEqual(probe.returncode, 0, errors + output)
            rows = lines.records
            self.assertEqual([row["action_id"] for row in rows if row["event"] == "input"], [1, 2, 3])
            self.assertEqual([row["input_id"] for row in rows if row["event"] == "commit"], [0, 1, 2, 3])
            filtered = "".join(json.dumps(row) + "\n" for row in rows if row["event"] not in ("input", "input-ready"))
            parse_probe(filtered, frames=4, method="wayland-input-presentation-v1", scope="software-input-to-reported-presentation")

    def test_capture_preserves_visual_frame_identity(self):
        with Session(size="800x600@60") as session:
            probe = subprocess.Popen([tool("vela-bench-probe"), "--frames", "120", "--delay-ms", "40", "--timeout", "10"],
                env=session.client_env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, bufsize=0)
            self.addCleanup(self.stop, probe)
            lines = Lines(probe)
            deadline = time.monotonic() + 5
            while lines.next(deadline).get("event") != "presented":
                pass
            with tempfile.TemporaryDirectory() as directory:
                image = Path(directory) / "capture.png"
                subprocess.run([tool("vela-screen-dump"), str(image)], env=session.client_env,
                               check=True, capture_output=True, timeout=5)
                data = evidence(image)
                self.assertEqual((data["width"], data["height"]), (800, 600))
                self.assertEqual(len(data["markers"]), 1)
                self.assertGreater(data["markers"][0]["frame"], 0)
                adapter = Path(tool("vela-bench-desktop"))
                if adapter.is_file():
                    decoded = subprocess.run([str(adapter), "--analyze", str(image)],
                                             check=True, capture_output=True, text=True, timeout=5)
                    self.assertEqual(json.loads(decoded.stdout)["markers"], data["markers"])


if __name__ == "__main__":
    unittest.main()
