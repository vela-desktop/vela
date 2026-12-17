# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Compare Settings' own text after live scale changes with a fresh window."""

import math
import os
import unittest

import harness
from harness import BUILD, Image, PrivateBus, Session, TIME_SCALE


SETTINGS = os.path.join(BUILD, "settings", "vela-settings")
SCALES = (1.25, 1.5, 1.75, 2, 1)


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

    def check_labels(self, window, scale, expected):
        difference = None

        def matches(state):
            nonlocal difference
            rows = self.labels(state.window(window), scale)
            difference = max((abs(a - b) for row, ref in zip(rows, expected, strict=True) if row != ref
                              for a, b in zip(row, ref, strict=True)), default=0)
            return difference <= 1

        # A scale change can briefly show the previous buffer stretched.
        # Allow one level per RGB channel for rounding in the glyph shader.
        try:
            self.vela.wait_for(matches, what=f"Settings text matching a fresh window at {scale}")
        except harness.TimeoutError as error:
            self.fail(f"{error}\nLast maximum channel difference at {scale}: {difference}/255")

    def test_labels_survive_live_scale_changes(self):
        env = dict(self.vela.client_env, QT_QPA_PLATFORM="wayland", QT_WAYLAND_RECONNECT="0")
        references = {}
        for scale in SCALES:
            self.set_scale(scale)
            window = self.vela.open_window(command=[SETTINGS], env=env, timeout=15)
            references[scale] = self.reference(window, scale)
            if scale != 1:
                # Settings is single-instance. Wait for the process to
                # exit before trying to start it at the next scale.
                self.vela.close_window(window)
                self.vela.clients[-1].wait(timeout=5 * TIME_SCALE)

        # Keep the 100% window open through the full round trip.
        for scale in SCALES:
            with self.subTest(scale=scale):
                self.set_scale(scale)
                self.check_labels(window, scale, references[scale])

    def test_measure_label_variation(self):
        """Separate fresh-process variation from changes in frame size at 200%."""
        env = dict(self.vela.client_env, QT_QPA_PLATFORM="wayland", QT_WAYLAND_RECONNECT="0")

        def launch(scale):
            self.set_scale(scale)
            return self.vela.open_window(command=[SETTINGS], env=env, timeout=15)

        def close(window):
            self.vela.close_window(window)
            self.vela.clients[-1].wait(timeout=5 * TIME_SCALE)

        def sample(window):
            self.vela.wait_still(window)
            rows = self.reference(window, 2)
            w = self.vela.state().window(window)
            return (w["x"], w["y"], w["w"], w["h"]), rows

        def measure(case, first, second):
            geometry, expected = first
            actual, rows = second
            delta = [(max(abs(row[i + c] - ref[i + c]) for c in range(3)), i // 3, y,
                      tuple(ref[i:i + 3]), tuple(row[i:i + 3]))
                     for y, (row, ref) in enumerate(zip(rows, expected, strict=True)) if row != ref
                     for i in range(0, len(row), 3) if row[i:i + 3] != ref[i:i + 3]]
            print(f"Text probe {case} {geometry} -> {actual}: {len(delta)} changed pixels, "
                  f"{sum(d[0] > 1 for d in delta)} above one, worst (delta, x, y, RGB before and after) "
                  f"{sorted(delta, reverse=True)[:3]}", flush=True)

        for seed in ("random", "fixed"):
            if seed == "fixed":
                env["QT_HASH_SEED"] = "0"
            window = launch(2)
            fresh = sample(window)
            close(window)
            for _ in range(5):
                window = launch(2)
                current = sample(window)
                measure(f"{seed} fresh", fresh, current)
                for scale in (1, 1.25, 1.5, 1.75, 2):
                    self.set_scale(scale)
                    self.reference(window, scale)
                live = sample(window)
                measure(f"{seed} stationary", current, live)
                close(window)
                window = launch(1)
                for scale in (1.25, 1.5, 1.75, 2):
                    self.set_scale(scale)
                    self.reference(window, scale)
                resized = sample(window)
                measure(f"{seed} resized", fresh, resized)
                close(window)
