# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Compare Settings' own text after live scale changes with a fresh window."""

from collections import Counter
import math
import os
import unittest

import harness
from harness import BUILD, Image, PrivateBus, Session, TIME_SCALE


SETTINGS = os.path.join(BUILD, "settings", "vela-settings")
SCALES = (1, 1.25, 1.5, 1.75, 2)


@unittest.skipUnless(os.path.exists(SETTINGS), "Settings not built (VELA_BUILD_SHELL=OFF)")
class SettingsText(unittest.TestCase):
    def setUp(self):
        bus = self.enterContext(PrivateBus())
        self.vela = self.enterContext(Session(size="2560x1600@120", env={"DBUS_SESSION_BUS_ADDRESS": bus.address}))
        self.vela.input("move", 20, 20)  # Keep hover out of the samples.

    def set_scale(self, scale):
        self.vela.randr("--output", "HEADLESS-1", "--scale", scale)
        self.vela.wait_for(lambda s: s.output["scale"] == scale, what=f"output scale {scale}")

    def labels(self, w, scale):
        # Inside the first four navigation rows, excluding the icons,
        # account and title bar. Round the window origin as Vela does,
        # then add the same local offset wherever the window opened.
        x = math.floor(w["x"] * scale + 0.5) + round(48 * scale)
        y = math.floor(w["y"] * scale + 0.5) + round(178 * scale)
        path = os.path.join(self.vela.directory, "labels.png")
        self.vela.screenshot(path, region=(x, y, round(200 * scale), round(144 * scale)))
        return Image.read(path).rows

    def reference(self, window, scale):
        previous = None

        def ready(state):
            nonlocal previous
            rows = self.labels(state.window(window), scale)
            stable = rows == previous
            previous = rows
            # A blank or not-yet-painted reference must never pass. Look
            # for ink against the background in each row of the list.
            height = len(rows) // 4
            return stable and all(
                sum(max(line[1::3]) - min(line[1::3]) > 80 for line in rows[y:y + height]) >= 5
                for y in range(0, len(rows), height))

        self.vela.wait_for(ready, what=f"four stable Settings labels at {scale}")
        return previous

    def check_labels(self, window, scale, expected, frame):
        differences = Counter()

        def matches(state):
            nonlocal differences
            w = state.window(window)
            self.assertEqual((w["x"], w["y"], w["w"], w["h"]), frame, "Settings moved or resized")
            rows = self.labels(w, scale)
            differences = Counter(abs(a - b) for row, ref in zip(rows, expected, strict=True) if row != ref
                                  for a, b in zip(row, ref, strict=True) if a != b)
            return max(differences, default=0) <= 1

        # A scale change can briefly show the previous buffer stretched.
        # Allow one level of rounding per RGB channel.
        try:
            self.vela.wait_for(matches, what=f"Settings text matching a fresh window at {scale}")
        except harness.TimeoutError as error:
            self.fail(f"{error}\nSettings frame {frame} at {scale}, maximum RGB difference "
                      f"{max(differences, default=0)}/255, channel counts by difference: {dict(differences)}")

    def test_labels_survive_live_scale_changes(self):
        # Randomized Qt hashing can change glyph rasterization across
        # processes, even for two fresh windows at the same scale.
        env = dict(self.vela.client_env, QT_QPA_PLATFORM="wayland", QT_WAYLAND_RECONNECT="0", QT_HASH_SEED="0")
        references = {}
        sizes = set()
        for scale in SCALES:
            self.set_scale(scale)
            window = self.vela.open_window(command=[SETTINGS], env=env, timeout=15)
            references[scale] = self.reference(window, scale)
            w = self.vela.state().window(window)
            sizes.add((w["w"], w["h"]))
            if scale != SCALES[-1]:
                # Settings is single-instance. Wait for the process to
                # exit before trying to start it at the next scale.
                self.vela.close_window(window)
                self.vela.clients[-1].wait(timeout=5 * TIME_SCALE)

        # Start with the window centered at 200% so it fits at every
        # scale. A window centered at 100% gets moved and resized at 200%,
        # which can change the pixels and trigger an unrelated redraw.
        self.assertEqual(len(sizes), 1, f"Settings reference sizes differ: {sizes}")
        frame = (w["x"], w["y"], w["w"], w["h"])
        for scale in (*SCALES, 1):
            with self.subTest(scale=scale):
                self.set_scale(scale)
                self.check_labels(window, scale, references[scale], frame)
