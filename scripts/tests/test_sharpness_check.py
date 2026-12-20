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

    def test_only_outer_edges_may_spill(self):
        tiled = sharpness.client_buffer(TILED, 1.5)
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

    def check(self, image, state, log, expected):
        with contextlib.redirect_stdout(io.StringIO()):
            actual = sharpness.compare(image, state, sharpness.client_buffer(log, 1.5))
        self.assertEqual(actual, expected)

    def test_clipped_full_rows_and_columns_do_not_shrink_the_box(self):
        import numpy as np

        image = np.zeros((480, 640, 3), dtype=np.uint8)
        client = image[10:462, 15:617]
        client[:] = self.pattern(602, 452)
        client[:13, :13] = 0  # rounded corner
        self.check(image, "opened", OPENED, 0)
        client[:, -1] = 0
        self.check(image, "opened", OPENED, 426)
        client[-1] = 0
        self.check(image, "restored", OPENED, 1002)
        client[0] = 0
        client[:, 0] = 0
        self.check(image, "opened", OPENED, 2004)

    def test_tiled_checks_every_visible_pixel_including_corners(self):
        import numpy as np

        image = np.zeros((94, 188, 3), dtype=np.uint8)
        image[:, :94] = self.pattern(95, 95)[:-1, 1:]
        self.check(image, "snapped left", TILED, 0)
        image[0, 0] = 0
        self.check(image, "snapped left", TILED, 1)
        image[:, 93] = 0
        self.check(image, "snapped left", TILED, 95)


if __name__ == "__main__":
    unittest.main()
