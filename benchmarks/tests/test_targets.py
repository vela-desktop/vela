# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Every measured desktop needs complete routes and never borrows another's."""

from pathlib import Path
import re
import unittest

from vela_bench import BenchError, conditions, desktop, desktop_base, discovery, idle, interactions, model
from vela_bench.host import Layout
from vela_bench.targets import (DESKTOPS, EXT_IMAGE_COPY, KSCREEN, KWIN_SCREENSHOT, MEASURED, TARGETS, WLR_RANDR,
                                measured)

ROOT = Path(__file__).resolve().parents[2]


class Targets(unittest.TestCase):
    def test_planning_order_and_measured_desktops(self):
        # Campaign schedules rotate this order, so it is part of the method.
        self.assertEqual(TARGETS, ("vela", "plasma", "gnome"))
        self.assertEqual(MEASURED, ("vela", "plasma"))
        self.assertEqual(model.TARGETS, TARGETS)
        self.assertEqual(tuple(discovery.SESSION_FILES), TARGETS)

    def test_routes_match_the_archived_methods(self):
        routes = {name: (measured(name).capture, measured(name).display, measured(name).idle) for name in MEASURED}
        self.assertEqual(routes, {"vela": (EXT_IMAGE_COPY, WLR_RANDR, "vela-caffeine"),
                                  "plasma": (KWIN_SCREENSHOT, KSCREEN, "freedesktop-screensaver")})
        self.assertEqual({name: [interactions.command(name, operation) for operation in ("maximize", "restore")]
                          for name in MEASURED},
                         {"vela": ["maximize", "restore"], "plasma": ["maximize-toggle"] * 2})

    def test_native_helpers_implement_every_declared_command(self):
        source = (ROOT / "tools/vela-bench-input.c").read_text()
        adapter = (ROOT / "tools/vela-bench-desktop.cpp").read_text()
        for name in MEASURED:
            route = measured(name)
            for command in (route.maximize, route.restore, route.window_menu, route.workspace_out,
                            route.workspace_back):
                with self.subTest(target=name, command=command):
                    self.assertIn(command, desktop.INPUT_COMMANDS)
                    self.assertIn(f'"{command}\\n"', source)
            with self.subTest(target=name):
                self.assertIn(f'"{route.idle}"', adapter)
                self.assertIn(name, idle.BACKENDS)
                self.assertIn(f"--workspace {name} state", adapter)

    def test_discovered_desktop_without_adapter_never_uses_plasma_routes(self):
        self.assertIsNone(DESKTOPS["gnome"].adapter)
        frame = {"event": "capture", "index": 0, "backend": KWIN_SCREENSHOT, "width": 640, "height": 360}
        profile = {"mode": {"width": 640, "height": 360}}
        for target in ("gnome", "unknown", None):
            for operation in (
                lambda: measured(target),
                lambda: conditions.display_command(Layout(), target),
                lambda: conditions.normalized_outputs('{"backend":"libkscreen-wayland-v1","outputs":[]}', target),
                lambda: desktop_base.validate_frames([frame], target, profile, Path("/nonexistent"), "x", partial=True),
            ):
                with self.subTest(target=target), self.assertRaisesRegex(
                        BenchError, re.escape(f"No qualified measurement adapter for target: {target}")):
                    operation()


if __name__ == "__main__":
    unittest.main()
