# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Replay temporary sysfs trees. These tests never sample the host."""
import copy
import errno
from pathlib import Path
import tempfile
import unittest
from unittest.mock import patch

from vela_bench import BenchError, conditions, energy


class Energy(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.sysclass = self.root / "class"
        self.samples, self.rows = [], []

    def device(self, relative, **fields):
        path = self.sysclass / relative
        path.mkdir(parents=True, exist_ok=True)
        for field, value in fields.items():
            (path / field).write_text(f"{value}\n")
        return path

    def capture(self, *, private=False, second=None):
        stamp = (len(self.rows) + 1 if second is None else second) * 1_000_000_000
        row = {"begin_monotonic_ns": stamp - 100, "end_monotonic_ns": stamp}
        if private:
            row["private_slice"] = "test.slice"
        self.rows.append(row)
        with (patch.object(energy.time, "monotonic_ns", side_effect=[stamp, stamp + 100]),
              patch.object(energy.time, "thread_time_ns", side_effect=[1000, 1010])):
            self.samples.append(energy.sample(private=private, sysroot=self.root))

    def result(self, samples=None):
        values = self.samples if samples is None else samples
        return energy.metrics(values, self.rows[:len(values)])

    def capture_with_read_error(self, field):
        read = energy._read

        def partial(path, key, *, numeric=False):
            if key == field:
                raise OSError(errno.EIO, "simulated read error")
            return read(path, key, numeric=numeric)

        with patch.object(energy, "_read", side_effect=partial):
            self.capture()

    def unsupported(self, reading):
        self.assertEqual(reading["status"], "unsupported")
        self.assertTrue(reading["reason"])
        self.assertNotIn("energy_j", reading)
        self.assertNotIn("mean_power_w", reading)

    def test_overlapping_zones_keep_separate_joules_and_observed_wraps(self):
        parent = self.device("powercap/intel-rapl/intel-rapl:0", name="package-0", enabled=1,
                             max_energy_range_uj=100_000_000, max_power_range_uw=20_000_000)
        # A class link to the same zone must never duplicate its energy.
        (self.sysclass / "powercap/intel-rapl:0").symlink_to(parent)
        self.device("powercap/intel-rapl:0/intel-rapl:0:1", name="cores", max_energy_range_uj=100_000_000)
        for i, reading in enumerate((95_000_000, 5_000_000, 15_000_000)):
            self.device("powercap/intel-rapl:0", energy_uj=reading)
            self.device("powercap/intel-rapl:0/intel-rapl:0:1", energy_uj=i * 2_000_000)
            self.capture()
        result = self.result()
        components = result["component-energy"]
        self.assertEqual(components["status"], "valid")
        self.assertNotIn("energy_j", components)
        self.assertEqual(len(components["domains"]), 2)
        package = components["domains"]["intel-rapl:0"]
        self.assertEqual((package["wraps"], package["energy_j"], package["mean_power_w"]), (1, 20, 10))
        self.assertEqual(components["domains"]["intel-rapl:0:1"]["energy_j"], 4)
        self.assertEqual(components["sampling"]["samples"], 3)
        self.assertEqual(components["sampling"]["collector_thread_seconds"], 30 / 1e9)
        self.unsupported(result["system-energy"])

    def test_counter_reset_domain_change_or_ambiguous_wrap_are_unsupported(self):
        self.device("powercap/zone:0", name="package", max_energy_range_uj=1000, energy_uj=450)
        self.capture()
        self.device("powercap/zone:0", energy_uj=550)
        self.capture()
        for change in ({"energy_uj": 440}, {"energy_uj": 450}, {"energy_uj": 1001}, {"energy_uj": True},
                       {"max_energy_range_uj": 1100}, {"enabled": 0}, {"name": "other"}):
            samples = copy.deepcopy(self.samples)
            samples[1]["powercap"]["devices"]["zone:0"].update(change)
            with self.subTest(change=change):
                result = self.result(samples)["component-energy"]
                self.unsupported(result)
                self.unsupported(result["domains"]["zone:0"])
        for row in self.samples:
            row["powercap"]["devices"]["zone:0"]["max_power_range_uw"] = 1500
        self.unsupported(self.result()["component-energy"])
        self.samples[1]["powercap"]["devices"].clear()
        self.unsupported(self.result()["component-energy"])

    def test_power_limit_excludes_a_full_wrap_even_at_the_edges_of_the_read_windows(self):
        for value in (100, 300):
            self.device("powercap/zone:0", name="package", max_energy_range_uj=1500,
                        max_power_range_uw=1000, energy_uj=value)
            self.capture()
            self.samples[-1]["end_monotonic_ns"] = self.samples[-1]["begin_monotonic_ns"] + 400_000_000
        # A 1.4 s worst-case separation excludes a wrap. Use the actual 1 s
        # midpoint interval for mean power.
        zone = self.result()["component-energy"]["domains"]["zone:0"]
        self.assertEqual(zone["mean_power_w"], .0002)
        # The midpoints are still just 1.05 s apart, but a full 1.5 s of
        # counter progress can now fit between the two zone reads.
        self.samples[1]["end_monotonic_ns"] += 100_000_000
        zone = self.result()["component-energy"]["domains"]["zone:0"]
        self.unsupported(zone)
        self.assertIn("wrap", zone["reason"])

    def battery(self):
        self.device("power_supply/BAT0", type="Battery", scope="System", present=1, status="Discharging", capacity=60)
        self.device("power_supply/AC", type="Mains", online=0)
        self.device("power_supply/mouse", type="Battery", scope="Device", status="Charging")
        self.device("backlight/panel", actual_brightness=400, max_brightness=400)

    def test_system_battery_needs_continuous_discharge_and_stable_settings(self):
        self.battery()
        for i in range(31):
            self.device("power_supply/BAT0", energy_now=60_000_000 - 1000 * i)
            self.capture()
        self.unsupported(self.result(self.samples[:-1])["system-energy"])
        whole = self.result()["system-energy"]
        self.assertEqual(whole["status"], "valid")
        self.assertEqual(whole["method"], "energy_now-delta")
        self.assertEqual(whole["source"], "BAT0")
        self.assertEqual(whole["energy_j"], 108)
        self.assertEqual(whole["mean_power_w"], 3.6)
        self.assertEqual(whole["capacity_percent"], [60, 60])
        self.assertEqual(whole["backlights"]["panel"]["value"], 400)
        for device, changes in (("BAT0", {"status": "Charging"}), ("BAT0", {"scope": "Device"}),
                                ("BAT0", {"scope": None}), ("BAT0", {"present": 0}),
                                ("BAT0", {"energy_now_uwh": 61_000_000}), ("BAT0", {"capacity": 61}),
                                ("AC", {"online": 1}), ("panel", {"value": 200})):
            with self.subTest(device=device, changes=changes):
                samples = copy.deepcopy(self.samples)
                group = "backlight" if device == "panel" else "power_supply"
                samples[10][group]["devices"][device].update(changes)
                self.unsupported(self.result(samples)["system-energy"])
        for row in self.samples:
            row["power_supply"]["devices"]["BAT0"]["energy_now_uwh"] = 60_000_000
        self.unsupported(self.result()["system-energy"])

    def test_integrates_power_only_series_with_actual_irregular_intervals(self):
        self.battery()
        for second in [*range(1, 11), *range(12, 32)]:
            self.device("power_supply/BAT0", power_now=(second - 1) * 100_000 + 5_000_000)
            self.capture(second=second)
        result = self.result()["system-energy"]
        self.assertEqual(result["method"], "power_now-trapezoid")
        self.assertAlmostEqual(result["mean_power_w"], 6.5)
        self.assertAlmostEqual(result["energy_j"], 195)
        self.samples[0]["power_supply"]["devices"]["BAT0"]["power_now_uw"] = 0
        self.unsupported(self.result()["system-energy"])

    def test_unscoped_battery_detects_drift_without_attributing_joules(self):
        self.device("backlight/panel", actual_brightness=400, max_brightness=400)
        snapshot = {"brightness": {"backend": "sysfs-backlight", "device": "panel", "maximum": 400},
                    "power_sources": {}}
        for i in range(31):
            self.device("power_supply/BAT0", type="Battery", present=1, status="Discharging",
                        capacity=60, energy_now=60_000_000 - 1000 * i)
            self.capture()
        guard = energy.SampledConditions(snapshot)
        for reading in self.samples:
            self.assertIsNone(reading["power_supply"]["devices"]["BAT0"]["scope"])
            guard.check(reading)
        result = self.result()["system-energy"]
        self.unsupported(result)
        self.assertIn("system battery", result["reason"])
        for scope in (None, "Unknown", "Device"):
            for start, end in (("Charging", "Discharging"), ("Discharging", "Not charging")):
                guard = energy.SampledConditions(snapshot)
                with self.subTest(scope=scope, start=start, end=end):
                    for reading, status in zip(self.samples[:3], (start, "Unknown", end), strict=True):
                        reading["power_supply"]["devices"]["BAT0"].update(scope=scope, status=status)
                    guard.check(self.samples[0])
                    guard.check(self.samples[1])
                    if scope == "Device":
                        guard.check(self.samples[2])
                    else:
                        with self.assertRaisesRegex(BenchError, "changed discharge state"):
                            guard.check(self.samples[2])

    def test_unreadable_battery_counter_cannot_hide_a_discharge_transition(self):
        guard = energy.SampledConditions({"brightness": {"backend": "ddcutil-vcp10"}, "power_sources": {}})
        for status in ("Charging", "Discharging"):
            self.device("power_supply/BAT0", type="Battery", status=status)
            self.capture_with_read_error("power_now")
        guard.check(self.samples[0])
        with self.assertRaisesRegex(BenchError, "changed discharge state"):
            guard.check(self.samples[1])

    def test_unreadable_backlight_maximum_cannot_hide_applied_dimming(self):
        guard = energy.SampledConditions({"brightness": {"backend": "sysfs-backlight", "device": "panel",
                                                        "maximum": 400}, "power_sources": {}})
        self.device("backlight/panel", actual_brightness=399)
        self.capture_with_read_error("max_brightness")
        with self.assertRaisesRegex(BenchError, "brightness"):
            guard.check(self.samples[0])

    def test_external_power_readback_and_replay_cover_all_online_supplies(self):
        for kind in ("USB_PD_DRP", "USB_DCP", "USB_CDP", "Wireless", "Unknown"):
            with self.subTest(kind=kind):
                self.device("power_supply/charger", type=kind, scope="System", online=1)
                self.assertEqual(conditions.power_sources(self.root), {"charger": "1"})
                guard = energy.SampledConditions({"brightness": {"backend": "ddcutil-vcp10"},
                                                  "power_sources": {"charger": "1"}})
                self.capture()
                guard.check(self.samples[-1])
                self.device("power_supply/charger", online=0)
                self.assertEqual(conditions.power_sources(self.root), {"charger": "0"})
                self.capture()
                with self.assertRaisesRegex(BenchError, "Power source changed"):
                    guard.check(self.samples[-1])

    def test_intermittent_online_preserves_the_device_and_first_known_state(self):
        for kind in ("Wireless", "Mains"):
            with self.subTest(kind=kind):
                charger = self.device("power_supply/charger", type=kind, scope="System")
                (charger / "online").unlink(missing_ok=True)
                snapshot = {"brightness": {"backend": "ddcutil-vcp10"},
                            "power_sources": conditions.power_sources(self.root)}
                guard = energy.SampledConditions(snapshot)
                self.device("power_supply/charger", online=1)
                self.capture()
                guard.check(self.samples[-1])
                self.capture_with_read_error("online")
                guard.check(self.samples[-1])
                self.assertEqual(snapshot["power_sources"], {"charger": None})
                self.device("power_supply/charger", online=0)
                self.capture()
                with self.assertRaisesRegex(BenchError, "Power source changed"):
                    guard.check(self.samples[-1])

    def test_power_hotplug_is_detected_even_without_online(self):
        def guard():
            return energy.SampledConditions({"brightness": {"backend": "ddcutil-vcp10"},
                                              "power_sources": conditions.power_sources(self.root)})
        absent = guard()
        charger = self.device("power_supply/charger", type="Wireless", scope="System")
        self.capture()
        with self.assertRaisesRegex(BenchError, "Power source changed"):
            absent.check(self.samples[-1])
        present = guard()
        present.check(self.samples[-1])
        charger.rename(self.root / "disconnected")
        self.capture()
        with self.assertRaisesRegex(BenchError, "Power source changed"):
            present.check(self.samples[-1])

    def test_hotplug_distinguishes_external_power_from_peripherals(self):
        self.device("power_supply/mouse", type="USB", scope="Device", online=1)
        self.device("power_supply/BAT0", type="Battery", scope="System", online=1)
        snapshot = {"brightness": {"backend": "ddcutil-vcp10"},
                    "power_sources": conditions.power_sources(self.root)}
        self.assertEqual(snapshot["power_sources"], {})
        guard = energy.SampledConditions(snapshot)
        self.capture()
        guard.check(self.samples[-1])
        (self.sysclass / "power_supply/mouse").rename(self.root / "disconnected")
        self.capture()
        guard.check(self.samples[-1])
        self.device("power_supply/dock", type="USB_PD_DRP", online=1)
        self.capture()
        with self.assertRaisesRegex(BenchError, "Power source changed"):
            guard.check(self.samples[-1])
        sources = conditions.power_sources(self.root)
        self.assertEqual(sources, {"dock": "1"})
        guard = energy.SampledConditions(dict(snapshot, power_sources=sources))
        guard.check(self.samples[-1])
        self.device("power_supply/dock", scope="Device")
        self.capture()
        with self.assertRaisesRegex(BenchError, "Power source changed"):
            guard.check(self.samples[-1])

    def test_partial_readings_never_enable_system_energy_through_a_fallback(self):
        self.battery()
        self.device("power_supply/BAT0", power_now=5_000_000)
        self.device("backlight/panel", brightness=400)
        for field in ("energy_now", "actual_brightness"):
            self.samples.clear()
            self.rows.clear()
            for _ in range(31):
                self.capture_with_read_error(field)
            with self.subTest(field=field):
                self.unsupported(self.result()["system-energy"])

    def test_physical_conditions_distinguish_sensor_gaps_from_known_drift(self):
        self.battery()
        snapshot = {"brightness": {"backend": "sysfs-backlight", "device": "panel",
                                   "value": 230, "maximum": 400}, "power_sources": {"AC": "0"}}
        for _ in range(3):
            self.capture()

        def verify(samples, reference):
            conditions = energy.SampledConditions(reference)
            for reading in samples:
                conditions.check(reading)

        verify(self.samples, snapshot)
        # A short battery window already precludes an energy estimate.
        # A contradictory reading still invalidates CPU and memory comparisons.
        self.unsupported(self.result()["system-energy"])
        for group, key, change in (
                ("backlight", "panel", {"value": 230}),
                ("backlight", "panel", {"maximum": 800}),
                ("power_supply", "AC", {"online": 1}),
                ("power_supply", "BAT0", {"status": "Charging"})):
            altered = copy.deepcopy(self.samples)
            altered[1][group]["devices"][key].update(change)
            with self.subTest(change=change), self.assertRaisesRegex(BenchError, "during resource sampling"):
                verify(altered, snapshot)
        for change in ("added", "removed", "not-charging"):
            altered = copy.deepcopy(self.samples)
            devices = altered[1]["power_supply"]["devices"]
            if change == "added":
                devices["USB_PD"] = {"type": "USB_PD", "online": 1}
            elif change == "removed":
                del devices["AC"]
            else:
                devices["BAT0"]["status"] = "Not charging"
            with self.subTest(change=change), self.assertRaisesRegex(BenchError, "during resource sampling"):
                verify(altered, snapshot)
        # A stable but dimmed panel is just as misleading as a transient one.
        dim = copy.deepcopy(self.samples)
        for reading in dim:
            reading["backlight"]["devices"]["panel"]["value"] = 37
        with self.assertRaisesRegex(BenchError, "brightness"):
            verify(dim, snapshot)
        # Do not attribute a disabled laptop panel to the active external monitor.
        verify(dim, dict(snapshot, brightness={"backend": "ddcutil-vcp10"}))
        self.samples[1]["power_supply"]["devices"]["mouse"]["status"] = "Discharging"
        self.samples[1]["power_supply"]["devices"]["AC"] = {"error": "permission denied"}
        self.samples[1]["backlight"] = {"error": "sysfs class unavailable"}
        verify(self.samples, snapshot)
        self.samples[1]["private"] = True
        with self.assertRaisesRegex(BenchError, "private"):
            verify(self.samples, snapshot)

    def test_no_permissions_or_only_peripheral_do_not_create_zero_watts(self):
        self.device("powercap/rapl:0", name="core", energy_uj=100)
        self.device("power_supply/keyboard", type="Battery", scope="Device", status="Discharging")
        with patch.object(energy, "_read", side_effect=PermissionError):
            self.capture()
        self.capture()
        result = self.result()
        self.unsupported(result["component-energy"])
        self.assertIn("permission", result["component-energy"]["domains"]["rapl:0"]["reason"])
        self.unsupported(result["system-energy"])

    def test_private_sampling_never_opens_sysfs_and_audit_checks_window(self):
        with patch.object(energy, "_inventory", side_effect=AssertionError("unexpected sysfs read")):
            self.capture(private=True)
            self.capture(private=True)
            for reading in self.result().values():
                self.unsupported(reading)
                self.assertIn("private", reading["reason"])
        with self.assertRaises(BenchError):
            energy.metrics(self.samples[:-1], self.rows)
        for change in ({"begin_monotonic_ns": 10}, {"end_monotonic_ns": 2_000_000_001},
                       {"collector_thread_ns": -1}, {"powercap": {}}, {"method": "other"}):
            with self.subTest(change=change), self.assertRaises(BenchError):
                self.result([dict(self.samples[0], **change), self.samples[1]])
