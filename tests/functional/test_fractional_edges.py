# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""A floating window's clip must keep the entire 1:1 image (§3.4, §8.1)."""

import math
import unittest

from harness import Session
from test_decorations import BAR
from test_output_rotation import pattern_rows


class FractionalEdges(unittest.TestCase):
    def test_floating_buffer_and_bar_share_the_right_edge(self):
        # A centered 401x301 at 150% starts at (439, 209). Its buffer is
        # 602x452, but rounding both ends gives a 601x451 clip (#413).
        for scale in (1.25, 1.5, 1.75):
            with self.subTest(scale=scale), Session(scale=scale, size="1920x1080@60") as vela:
                vela.input("move", 0, 300)
                for decorated in (False, True):
                    with self.subTest(decorated=decorated):
                        self.check_buffer(vela, scale, decorated)

    def check_buffer(self, vela, scale, decorated):
        def pixels(value):
            return math.floor(value * scale + 0.5)

        log = vela.next_client_log()
        window = vela.open_focused(401, 301, decorated=decorated)
        try:
            width, height = pixels(401), pixels(301)
            vela.wait_for_client_log(log, lambda s: f"buffer {width}x{height}" in s, "scaled client buffer")
            x, y, _, _ = vela.wait_still(window)
            left, top = pixels(x), pixels(y + (BAR if decorated else 0))
            image = vela.pixels()
            corner = pixels(8) + 1
            for row, expected in enumerate(pattern_rows(width, height)):
                margin = corner if row < corner or row >= height - corner else 0
                start, end = 3 * margin, 3 * (width - margin)
                actual = image.rows[top + row][3 * left + start:3 * left + end]
                self.assertTrue(actual == expected[start:end], f"client pixels differ on row {row}")
            if decorated:
                middle = top - pixels(BAR // 2)
                self.assertNotEqual(image.at(left + width - 1, middle), (0, 0, 0))
                self.assertEqual(image.at(left + width, middle), (0, 0, 0))
        finally:
            vela.close_window(window)
