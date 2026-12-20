#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""CPU regressions for the bit-for-bit test's independent client rectangle."""

import contextlib
import importlib.util
import io
from pathlib import Path
import unittest


script = Path(__file__).resolve().parents[1] / "sharpness-check.py"
spec = importlib.util.spec_from_file_location("sharpness", script)
sharpness = importlib.util.module_from_spec(spec)
spec.loader.exec_module(sharpness)

OPENED = "vela-pattern: 401x301 logical, scale 180/120, buffer 602x452\n"
TILED = "vela-pattern: 63x63 logical, scale 180/120, buffer 95x95\n"
SPILL = "vela-pattern: 42x42 logical, scale 270/120, buffer 95x95\n"


class ClientBufferTests(unittest.TestCase):
    def test_last_draw_after_scale_resize_and_restore(self):
        log = "vela-pattern: 401x301 logical, scale 120/120, buffer 401x301\n" + OPENED
        self.assertEqual(sharpness.client_buffer(log, 1.5), (401, 301, 180, 602, 452))
        self.assertEqual(sharpness.client_buffer(log + TILED, 1.5), (63, 63, 180, 95, 95))
        self.assertEqual(sharpness.client_buffer(log + TILED + OPENED, 1.5), (401, 301, 180, 602, 452))

    def test_missing_stale_or_inconsistent_receipt(self):
        for log in ("", OPENED + "vela-pattern: 401x", OPENED.replace("602", "601"),
                    OPENED.replace("180", "210")):
            with self.subTest(log=log), self.assertRaises(ValueError):
                sharpness.client_buffer(log, 1.5)

    def test_reject_stale_state_and_unintended_spill(self):
        opened = sharpness.client_buffer(OPENED, 1.5)
        tiled = sharpness.client_buffer(TILED, 1.5)
        with self.assertRaises(ValueError):
            sharpness.visible_box("opened", opened, (1920, 1080), (-1, 0))
        with self.assertRaises(ValueError):
            sharpness.visible_box("restored", tiled, (188, 94), (0, 0))
        with self.assertRaises(ValueError):
            sharpness.visible_box("maximized", tiled, (188, 94), (0, 0))
        with self.assertRaises(ValueError):
            sharpness.visible_box("snapped right", tiled, (188, 94), (-1, 0))
        with self.assertRaises(ValueError):
            sharpness.visible_box("snapped left", tiled, (186, 94), (-2, 0))

    def test_175_percent_halves_cover_full_buffers(self):
        output = (1920, 1080)
        left = sharpness.client_buffer("vela-pattern: 549x617 logical, scale 210/120, buffer 961x1080", 1.75)
        right = sharpness.client_buffer("vela-pattern: 548x617 logical, scale 210/120, buffer 959x1080", 1.75)
        self.assertEqual(sharpness.visible_box("snapped left", left, output, (0, 0)), (0, 0, 961, 1080, 0))
        self.assertEqual(sharpness.visible_box("snapped right", right, output, (961, 0)), (961, 0, 1920, 1080, 0))
        # The previous layout hid a column of each 961-pixel buffer.
        with self.assertRaises(ValueError):
            sharpness.visible_box("snapped left", left, output, (-1, 0))
        with self.assertRaises(ValueError):
            sharpness.visible_box("snapped right", left, output, (960, 0))
        with self.assertRaises(ValueError):
            sharpness.visible_box("snapped right", left, output, (961, 0))

    def test_keep_existing_exact_and_small_splits(self):
        self.assertEqual(sharpness.tile_divider(1920, 120), 960)
        self.assertEqual(sharpness.tile_divider(1921, 120), 961)
        self.assertEqual(sharpness.tile_divider(8, 180), 4)
        self.assertEqual(sharpness.tile_divider(12, 210), 6)
        self.assertEqual(sharpness.tile_divider(20, 180), 11)

    def test_only_outer_edges_may_spill(self):
        # At 225% the proposed 95 + 93 split only fits the left tile.
        tiled = sharpness.client_buffer(SPILL, 2.25)
        self.assertEqual(sharpness.visible_box("snapped left", tiled, (188, 94), (-1, 0)), (0, 0, 94, 94, 0))
        self.assertEqual(sharpness.visible_box("snapped right", tiled, (188, 94), (94, 0)), (94, 0, 188, 94, 0))
        self.assertEqual(sharpness.visible_box("maximized", tiled, (94, 94), (0, 0)), (0, 0, 94, 94, 0))


