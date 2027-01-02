# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Optional B5 energy sources. Collect read-only sysfs evidence and replay offline.

Each powercap zone is an independent counter. Parent and child zones may
overlap. The whole-system estimate only uses one discharging system battery
with a stable power source and backlight. Private runs never sample the host.
"""
from pathlib import Path
import re
import time

from . import BenchError

VERSION = "linux-powercap-system-battery-v1"
SPEC = {"method": VERSION, "samples": "one-after-each-resource-snapshot",
        "clock": "CLOCK_MONOTONIC", "read_time": "midpoint", "max_gap_ns": 3_000_000_000,
        "max_read_ns": 500_000_000, "min_battery_window_ns": 30_000_000_000,
        "component": "powercap-energy_uj-per-zone", "sum_domains": False,
        "wrap": "one-observable-wrap-per-interval-near-range-boundary",
        "system": "discharging-system-battery-energy_now-uWh-or-integrated-power_now-uW",
        "private_measurement": False}
GROUPS = ("powercap", "power_supply", "backlight")


def _read(path, field, *, numeric=False):
    try:
        value = (path / field).read_text(encoding="utf-8").strip()
    except FileNotFoundError:
        return None
    if numeric:
        if not re.fullmatch(r"[0-9]{1,20}", value):
            raise ValueError("Invalid sysfs counter")
        return int(value)
    if not value.isprintable() or not 1 <= len(value) <= 128:
        raise ValueError("Invalid sysfs identity")
    return value


def _device(group, path):
    if group == "powercap":
        def number(field):
            return _read(path, field, numeric=True)
        return {"name": _read(path, "name"), "enabled": number("enabled"),
                "max_energy_range_uj": number("max_energy_range_uj"),
                "max_power_range_uw": number("max_power_range_uw"), "energy_uj": number("energy_uj")}

    # Keep readable evidence of drift even if a different field fails.
    # The error disqualifies this sample from whole-system energy estimates.
    source = {}

    def read(field, *, numeric=False):
        try:
            return _read(path, field, numeric=numeric)
        except PermissionError:
            source["error"] = "permission denied"
        except (OSError, ValueError):
            source["error"] = "unreadable counter or state"
        return None

    if group == "backlight":
        actual = read("actual_brightness", numeric=True)
        source.update(source="actual_brightness" if actual is not None else "brightness",
                      value=actual if actual is not None else read("brightness", numeric=True),
                      maximum=read("max_brightness", numeric=True))
        return source
    source.update(type=read("type"), scope=read("scope"))
    if source["scope"] == "Device":
        return source
    if source["type"] == "Battery":
        energy = read("energy_now", numeric=True)
        source.update(status=read("status"), present=read("present", numeric=True), capacity=read("capacity", numeric=True),
                      energy_now_uwh=energy, power_now_uw=read("power_now", numeric=True) if energy is None else None)
    else:
        source["online"] = read("online", numeric=True)
    return source


def _inventory(root, group):
    devices = {}
    try:
        pending = list((root / "class" / group).iterdir())
        while pending:
            path = pending.pop()
            name = path.name
            if name in devices:
                continue
            if group == "powercap":
                # Kernel class links and nested control-type directories can
                # expose the same zone. Visit direct subzones only, once each.
                if not path.is_dir():
                    continue
                pending.extend(child for child in path.iterdir()
                               if child.name.startswith(name + ":") and child.name[len(name) + 1:].isdigit())
                if ":" not in name:
                    continue
            try:
                devices[name] = _device(group, path)
            except PermissionError:
                devices[name] = {"error": "permission denied"}
            except (OSError, ValueError):
                devices[name] = {"error": "unreadable counter or state"}
    except FileNotFoundError:
        return {"error": "sysfs class unavailable"}
    except PermissionError:
        return {"error": "permission denied"}
    except OSError:
        return {"error": "inventory unavailable"}
    return {"devices": devices}


def sample(*, private=False, sysroot=Path("/sys")):
    """Take one bounded set of readings after a process/cgroup snapshot."""
    begin = time.monotonic_ns()
    cpu_begin = time.thread_time_ns()
    sources = {} if private else {key: _inventory(sysroot, key) for key in GROUPS}
    return {"method": VERSION, "private": private, "begin_monotonic_ns": begin,
            "end_monotonic_ns": time.monotonic_ns(), "collector_thread_ns": time.thread_time_ns() - cpu_begin,
            **sources}


def _unsupported(reason, **details):
    return {"status": "unsupported", "reason": reason, **details}


def _counter(value, minimum=0):
    return type(value) is int and minimum <= value < 2 ** 64


def _enabled(value):
    return value is None or (type(value) is int and value == 1)


def _validate_inventory(store):
    if isinstance(store, dict) and set(store) == {"error"} and isinstance(store["error"], str) and store["error"]:
        return
    if not isinstance(store, dict) or set(store) != {"devices"} or not isinstance(store["devices"], dict):
        raise BenchError("Invalid sysfs energy inventory")
    for key, device in store["devices"].items():
        if (not isinstance(key, str) or not key or "/" in key or not isinstance(device, dict)
                or ("error" in device and (not isinstance(device["error"], str) or not device["error"]))):
            raise BenchError("Invalid sysfs energy device")


def _domain(rows, elapsed_ns, max_intervals):
    if any(row is None for row in rows):
        return _unsupported("zone appeared or disappeared")
    for row in rows:
        if "error" in row:
            return _unsupported(row["error"])
    first = rows[0]
    name, maximum = first.get("name"), first.get("max_energy_range_uj")
    if (not isinstance(name, str) or not name or "/" in name or not _counter(maximum, 1)
            or any(not _enabled(row.get("enabled")) or row.get("name") != name
                   or row.get("max_energy_range_uj") != maximum
                   or row.get("max_power_range_uw") != first.get("max_power_range_uw") for row in rows)):
        return _unsupported("disabled, unknown or changing powercap zone")
    readings = [row.get("energy_uj") for row in rows]
    if any(not _counter(value) or value > maximum for value in readings):
        return _unsupported("missing or out-of-range energy_uj")
    limit = first.get("max_power_range_uw")
    if limit is not None and not _counter(limit, 1):
        return _unsupported("invalid power range")
    total, wraps = 0, 0
    for i, (before, after) in enumerate(zip(readings, readings[1:])):
        delta = after - before
        if delta < 0:
            # A backwards jump away from the rollover boundary can be a
            # counter reset. Never silently turn it into a large energy spike.
            if before * 4 < maximum * 3 or after * 4 > maximum:
                return _unsupported("counter reset or ambiguous wrap")
            delta += maximum
            wraps += 1
        if delta * 2 > maximum:
            return _unsupported("ambiguous counter step")
        if limit is not None:
            bound = limit * max_intervals[i]
            if bound >= maximum * 1_000_000_000 or delta * 1_000_000_000 > bound:
                return _unsupported("counter step or wrap ambiguous at reported power range")
        total += delta
    if total == 0:
        return _unsupported("counter did not advance")
    joules = total / 1_000_000
    return {"status": "valid", "name": name, "scope": "powercap-zone", "wraps": wraps,
            "energy_j": joules, "mean_power_w": joules * 1_000_000_000 / elapsed_ns}


def _components(samples, times):
    stores = [row["powercap"] for row in samples]
    for store in stores:
        if "error" in store:
            return _unsupported(store["error"], domains={})
    ids = sorted({key for store in stores for key in store["devices"]})
    # Each zone can be read anywhere in its inventory. The midpoints estimate
    # mean power, but only the farthest endpoints can exclude a hidden wrap.
    max_intervals = [b["end_monotonic_ns"] - a["begin_monotonic_ns"] for a, b in zip(samples, samples[1:])]
    domains = {key: _domain([store["devices"].get(key) for store in stores], times[-1] - times[0], max_intervals)
               for key in ids}
    if not any(domain["status"] == "valid" for domain in domains.values()):
        return _unsupported("no usable powercap zones", domains=domains)
    return {"status": "valid", "domains": domains}


def _system(samples, times):
    batteries, sources, lights = [], set(), []
    for sample_row in samples:
        supplies = sample_row["power_supply"]
        if "error" in supplies:
            return _unsupported(supplies["error"])
        system = {key: row for key, row in supplies["devices"].items() if row.get("scope") != "Device"}
        for row in system.values():
            if "error" in row:
                return _unsupported(row["error"])
        candidates = [key for key, row in system.items() if row.get("type") == "Battery"]
        if len(candidates) != 1 or system[candidates[0]].get("scope") != "System":
            return _unsupported("expected exactly one system battery")
        source = candidates[0]
        battery = system.pop(source)
        if battery.get("status") != "Discharging" or not _enabled(battery.get("present")):
            return _unsupported("system battery not continuously discharging")
        if any(not isinstance(row.get("type"), str) or not row["type"]
               or not _counter(row.get("online")) or row["online"] != 0 for row in system.values()):
            return _unsupported("external supply online or unverifiable")
        sources.add((source, tuple(sorted((key, row["type"]) for key, row in system.items()))))
        batteries.append(battery)
        lights.append(sample_row["backlight"].get("devices"))
    if len(sources) != 1:
        return _unsupported("power source changed")
    if (not lights[0] or any(row != lights[0] for row in lights)
            or any("error" in light or light.get("source") not in ("actual_brightness", "brightness")
                   or not _counter(light.get("maximum"), 1) or not _counter(light.get("value"))
                   or light["value"] > light["maximum"] for light in lights[0].values())):
        return _unsupported("backlight missing or unstable")
    capacity = [row.get("capacity") for row in batteries]
    if any(not _counter(value) or value > 100 for value in capacity) or any(b > a for a, b in zip(capacity, capacity[1:])):
        return _unsupported("state of charge missing or increased")
    duration = times[-1] - times[0]
    if duration < SPEC["min_battery_window_ns"]:
        return _unsupported("battery observation shorter than 30 seconds")
    energy = [row.get("energy_now_uwh") for row in batteries]
    if all(value is None for value in energy):
        power = [row.get("power_now_uw") for row in batteries]
        if any(not _counter(value, 1) for value in power):
            return _unsupported("no complete battery power or energy series")
        # Trapezoidal integration, including the actual final partial interval.
        joules = sum((a + b) * (times[i + 1] - times[i]) for i, (a, b) in enumerate(zip(power, power[1:]))) / 2e15
        method = "power_now-trapezoid"
    else:
        if (any(not _counter(value) for value in energy)
                or any(b > a for a, b in zip(energy, energy[1:])) or len(set(energy)) < 3):
            return _unsupported("energy_now missing, increased or too coarse")
        joules = (energy[0] - energy[-1]) * 0.0036
        method = "energy_now-delta"
    return {"status": "valid", "source": source, "scope": "whole-system-discharging-battery", "method": method,
            "capacity_percent": [capacity[0], capacity[-1]], "backlights": lights[0],
            "energy_j": joules, "mean_power_w": joules * 1_000_000_000 / duration}


def _external_sources(devices, known=()):
    # Keep presence separate from a missing online reading. A completely
    # unreadable entry can retain a known identity but cannot prove a new one.
    result = {}
    for key, device in devices.items():
        if device.get("scope") == "Device" or device.get("type") == "Battery":
            continue
        online = device.get("online")
        if device.get("type") or _counter(online) or key in known:
            result[key] = str(online) if _counter(online) else None
    return result


def power_sources(sysfs=Path("/sys"), *, known=()):
    devices = _inventory(sysfs, "power_supply").get("devices", {})
    return _external_sources(devices, known)


def merge_power_readings(known, audit):
    """Keep the first observed state even when every greeter snapshot had a gap."""
    readings = {name: value for name, value in audit.get("observed_power_sources", {}).items()
                if value is not None}
    if any(known.get(name, value) != value for name, value in readings.items()):
        raise BenchError("Power source changed between accepted blocks")
    known.update(readings)


def accepted_power_readings(blocks):
    known = {}
    for block in blocks:
        if block["status"] == "complete":
            merge_power_readings(known, block["audit"])
    return known


class SampledConditions:
    """Track physical changes across all windows, even without usable joule readings."""

    def __init__(self, snapshot):
        # The saved level belongs to the greeter. Measurements require the
        # maximum of the same panel, checked against the applied level if known.
        self.panel = snapshot["brightness"]
        self.sources = dict(snapshot["power_sources"])
        self.discharging = {}

    def check_sources(self, observed, *, during="the block"):
        """Learn the first available state without rewriting the greeter snapshot."""
        if not isinstance(observed, dict) or self.sources.keys() != observed.keys():
            raise BenchError(f"Power source changed during {during}")
        for key, value in observed.items():
            if value is None:
                continue
            if not isinstance(value, str) or not value.isdecimal() or self.sources[key] not in (None, value):
                raise BenchError(f"Power source changed during {during}")
            self.sources[key] = value

    def check(self, sample_row):
        if sample_row["private"]:
            raise BenchError("Physical resource window contains private energy samples")
        devices = sample_row["power_supply"].get("devices")
        if devices is not None:
            self.check_sources(_external_sources(devices, self.sources), during="resource sampling")
        for key, device in (devices or {}).items():
            if device.get("scope") == "Device":
                continue
            if device.get("type") == "Battery":
                status = device.get("status")
                # Drivers may omit scope. A change still invalidates the
                # comparison, but _system requires explicit attribution for joules.
                if status in ("Discharging", "Charging", "Full", "Not charging"):
                    value = status == "Discharging"
                    if self.discharging.setdefault(key, value) != value:
                        raise BenchError("Battery changed discharge state during resource sampling")
        if self.panel["backend"] != "sysfs-backlight":
            return
        light = sample_row["backlight"].get("devices", {}).get(self.panel["device"], {})
        for key in ("maximum", "value"):
            if _counter(light.get(key)) and light[key] != self.panel["maximum"]:
                raise BenchError("Panel brightness changed during resource sampling")


def metrics(samples, rows):
    """Audit the raw energy and matching resource samples without sysfs access."""
    if not isinstance(samples, list) or len(samples) < 2 or len(samples) != len(rows):
        raise BenchError("Energy samples do not cover the resource inventory")
    times, elapsed, cpu = [], 0, 0
    private = samples[0].get("private") if isinstance(samples[0], dict) else None
    if type(private) is not bool:
        raise BenchError("Missing energy sampling scope")
    reason = "private session or VM has no attributable hardware counters" if private else None
    for i, (reading, row) in enumerate(zip(samples, rows)):
        if (not isinstance(reading, dict) or reading.get("method") != VERSION or reading.get("private") is not private
                or any(not _counter(reading.get(field)) for field in
                       ("begin_monotonic_ns", "end_monotonic_ns", "collector_thread_ns"))):
            raise BenchError("Invalid energy sample or clock")
        begin, end = reading["begin_monotonic_ns"], reading["end_monotonic_ns"]
        if (not row["end_monotonic_ns"] <= begin <= end
                or (i + 1 < len(rows) and end > rows[i + 1]["begin_monotonic_ns"])):
            raise BenchError("Energy read outside the corresponding resource interval")
        if (private and any(key in reading for key in GROUPS)) or (not private and row.get("private_slice")):
            raise BenchError("Private resource samples cannot claim physical energy")
        if not private:
            for key in GROUPS:
                _validate_inventory(reading.get(key))
        times.append((begin + end) // 2)
        elapsed += end - begin
        cpu += reading["collector_thread_ns"]
        if end - begin > SPEC["max_read_ns"]:
            reason = "energy read exceeded the timing budget"
    gaps = [b - a for a, b in zip(times, times[1:])]
    if not private and (min(gaps) <= 0 or max(gaps) > SPEC["max_gap_ns"]):
        reason = "energy sampling gap"
    sampling = {"samples": len(times), "elapsed_seconds": (times[-1] - times[0]) / 1e9,
                "max_gap_seconds": max(gaps) / 1e9, "read_seconds": elapsed / 1e9, "collector_thread_seconds": cpu / 1e9}
    components = _unsupported(reason, domains={}) if reason else _components(samples, times)
    system = _unsupported(reason) if reason else _system(samples, times)
    return {"component-energy": dict(components, sampling=sampling), "system-energy": dict(system, sampling=sampling)}
