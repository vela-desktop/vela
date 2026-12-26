# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Real pipe and temporary-file tests. No display, services or input devices."""

import hashlib
import json
import os
from pathlib import Path
import tempfile
import time
from types import SimpleNamespace
import unittest
from unittest.mock import patch

from vela_bench import BenchError, desktop_base, desktop_spool, native_pixels
from vela_bench.archive import read_json
from vela_bench.calibration import Lines, capture_worker
from vela_bench.host import Layout
from vela_bench.pixels import png_rgb
from vela_bench.targets import measured


class RawDesktop(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.profile = {"mode": {"width": 3, "height": 2}}
        self.session = desktop_spool.CaptureSession(self.root, "vela")
        self.addCleanup(self.session.close)
        self.colors = [bytes((i, 10, 255-i)) for i in range(12)]
        self.payload = b"".join(color * 6 for color in self.colors)

    def frames(self):
        return [dict(event="capture", backend=measured("vela").capture, index=i, width=3, height=2,
                     begin_monotonic_ns=str(2*i), end_monotonic_ns=str(2*i+1), markers=[], rectangles={},
                     tiles=[int.from_bytes(c, "big")] * 576) for i, c in enumerate(self.colors)]

    def pipe(self, data):
        read, write = os.pipe()
        stream = self.enterContext(os.fdopen(read, "rb", buffering=0))
        with os.fdopen(write, "wb") as writer:
            writer.write(data)
        return Lines(SimpleNamespace(stdout=stream))

    def stage(self, name, prefix=0, payload=None):
        data = self.payload if payload is None else payload
        rows = self.frames()
        desktop_base.validate_frames(rows, "vela", self.profile, self.root, name, staged=True)
        lines = self.pipe(data[prefix:])
        lines.pending.extend(data[:prefix])
        self.session.stage(lines, name, rows, time.monotonic()+2)
        return {"id":name, "captures": rows}

    def test_metadata_then_binary_and_one_sync_per_file_before_first_png(self):
        order = []
        sync, encode = os.fdatasync, desktop_spool.desktop_png

        def syncing(fd):
            order.append("sync")
            sync(fd)

        def encoding(*args):
            order.append("encode")
            return encode(*args)

        with patch.object(os, "fdatasync", side_effect=syncing), patch.object(desktop_spool, "desktop_png", encoding):
            base = {"status":"passed","failures":[], "actions":[self.stage("window-drag", 7)]}
            result = {"status":"passed","failures":[], "base":base, "actions":[self.stage("panel-open", len(self.payload))]}
            self.assertEqual(order, [])
            self.assertEqual(list(self.root.iterdir()), [])
            self.session.finish(result)
        self.assertEqual(order, ["sync"]*2+["encode"]*24)
        self.assertEqual(read_json(self.root/"vela-desktop-base.json"), base)
        self.assertEqual(read_json(self.root/"vela-desktop.json"), result)
        self.assertEqual(result["status"], "passed")
        for action in (base["actions"][0], result["actions"][0]):
            rows = action["captures"]
            desktop_base.validate_frames(rows, "vela", self.profile, self.root, action["id"],
                                         pixel_reader=desktop_base.decode_capture, rectangles=True)
            for i, row in enumerate(rows):
                path = self.root/row["image_file"]
                self.assertEqual(png_rgb(path), (3, 2, self.colors[i]*6))
                self.assertEqual(row["image_sha256"], hashlib.sha256(path.read_bytes()).hexdigest())
            rows[1]["tiles"][0] ^= 1
            with self.assertRaisesRegex(BenchError, "original pixels"):
                desktop_base.validate_frames(rows, "vela", self.profile, self.root, action["id"],
                                              pixel_reader=desktop_base.decode_capture)
        self.assertTrue(all(f.closed for f, _ in self.session.batches.values()))

    def test_lines_preserves_arbitrary_binary_suffix_after_last_record(self):
        data = (json.dumps({"index":11}) + "\n").encode() + self.payload
        lines = self.pipe(data)
        self.assertEqual(lines.next(time.monotonic()+1), {"index":11})
        self.assertEqual(lines.pending, self.payload)
        self.session.stage(lines, "panel-close", self.frames(), time.monotonic()+1)
        stream, _ = self.session.batches["panel-close"]
        self.assertEqual(os.pread(stream.fileno(), len(self.payload), 0), self.payload)

    def test_short_trailing_or_stalled_stream_never_commits_a_batch(self):
        for data in (b"", self.payload[:-1], self.payload+b"\n"):
            with self.subTest(length=len(data)), self.assertRaisesRegex(BenchError, "RGB"):
                self.stage("resize", payload=data)
        with self.assertRaisesRegex(BenchError, "deadline"):
            self.session.stage(self.pipe(b""), "resize", self.frames(), 0)
        self.assertEqual(self.session.batches, {})
        self.assertEqual(list(self.root.iterdir()), [])

    def test_delayed_error_on_last_file_fails_whole_session(self):
        base = {"status":"passed","failures":[], "actions":[self.stage("one")]}
        result = {"status":"passed","failures":[], "base":base, "actions":[self.stage("two")]}
        with patch.object(os, "fdatasync", side_effect=[None, OSError("delayed write")]):
            self.session.finish(result)
        self.assertEqual(result["status"], "failed")
        self.assertIn("delayed write", result["failures"][0])
        self.assertEqual(base["status"], "failed")
        self.assertEqual(read_json(self.root/"vela-desktop-base.json"), base)
        self.assertEqual(read_json(self.root/"vela-desktop.json"), result)
        self.assertEqual(list(self.root.glob("*.png")), [])
        self.assertTrue(all(f.closed for f, _ in self.session.batches.values()))

    def test_unmatched_batch_cannot_publish_success(self):
        first, second = self.stage("one"), self.stage("two")
        result = {"status":"passed", "failures":[], "actions":[second, first]}
        self.session.finish(result)
        self.assertEqual(result["status"], "failed")
        self.assertIn("reordered", result["failures"][0])
        self.assertFalse(list(self.root.glob("*.png")))

    def test_teardown_failure_keeps_metadata_and_releases_storage(self):
        result = {"status":"passed", "failures":[], "actions":[self.stage("one")]}
        self.session.observation = result
        self.session.abort()
        self.assertTrue(all(f.closed for f, _ in self.session.batches.values()))
        self.assertEqual(read_json(self.root/"vela-desktop.json"), result)
        self.assertEqual(result["status"], "failed")
        self.assertIn("interrupted", result["failures"][0])
        self.assertFalse(list(self.root.glob("*.png")))

    def test_private_storage_limits_cancellation_and_no_clobber(self):
        with patch.object(os, "posix_fallocate", side_effect=OSError("disk full")), self.assertRaisesRegex(OSError, "disk full"):
            self.stage("one")
        with patch.object(os, "splice", side_effect=KeyboardInterrupt), self.assertRaises(KeyboardInterrupt):
            self.stage("one")
        result = {"status":"passed", "failures":[], "actions":[self.stage("one")]}
        for name in ("one", "../bad"):
            with self.assertRaisesRegex(BenchError, "batch"):
                self.stage(name)
        path = self.root/"vela-desktop-one-00.png"
        path.write_bytes(b"existing")
        self.session.finish(result)
        self.assertEqual(path.read_bytes(), b"existing")
        self.assertEqual(result["status"], "failed")

    def test_no_client_supplied_file_references_or_inline_png(self):
        for key in ("image_sha256", "image_file", "png_base64"):
            rows = self.frames()
            rows[0][key] = "unexpected"
            with self.subTest(key=key), self.assertRaises(BenchError):
                desktop_base.validate_frames(rows, "vela", self.profile, self.root, "one", staged=True)
        for width, height in ((True, 1), (8193, 1), (0, 1), (8192, 8192)):
            with self.assertRaises(BenchError):
                desktop_spool.frame_size(width, height)
        with patch("vela_bench.pixels.shutil.disk_usage", return_value=SimpleNamespace(free=1)), self.assertRaisesRegex(BenchError, "space"):
            desktop_spool.require_session_space(self.root, self.profile, "motion")

    def test_worker_execs_only_the_measured_adapter_for_a_whole_action(self):
        layout = Layout(self.root)
        helper = layout.helper.parent/"vela-bench-desktop"
        for target in ("plasma", "vela"):
            with patch.object(os, "execv", side_effect=SystemExit) as execute, self.assertRaises(SystemExit):
                capture_worker(target, "DP-1", layout, raw=True)
            execute.assert_called_once_with(helper, [str(helper), "--capture-raw", "DP-1", measured(target).capture])
            with self.assertRaises(BenchError):
                capture_worker(target, "DP-1", layout, count=1, raw=True)

    def test_native_loader_rejects_build_paths_when_privileged(self):
        with patch("os.geteuid", return_value=0), patch("ctypes.CDLL") as dlopen, self.assertRaises(BenchError):
            native_pixels.load(self.root/"libvela-bench-pixels.so")
        dlopen.assert_not_called()
