# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Unit tests for bounded PNG decoding and desktop marker extraction."""

from pathlib import Path
import random
import struct
import tempfile
import unittest
import zlib

from vela_bench import BenchError
from vela_bench.desktop_pixels import evidence
from vela_bench.pixels import PNGRowCache, png_rgb


def _chunk(kind, data):
    return struct.pack("!I", len(data)) + kind + data + struct.pack("!I", zlib.crc32(kind + data) & 0xFFFFFFFF)


def _encode_png(width, height, raw_rows, *, color=2, depth=8, filter_mode=0, extra_chunks=(), corrupt_zlib=False):
    ihdr = struct.pack("!IIBBBBB", width, height, depth, color, 0, 0, 0)
    channels = 3 if color == 2 else 4
    stride = width * channels
    filtered = bytearray()
    previous = bytearray(stride)
    for y in range(height):
        row = raw_rows[y]
        filtered.append(filter_mode)
        for x in range(stride):
            left = row[x - channels] if x >= channels else 0
            up = previous[x]
            corner = previous[x - channels] if x >= channels else 0
            if filter_mode == 0:
                pred = 0
            elif filter_mode == 1:
                pred = left
            elif filter_mode == 2:
                pred = up
            elif filter_mode == 3:
                pred = (left + up) // 2
            else:
                p = left + up - corner
                pa, pb, pc = abs(p - left), abs(p - up), abs(p - corner)
                pred = left if pa <= pb and pa <= pc else (up if pb <= pc else corner)
            filtered.append((row[x] - pred) & 255)
        previous = row
    compressed = b"not-valid-zlib" if corrupt_zlib else zlib.compress(bytes(filtered))
    return (b"\x89PNG\r\n\x1a\n"
            + _chunk(b"IHDR", ihdr)
            + b"".join(extra_chunks)
            + _chunk(b"IDAT", compressed)
            + _chunk(b"IEND", b""))


class PixelsDecoder(unittest.TestCase):
    def test_cached_png_segments_keep_all_predictor_inputs_and_alpha(self):
        rng = random.Random(42)
        cache = PNGRowCache()
        width = 519  # Two full cache segments and one short tail.
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "image.png"
            for color, channels in ((2, 3), (6, 4)):
                for mode in range(5):
                    base = rng.randbytes(width * channels)
                    for shift in (0, 1, 0):
                        # Exercise the previous pixel at a segment boundary,
                        # zero residuals and identical residuals on new rows.
                        row = bytearray(base)
                        row[255*channels] ^= shift
                        rows = [row, row, bytearray([42+shift] * len(row)), rng.randbytes(len(row)), base]
                        expected = bytes(value for line in rows for i,value in enumerate(line) if i % channels < 3)
                        data = _encode_png(width, len(rows), rows, color=color, filter_mode=mode)
                        path.write_bytes(data)
                        with self.subTest(color=color, mode=mode, shift=shift):
                            self.assertEqual(png_rgb(path)[2], expected)
                            self.assertEqual(png_rgb(path, raw=data, row_cache=cache)[2], expected)
            self.assertGreater(cache.decode.cache_info().hits, 0)
            # A matching payload never bypasses the container or CRC checks.
            with self.assertRaisesRegex(BenchError, 'CRC'):
                png_rgb(path, raw=data[:-1]+bytes([data[-1]^1]), row_cache=cache)

    def test_zero_paeth_residuals_can_still_depend_on_the_left_pixel(self):
        cache = PNGRowCache()
        for channels in (3, 4):
            above = bytes(channels * 512)
            for value in (255, 0, 128):
                row = bytes([value] * len(above))
                residual = row[:channels] + bytes(len(row)-channels)
                self.assertEqual(cache.row(4, channels, residual, bytes(channels)+above), row)
                self.assertEqual(cache.row(2, channels, above, bytes(channels)+row), row)

    def test_decodes_all_five_png_filter_modes_for_rgb_and_rgba(self):
        width, height = 7, 5
        rgb_rows = [bytearray(((x * 37 + y * 53 + c * 19) & 255) for x in range(width) for c in range(3))
                    for y in range(height)]
        expected_rgb = b"".join(rgb_rows)
        rgba_rows = [bytearray(val for x in range(width) for val in (*rgb_rows[y][x * 3:x * 3 + 3], 255))
                     for y in range(height)]
        with tempfile.TemporaryDirectory() as temporary:
            for color, rows in ((2, rgb_rows), (6, rgba_rows)):
                for mode in range(5):
                    with self.subTest(color=color, mode=mode):
                        path = Path(temporary) / f"img-{color}-{mode}.png"
                        path.write_bytes(_encode_png(width, height, rows, color=color, filter_mode=mode))
                        w, h, decoded = png_rgb(path)
                        self.assertEqual((w, h), (width, height))
                        self.assertEqual(bytes(decoded), expected_rgb)

    def test_corrupt_zlib_and_invalid_png_structures_raise_bench_error(self):
        row = [bytearray([10, 20, 30, 40, 50, 60])]
        with tempfile.TemporaryDirectory() as temporary:
            cases = {
                "corrupt-zlib": _encode_png(2, 1, row, corrupt_zlib=True),
                "16bit": _encode_png(2, 1, [bytearray(12)], depth=16),
                "bad-crc": _encode_png(2, 1, row)[:-1] + b"\xff",
                "trailing": _encode_png(2, 1, row) + b"extra",
                "critical-chunk": _encode_png(2, 1, row, extra_chunks=(_chunk(b"PLTE", b"\x00\x00\x00"),)),
            }
            for name, data in cases.items():
                with self.subTest(case=name):
                    path = Path(temporary) / f"{name}.png"
                    path.write_bytes(data)
                    with self.assertRaises(BenchError):
                        png_rgb(path)

    def test_desktop_pixels_extracts_32bit_frame_marker(self):
        width, height = 640, 64
        frame_id = 0x1234ABCD
        rows = []
        for y in range(height):
            row = bytearray(width * 3)
            for x in range(width):
                r, g, b = 32, 40, 48
                if 16 <= y < 48:
                    if 16 <= x < 32:
                        r, g, b = 208, 32, 208
                    elif 32 <= x < 48:
                        r, g, b = 32, 208, 32
                    elif 48 <= x < 592:
                        if (frame_id >> ((x - 48) // 17)) & 1:
                            r, g, b = 255, 255, 255
                    elif 592 <= x < 608:
                        r, g, b = 32, 64, 224
                    elif 608 <= x < 624:
                        r, g, b = 224, 128, 32
                row[x * 3:x * 3 + 3] = bytes((r, g, b))
            rows.append(row)
        with tempfile.TemporaryDirectory() as temporary:
            path = Path(temporary) / "marker.png"
            path.write_bytes(_encode_png(width, height, rows, filter_mode=4))
            result = evidence(path)
        self.assertEqual((result["width"], result["height"]), (width, height))
        self.assertEqual(result["markers"], [{"x": 16, "y": 16, "frame": frame_id, "marker": "vela-frame-id-v2"}])


if __name__ == "__main__":
    unittest.main()
