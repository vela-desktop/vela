# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Synthetic kernel counters and thermal zones, without inspecting this machine."""

import copy
from pathlib import Path
import tempfile
import unittest

from vela_bench import BenchError, activity, presentation


class Activity(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))

    def put(self, name, data):
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(data + "\n")

    def test_accounting_excludes_guest_duplicates_idle_iowait_and_steal(self):
        self.put("proc/stat", "cpu  50 0 0 0 0 0 0 0 49 0\ncpu0 1 1 1 1")
        self.put("proc/loadavg", "1.25 0.18 0.14 2/200 4231")
        self.put("proc/pressure/cpu", "some avg10=0.25 avg60=2.00 avg300=0.11 total=4505723")
        self.put("sys/class/thermal/thermal_zone0/type", "cpu<device>")
        self.put("sys/class/thermal/thermal_zone0/temp", "46250")
        self.put("sys/class/thermal/thermal_zone4/type", "other")
        first = activity.snapshot(self.root)
        self.put("proc/stat", "cpu  60 2 3 55 15 1 4 10 54 1")
        second = activity.snapshot(self.root)
        self.assertEqual(activity.usage(first, second), (20, 10))
        self.assertEqual(first["cpu_some_avg10_pct"], .25)
        self.assertEqual(first["load_1m"], 1.25)
        self.assertEqual(first["thermal_zones"][0]["millidegrees_c"], 46250)
        self.assertIsNone(first["thermal_zones"][1]["millidegrees_c"])
        result = activity.audit(dict(zip(activity.SESSION, (first, second))), activity.SESSION)
        html = presentation._activity([("block", {"system_activity": result})], private=True)
        self.assertIn("46.25", html)
        self.assertIn("cpu&lt;device&gt;", html)
        self.assertIn("other) unavailable", html)

    def test_optional_sources_fail_independently_and_limits_are_visible(self):
        self.put("proc/stat", "cpu 10 20")
        self.put("proc/loadavg", "inf 20")
        self.put("proc/pressure/cpu", "some avg10=105.1 total=533")
        for i in range(activity.MAX_ZONES + 2):
            self.put(f"sys/class/thermal/thermal_zone{i}/temp", "unreadable")
        sample = activity.snapshot(self.root)
        self.assertEqual(sample["omitted_zones"], 2)
        self.assertEqual(len(sample["thermal_zones"]), activity.MAX_ZONES)
        for name in ("cpu_ticks", "load_1m", "cpu_some_avg10_pct"):
            self.assertIsNone(sample[name])
        self.assertEqual(activity.usage(sample, sample), (None, None))
        a = {"cpu_ticks": [5]*8}
        self.assertEqual(activity.usage(a, a), (None, None))
        self.assertEqual(activity.usage(a, {"cpu_ticks": [6, 6, 6, 10, 4, 6, 6, 6]}), (None, None))

    def test_optional_does_not_allow_corrupt_samples(self):
        rows = {k: activity.snapshot(self.root) for k in activity.SESSION}
        activity.audit(rows, activity.SESSION)
        for field, value in (("cpu_ticks", [True]*8), ("load_1m", -1.0), ("cpu_some_avg10_pct", 110.0),
                             ("thermal_zones", [{"zone": "wrong"}]), ("omitted_zones", 20),
                             ("begin_ns", 0), ("end_ns", False)):
            changed = copy.deepcopy(rows)
            changed["after-session"][field] = value
            with self.subTest(field=field), self.assertRaises(BenchError):
                activity.audit(changed, activity.SESSION)
        with self.assertRaises(BenchError):
            activity.audit(rows, activity.PHYSICAL)