@unittest.skipUnless(importlib.util.find_spec("numpy"), "sharpness pixel checks need NumPy")
class PixelTests(unittest.TestCase):
    @staticmethod
    def pattern(width, height):
        import numpy as np

        y, x = np.indices((height, width))
        return np.stack((x % 256, y % 256, 16 * (x // 256) + y // 256), axis=-1).astype(np.uint8)

    def check(self, image, state, log, expected, output, scale=1.5):
        with contextlib.redirect_stdout(io.StringIO()):
            actual = sharpness.compare(image, state, sharpness.client_buffer(log, scale), output)
        self.assertEqual(actual, expected)

    def test_truncated_capture_is_not_an_allowed_spill(self):
        # At 200%, 188x94 is also the smallest buffer covering 187x93.
        # Use the requested output size even when an entire edge is missing.
        image = self.pattern(188, 94)
        log = "vela-pattern: 94x47 logical, scale 240/120, buffer 188x94"
        self.check(image, "maximized", log, 0, (188, 94), scale=2)
        for cropped in (image[:-1], image[:, :-1], image[:-1, :-1]):
            with self.subTest(shape=cropped.shape), self.assertRaisesRegex(ValueError, "188x94 capture"):
                self.check(cropped, "maximized", log, 0, (188, 94), scale=2)

    def test_clipped_full_rows_and_columns_do_not_shrink_the_box(self):
        import numpy as np

        image = np.zeros((480, 640, 3), dtype=np.uint8)
        client = image[10:462, 15:617]
        client[:] = self.pattern(602, 452)
        client[:13, :13] = 0  # rounded corner
        self.check(image, "opened", OPENED, 0, (640, 480))
        client[:, -1] = 0
        self.check(image, "opened", OPENED, 426, (640, 480))
        client[-1] = 0
        self.check(image, "restored", OPENED, 1002, (640, 480))
        client[0] = 0
        client[:, 0] = 0
        self.check(image, "opened", OPENED, 2004, (640, 480))

    def test_adjusted_tiles_check_both_corners_and_the_shared_edge(self):
        import numpy as np

        right = "vela-pattern: 62x63 logical, scale 180/120, buffer 93x95\n"
        for state, log, x0, x1, seam in (("snapped left", TILED, 0, 95, 94), ("snapped right", right, 95, 188, 95)):
            with self.subTest(state=state):
                image = np.zeros((95, 188, 3), dtype=np.uint8)
                image[:, x0:x1] = self.pattern(x1 - x0, 95)
                self.check(image, state, log, 0, (188, 95))
                image[0, x0] = image[-1, x1 - 1] = 255
                self.check(image, state, log, 2, (188, 95))
                image[:, seam] = 255
                self.check(image, state, log, 96, (188, 95))

    def test_tiled_checks_every_visible_pixel_including_corners(self):
        import numpy as np

        image = np.zeros((94, 188, 3), dtype=np.uint8)
        image[:, :94] = self.pattern(95, 95)[:-1, 1:]
        self.check(image, "snapped left", SPILL, 0, (188, 94), 2.25)
        image[0, 0] = 0
        self.check(image, "snapped left", SPILL, 1, (188, 94), 2.25)
        image[:, 93] = 0
        self.check(image, "snapped left", SPILL, 95, (188, 94), 2.25)


if __name__ == "__main__":
    unittest.main()
