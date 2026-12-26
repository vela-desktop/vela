#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Exercise the actual CMake target against the independent source-only pixel oracles."""
import ctypes
from pathlib import Path
import random
import sys
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from desktop_analyze_parity import HEIGHT, PEER, WIDTH, Picture, narrow_decoy  # noqa: E402
from test_corpus import image  # noqa: E402
from test_pixels import _encode_png  # noqa: E402
from vela_bench import BenchError, corpus, desktop_pixels, native_pixels, pixels  # noqa: E402


class NativeParity(unittest.TestCase):
    def compare(self, operation, *args, **kwargs):
        with patch.object(native_pixels, "_library", None):
            reference = operation(*args, **kwargs)
        self.assertEqual(operation(*args, **kwargs), reference)

    def test_installed_loader(self):
        from vela_bench.host import Layout
        with patch.object(native_pixels, "_library", None), patch.object(native_pixels, "load") as load:
            layout = Layout()
            record = {"files": {str(native_pixels._INSTALLED): "a" * 64}}
            native_pixels.activate_installed(layout, record)
            load.assert_not_called()
            with patch.object(native_pixels, "__file__", str(layout.helper.parent / "vela_bench/native_pixels.py")):
                native_pixels.activate_installed(layout, {"files": {}})
                native_pixels.activate_installed(Layout(Path("/tmp")), record)
                load.assert_not_called()
                native_pixels.activate_installed(layout, record)
                load.assert_called_once_with(native_pixels._INSTALLED)
        with patch.object(native_pixels.os, "geteuid", return_value=0), patch.object(ctypes, "CDLL") as open_library:
            for path in (Path("libvela-bench-pixels.so"), Path("/tmp/libvela-bench-pixels.so")):
                with self.assertRaises(BenchError):
                    native_pixels.load(path)
            with patch("vela_bench.host.trusted", side_effect=BenchError("Untrusted")):
                with self.assertRaisesRegex(BenchError, "Untrusted"):
                    native_pixels.load(native_pixels._INSTALLED)
            open_library.assert_not_called()

    def test_rgb_rgba_filters(self):
        rng = random.Random(12)
        for width in (1, 17, 519):
            for channels, color in ((3, 2), (4, 6)):
                rows = [rng.randbytes(width * channels) for _ in range(7)]
                rows[3] = rows[2]
                for mode in range(5):
                    raw = _encode_png(width, len(rows), rows, color=color, filter_mode=mode)
                    self.compare(pixels.png_rgb, None, raw=raw, row_cache=pixels.PNGRowCache())
                    with patch.object(pixels, "_unfilter", side_effect=AssertionError):
                        decoded = pixels.png_rgb(None, raw=raw)[2]
                    expected = bytes(c for row in rows for i, c in enumerate(row) if i % channels < 3)
                    self.assertEqual(decoded, expected)

    def test_new_desktop_encoding_preserves_exact_rgb_and_crop_encoding(self):
        flat = bytes((40, 100, 160)) * 256
        gradient = bytes(range(256)) * 3
        data = flat + flat + gradient + flat
        rows = native_pixels.filter_rows(data, 256, 4)
        self.assertEqual(list(rows[::769]), [0, 2, 1, 0])
        encoded = pixels.desktop_png(256, 4, data)
        original = pixels.png_bytes(256, 4, data)
        self.assertNotEqual(encoded, original)
        self.assertEqual(pixels.png_rgb(None, raw=encoded), (256, 4, data))
        with patch.object(native_pixels, "_library", None):
            self.assertEqual(pixels.png_rgb(None, raw=encoded), (256, 4, data))
            self.assertEqual(pixels.desktop_png(256, 4, data), original)
        with self.assertRaises(BenchError):
            pixels.desktop_png(256, 4, data[:-1])

    def test_bad_filter_geometry_and_crc_fail_closed(self):
        png = _encode_png(1, 1, [b"abc"], filter_mode=5)
        with self.assertRaisesRegex(BenchError, "filter"):
            pixels.png_rgb(None, raw=png)
        with patch.object(native_pixels, "decode", side_effect=AssertionError):
            with self.assertRaisesRegex(BenchError, "CRC"):
                pixels.png_rgb(None, raw=png[:-1] + bytes([png[-1] ^ 1]))
        for width, height in ((0, 1), (-1, 1), (8193, 2), (8192, 8192), (2**32 + 1, 1)):
            with self.assertRaises(BenchError):
                native_pixels.desktop(b"abc", width, height)
        for rgb in (b"", b"ab", b"abcd"):
            with self.assertRaises(BenchError):
                native_pixels.desktop(rgb, 1, 1)
        with self.assertRaises(BenchError):
            native_pixels.decode(b"\x00ab", 1, 1, 3)
        with self.assertRaises(BenchError):
            native_pixels.decode(b"\x00abc", 1, 1, 5)

    def test_desktop_v2_and_legacy(self):
        ambiguous = Picture().scene(0, 0, 640, 360)
        ambiguous.fill(1400, 800, 16, 16, (200, 80, 120))
        for picture in (
            Picture().scene(8, 8, 640, 360, drift=(20, -20, 20)).scene(1200, 560, 400, 340, PEER),
            Picture().scene(120, 10, 640, 360, 0xFFFFFFFF),
            Picture().scene(0, 0, 640, 360).scene(720, 420, 640, 360),
            Picture().scene(200, 200, 400, 200, grip_drift=(21, 0, 0)),
            narrow_decoy(), ambiguous,
        ):
            raw = pixels.png_bytes(WIDTH, HEIGHT, picture.rgb)
            self.compare(desktop_pixels.evidence, None, raw=raw)
        # Legacy archives must stay on the original marker detector.
        with patch.object(native_pixels, "desktop", side_effect=AssertionError):
            self.compare(desktop_pixels.evidence, None, raw=raw, detector=desktop_pixels.LEGACY_DETECTOR)

    def test_marker_limit_and_border(self):
        picture = Picture().scene(0, 0, 400, 200)
        marker = b"".join(picture.rgb[(WIDTH * y + 16) * 3:(WIDTH * y + 336) * 3] for y in range(16, 48))
        rgb = (marker + bytes(320 * 3)) * 16
        raw = pixels.png_bytes(320, 16 * 33, rgb)
        self.compare(desktop_pixels.evidence, None, raw=raw)
        self.assertEqual(len(native_pixels.desktop(rgb, 320, 16 * 33)["markers"]), 16)
        with self.assertRaisesRegex(BenchError, "Ambiguous"):
            native_pixels.desktop(rgb + marker, 320, 16 * 33 + 32)

    def test_corpus_alignment_and_bound(self):
        for case in corpus.CASES:
            width, _, rgb = image(case, scale=1.5)
            self.compare(corpus.markers, rgb, width, case)
        self.assertEqual(native_pixels.color_points(b"zababazzz", 3, b"aba"), {1})
        self.assertEqual(len(native_pixels.color_points(bytes(3 * 65536), 256, bytes(3))), 65536)
        with self.assertRaisesRegex(BenchError, "bounded area"):
            native_pixels.color_points(bytes(3 * 257 * 256), 257, bytes(3))

    def test_coordinate_votes_edges_and_clipping(self):
        # A tie must favor the first sample in raster order.
        self.compare(pixels._pattern_origin, bytes(15), 5, 1, 2, 1)
        for ox, oy in ((-2, -1), (0, 0), (1, 2), (12, 0)):
            w, h, bw, bh = 273, 273, 263, 271
            rgb = bytearray(b"\xff" * (w * h * 3))
            for y in range(max(-oy, 0), min(h - oy, bh)):
                for x in range(max(-ox, 0), min(w - ox, bw)):
                    at = ((oy + y) * w + ox + x) * 3
                    rgb[at:at+3] = bytes((x & 255, y & 255, (x >> 8) * 16 + (y >> 8)))
            rgb[len(rgb)//2] ^= 1
            self.compare(pixels._pattern_origin, rgb, w, h, bw, bh)
            self.compare(pixels._compare_pattern, rgb, w, h, bw, bh, ox, oy, 12)
        with self.assertRaisesRegex(BenchError, "No complete"):
            native_pixels.pattern_origin(b"\xff" * 3, 1, 1, 1, 1)


if __name__ == "__main__":
    # CTest provides the absolute target path even in root-owned CI containers.
    # This never relaxes the installed launcher's library selection rules.
    library = Path(sys.argv.pop(1))
    if not library.is_absolute():
        raise ValueError("Expected the absolute CMake target path")
    native_pixels._library = native_pixels._bind(ctypes.CDLL(str(library)))
    unittest.main()
